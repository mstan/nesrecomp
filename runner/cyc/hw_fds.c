/*
 * hw_fds.c - the Famicom Disk System: the RAM Adapter (iNES mapper 20) and
 * the disk drive it talks to, clocked on the machine's CPU cycles.
 *
 * Board (hw_mapper.c maps it): 32 KiB PRG RAM at $6000-$DFFF, the BIOS ROM
 * at $E000-$FFFF, 8 KiB CHR RAM, CIRAM A10 from $4025.3. Registers:
 *   $4020/$4021 timer IRQ reload   $4022 timer IRQ control   $4023 I/O enable
 *   $4024 write data   $4025 control   $4026 external connector
 *   $4030 status   $4031 read data   $4032 drive status   $4033 external/battery
 *   $4040-$4092 sound (hw_fds_audio.c)
 *
 * Reference. The FDS oracle is nesref's "Mesen 0.9.9" libretro core. Its
 * FDS is not the 0.9.9 release's: the drive clocks a byte every 150 CPU
 * cycles (measured: 39707 bytes in 200 frames of the SMB2J boot), which is
 * libretro/Mesen master (0102910) Core/FDS.cpp, the 0.9.9 file with the byte
 * delay changed from 150 to 149 (lr:324-330). The default profile
 * (CYC_FDS_PROFILE_MESEN) is that file transcribed per CPU cycle; "lr:" line
 * numbers below are from it. Mesen2 (SourMesen/Mesen2 b9fa69d,
 * Core/NES/Mappers/FDS/Fds.cpp, "m2:") and the nesdev wiki
 * (Family_Computer_Disk_System) disagree with it in places:
 * CYC_FDS_PROFILE_MESEN2 follows Mesen2, and CYC_FDS_PROFILE_HARDWARE takes
 * Mesen2's drive plus the nesdev behaviours Mesen leaves out. The hardware
 * column is a judgment call, not oracle-verified: no reference here can
 * measure it. The gates are measured on the default.
 *
 *   behaviour                  mesen (default)      mesen2            hardware
 *   cycles per byte            150 (lr:330)         150 (m2:375)      150
 *   spin-up after rewind       50001 (lr:246-252)   50001             50001
 *   end-of-side IRQ            no (lr:317-326)      yes (m2:359)      yes
 *   $4030 open-bus bits        2,3,5 (lr:431)       2,5 (m2:473)      2,5
 *   $4030.3 = $4025.3          no                   yes (m2:477)      yes (nesdev)
 *   $4030.4 bad CRC            never (lr:435)       .qd (m2:478)      always (nesdev)
 *   $4030.6 end of head        no (lr:436)          no                yes (nesdev)
 *   CRC register               augmented (lr:335)   direct (m2:380)   direct
 *   write lands at             under the head in every profile (see below)
 *   $4032.2 write protect      disk absent only     same              + the tab
 *   $4033.7 battery            = $4026.7 (lr:481)   same              1 while $4025.1 = 0 (nesdev)
 *
 * The drive's state machine (lr:222-333, m2:257-378): with no disk or the
 * motor off the head is "at the end" and the drive not scanning; when the
 * motor turns on the head rewinds to position 0 and the drive waits the
 * spin-up delay; then it clocks one byte of the side stream per byte period
 * until the end of the side, where it stops its own motor. Bytes before the
 * gap's $80 mark do not raise the transfer flag once $4025.6 is set.
 *
 * Timing: Mesen clocks the mapper at the start of each CPU cycle, before the
 * cycle's bus access (CPU.cpp StartCpuCycle -> Console::ProcessCpuClock), and
 * samples /IRQ at the end of the cycle (CPU.cpp EndCpuCycle). hw_machine.c
 * calls fds_cpu_clock() at tick 11, after the tick-7 IRQ sample and before the
 * next access, which is the same order (sample, clock, access), DMA cycles
 * included.
 *
 * Write position. Mesen 0.9.9 and libretro/Mesen store a written byte two
 * positions behind the head (lr:96-98); Mesen2 did too until 352adae9f
 * (2025-02-15, "Implement CRC checks/writes for .qd files"), which moved it
 * under the head and removed the comment "Unsure why this writes to
 * _diskPosition - 2 - it's been this way since FDS support was added". A
 * game that saves settles it (Nazo no Murasame-jou, name entry): the BIOS
 * turns write mode on for the byte after the previous block's second CRC
 * byte, so two-behind overwrites that CRC with gap zeros and a drive that
 * checks CRCs fails the block on the next read. Under the head is the default
 * in every profile; CYC_FDS_WRITE_MESEN (--fds-write-at mesen) reproduces
 * nesref's stream for in-session comparisons. Measured: with two-behind and
 * --fds-crc-check the saved disk's next boot stops at DISK TROUBLE ERR.27;
 * under the head it boots, and the .ips Mesen would save is byte-identical
 * to nesref's either way (tools/cyc/fds_save_compare.py).
 *
 * Every register access, IRQ edge and acknowledge, clocked byte, motor and
 * rewind transition, side change, write run and written block goes to the
 * always-on ring (cyc_ring.h).
 *
 * The HLE tier (hw_fds_hle.c) is told of $4032 reads, $4031/$4024 transfers,
 * bytes clocked with the transfer released, rewinds, ready and host disk
 * changes, and changes the disk only through fds_drive_eject/insert. With
 * its plan axes off it only observes, and the drive runs exactly as without it.
 */
#include "hw_fds.h"

#include "cyc_core.h"
#include "cyc_ring.h"
#include "cyc_trace.h"
#include "hw_internal.h"
#include "../../common/nes_fds.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define F (hw_cart.m.fds)

/* ------------------------------------------------------------------------- */
/* Media: the disk sides as the drive clocks them                            */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t *bytes;         /* the disk as it is now */
    uint32_t len;
    uint8_t *base;          /* as the loader built it from the image */
    uint32_t base_len;
} FdsSide;

/* The write run in progress, for the ring only (not machine state). */
typedef struct {
    bool     active;        /* a write run is storing bytes */
    int      side;
    uint32_t start, bytes, changed;
    int      block;         /* 0 none, 1 mark stored (code next), 2 in a block */
    uint32_t mark, crc_bytes;
    uint8_t  code;
} FdsWriteRun;

static struct {
    CycFdsOptions opt;
    FdsSide *sides;
    unsigned count;
    int      side;          /* in the drive, or -1 */
    bool     qd;
    uint64_t write_hash;    /* folds every disk change, for cyc_mem_state_hash */
    uint32_t writes;
    uint64_t generation;    /* counts every change to any side's bytes */
    FdsWriteRun run;
} media = { .side = -1 };

typedef struct {
    uint32_t byte_delay, spinup;
    uint8_t  end_irq, open_4030, mirror_4030, end_of_head_4030, crc_direct, battery_hw;
} FdsProfile;

static const FdsProfile PROFILES[3] = {
    /* MESEN    */ { 149, 50000, 0, 0x2C, 0, 0, 0, 0 },
    /* MESEN2   */ { 149, 50000, 1, 0x24, 1, 0, 1, 0 },
    /* HARDWARE */ { 149, 50000, 1, 0x24, 1, 1, 1, 1 },
};

static const FdsProfile *prof(void)
{
    unsigned p = (unsigned)media.opt.profile;
    return &PROFILES[p < 3 ? p : 0];
}

static bool crc_reported(void)
{
    return media.opt.crc_check || media.opt.profile == CYC_FDS_PROFILE_HARDWARE ||
           (media.opt.profile == CYC_FDS_PROFILE_MESEN2 && media.qd);
}

void cyc_fds_default_options(CycFdsOptions *o)
{
    memset(o, 0, sizeof(*o));
    o->profile = CYC_FDS_PROFILE_MESEN;
    o->stream_crc = CYC_FDS_CRC_COMPUTED;
    o->boot_side = 0;
    o->write_at = CYC_FDS_WRITE_HEAD;
}

static void free_media(void)
{
    for (unsigned i = 0; i < media.count; ++i) { free(media.sides[i].bytes); free(media.sides[i].base); }
    free(media.sides);
    media.sides = NULL;
    media.count = 0;
    media.side = -1;
}

bool cyc_fds_load_media(const uint8_t *image, size_t size, const CycFdsOptions *opt)
{
    NesFdsImage img;
    if (!nes_fds_image(image, size, opt->qd ? NES_FDS_QD : NES_FDS_NONE, &img)) return false;
    NesFdsProfile layout = opt->profile == CYC_FDS_PROFILE_MESEN ? NES_FDS_PROFILE_MESEN099 : NES_FDS_PROFILE_MESEN2;
    NesFdsCrc crc = opt->stream_crc == CYC_FDS_CRC_MESEN ? NES_FDS_CRC_MESEN : NES_FDS_CRC_COMPUTED;
    FdsSide *sides = (FdsSide *)calloc(img.sides, sizeof(FdsSide));
    if (!sides) return false;
    for (unsigned s = 0; s < img.sides; ++s) {
        size_t len = nes_fds_side_stream(&img, s, layout, crc, NULL, 0);
        sides[s].bytes = (uint8_t *)malloc(len ? len : 1);
        sides[s].base = (uint8_t *)malloc(len ? len : 1);
        if (!sides[s].bytes || !sides[s].base || nes_fds_side_stream(&img, s, layout, crc, sides[s].bytes, len) != len) {
            for (unsigned i = 0; i <= s; ++i) { free(sides[i].bytes); free(sides[i].base); }
            free(sides);
            return false;
        }
        memcpy(sides[s].base, sides[s].bytes, len);
        sides[s].len = sides[s].base_len = (uint32_t)len;
    }
    free_media();
    media.opt = *opt;
    media.sides = sides;
    media.count = img.sides;
    media.qd = img.format == NES_FDS_QD;
    media.write_hash = 0;
    media.writes = 0;
    media.generation = 0;
    memset(&media.run, 0, sizeof(media.run));
    media.side = opt->boot_side >= 0 && (unsigned)opt->boot_side < img.sides ? opt->boot_side : -1;
    return true;
}

bool     cyc_is_fds(void) { return hw_cart.mapper == NES_FDS_MAPPER; }
unsigned cyc_fds_side_count(void) { return media.count; }
int      cyc_fds_side(void) { return media.side; }
const uint8_t *cyc_fds_side_stream(unsigned side, uint32_t *len)
{
    if (side >= media.count) return NULL;
    *len = media.sides[side].len;
    return media.sides[side].bytes;
}
uint32_t cyc_fds_disk_writes(void) { return media.writes; }
uint64_t cyc_fds_disk_generation(void) { return media.generation; }
bool     cyc_fds_motor_on(void) { return cyc_is_fds() && media.side >= 0 && F.motor_on; }
bool     cyc_fds_writing(void) { return cyc_is_fds() && media.side >= 0 && F.motor_on && media.run.active; }

const uint8_t *cyc_fds_side_base(unsigned side, uint32_t *len)
{
    if (side >= media.count) return NULL;
    *len = media.sides[side].base_len;
    return media.sides[side].base;
}

/* A saved disk replaces a side (before power-on, or with the drive stopped). */
bool cyc_fds_set_side_stream(unsigned side, const uint8_t *bytes, uint32_t len)
{
    if (side >= media.count || !bytes || !len || ((int)side == media.side && F.motor_on)) return false;
    FdsSide *s = &media.sides[side];
    if (len != s->len) {
        uint8_t *grown = (uint8_t *)realloc(s->bytes, len);
        if (!grown) return false;
        s->bytes = grown;
        s->len = len;
        media.generation++;
    }
    if (memcmp(s->bytes, bytes, len)) {
        memcpy(s->bytes, bytes, len);
        media.generation++;
    }
    /* The disk is memory a program reads back: fold what was loaded. */
    media.write_hash = (media.write_hash ^ ((uint64_t)side << 40 | nes_crc32(0, bytes, len))) * 0x100000001B3ull;
    if ((int)side == media.side && F.position >= len) F.position = len - 1;
    return true;
}

/* lr:537-547: ejecting empties the drive; a side goes in only when the
 * drive is empty. The drive's lines follow on its next clock. */
static void write_run_end(void);

/* source: CYC_FDS_SIDE_HOST (host keys, scripts) or CYC_FDS_SIDE_HLE (the HLE
 * tier's auto swap, hw_fds_hle.c), as the fds.side event records it. */
bool fds_drive_eject(unsigned source)
{
    if (media.side < 0) return false;
    write_run_end();
    media.side = -1;
    cyc_ring_push(CYC_EV_FDS_SIDE, (uint16_t)source, 0xFF);
    return true;
}

bool fds_drive_insert(unsigned side, unsigned source)
{
    if (media.side >= 0 || side >= media.count) return false;
    media.side = (int)side;
    cyc_ring_push(CYC_EV_FDS_SIDE, (uint16_t)source, side);
    return true;
}

/* The diagnostic replay (cyc_replay.h) records the drive changes a host made. */
void (*cyc_fds_change_hook)(char action, unsigned side);

/* A host's eject or insert also takes the drive back from the HLE tier. */
bool cyc_fds_eject(void)
{
    if (media.side < 0) return false;
    fds_hle_host_disk_change();
    bool ok = fds_drive_eject(CYC_FDS_SIDE_HOST);
    if (ok && cyc_fds_change_hook) cyc_fds_change_hook('E', 0);
    return ok;
}

bool cyc_fds_insert(unsigned side)
{
    if (media.side >= 0 || side >= media.count) return false;
    fds_hle_host_disk_change();
    bool ok = fds_drive_insert(side, CYC_FDS_SIDE_HOST);
    if (ok && cyc_fds_change_hook) cyc_fds_change_hook('I', side);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Registers                                                                 */
/* ------------------------------------------------------------------------- */

void fds_power_on(void)
{
    /* FDS.h:22-66: everything clear except the two I/O enables. */
    memset(&F, 0, sizeof(F));
    memset(&media.run, 0, sizeof(media.run));
    F.disk_regs = F.sound_regs = 1;
    fds_audio_set_profile(media.opt.profile);
    fds_audio_power_on();
    hw_cart.mirroring = HW_MIRROR_VERTICAL;    /* FdsLoader.cpp:141 */
    cyc_ring_push(CYC_EV_FDS_SIDE, CYC_FDS_SIDE_POWER_ON, media.side < 0 ? 0xFF : (uint32_t)media.side);
    fds_hle_power_on();
}

static void ack(uint16_t addr, uint8_t sources)
{
    uint8_t cleared = (uint8_t)((F.timer_irq ? sources & CYC_FDS_IRQ_TIMER : 0) |
                                (F.disk_irq ? sources & CYC_FDS_IRQ_DISK : 0));
    if (sources & CYC_FDS_IRQ_TIMER) F.timer_irq = 0;
    if (sources & CYC_FDS_IRQ_DISK) F.disk_irq = 0;
    if (cleared) cyc_ring_push(CYC_EV_FDS_IRQ_ACK, addr, cleared);
}

/* lr:350-420. */
static void register_write(uint16_t addr, uint8_t value)
{
    cyc_ring_push(CYC_EV_FDS_WRITE, addr, value);
    if ((!F.disk_regs && addr >= 0x4024 && addr <= 0x4026) || (!F.sound_regs && addr >= 0x4040)) return;
    switch (addr) {
    case 0x4020: F.irq_reload = (uint16_t)((F.irq_reload & 0xFF00) | value); break;
    case 0x4021: F.irq_reload = (uint16_t)((F.irq_reload & 0x00FF) | value << 8); break;
    case 0x4022:
        F.irq_repeat = value & 1;
        F.irq_enabled = (value & 2) && F.disk_regs;
        if (F.irq_enabled) F.irq_counter = F.irq_reload;
        else ack(addr, CYC_FDS_IRQ_TIMER);
        break;
    case 0x4023:
        F.disk_regs = value & 1;
        F.sound_regs = (value >> 1) & 1;
        if (!F.disk_regs) {
            F.irq_enabled = 0;
            ack(addr, CYC_FDS_IRQ_TIMER | CYC_FDS_IRQ_DISK);
        }
        break;
    case 0x4024:
        fds_hle_data();
        F.write_data = value;
        F.transfer = 0;
        ack(addr, CYC_FDS_IRQ_DISK);
        break;
    case 0x4025: {
        uint8_t was_on = F.motor_on;
        F.ctrl = value;
        F.motor_on = value & 1;
        F.reset_transfer = (value >> 1) & 1;
        F.read_mode = (value >> 2) & 1;
        hw_cart.mirroring = (value & 8) ? HW_MIRROR_HORIZONTAL : HW_MIRROR_VERTICAL;
        F.crc_control = (value >> 4) & 1;
        F.crc_enable = (value >> 6) & 1;
        F.transfer_irq = value >> 7;
        ack(addr, CYC_FDS_IRQ_DISK);
        if (was_on != F.motor_on) cyc_ring_push(CYC_EV_FDS_MOTOR, 0, F.motor_on);
        break;
    }
    case 0x4026: F.ext_out = value; break;
    default:
        if (addr >= 0x4040) fds_audio_write(addr, value);
        break;
    }
}

/* lr:422-486. False leaves the bus open. */
static bool register_read(uint16_t addr, uint8_t *value)
{
    const FdsProfile *p = prof();
    uint8_t v = *value;
    bool driven = false;
    if (F.sound_regs && addr >= 0x4040) {
        driven = fds_audio_read(addr, &v);
    } else if (F.disk_regs && addr >= 0x4030 && addr <= 0x4033) {
        driven = true;
        switch (addr) {
        case 0x4030:
            v &= p->open_4030;
            v |= F.timer_irq ? 0x01 : 0;
            v |= F.transfer ? 0x02 : 0;
            if (p->mirror_4030 && hw_cart.mirroring == HW_MIRROR_HORIZONTAL) v |= 0x08;
            if (crc_reported() && F.bad_crc) v |= 0x10;
            if (p->end_of_head_4030 && F.at_end) v |= 0x40;
            F.transfer = 0;
            ack(addr, CYC_FDS_IRQ_TIMER | CYC_FDS_IRQ_DISK);
            break;
        case 0x4031:
            fds_hle_data();
            F.transfer = 0;
            ack(addr, CYC_FDS_IRQ_DISK);
            v = F.read_data;
            break;
        case 0x4032: {
            fds_hle_status_read();
            bool in = media.side >= 0;
            v &= 0xF8;
            v |= !in ? 0x01 : 0;
            v |= (!in || !F.scanning) ? 0x02 : 0;
            v |= (!in || media.opt.write_protect) ? 0x04 : 0;
            break;
        }
        default: /* $4033 */
            if (p->battery_hw)
                v = (uint8_t)((F.ext_out & 0x7F) | (!F.reset_transfer ? 0x80 : 0));
            else
                v = F.ext_out;
            break;
        }
    }
    if (driven) {
        *value = v;
        cyc_ring_push(CYC_EV_FDS_READ, addr, v);
    }
    return driven;
}

void fds_cpu_write(uint16_t addr, uint8_t value)
{
    if (addr >= 0x6000) {
        if (addr < 0xE000) hw_code_store(&hw_cart.wram[addr - 0x6000], HW_CODE_PRG_RAM + (addr - 0x6000u), value);
        return;                                  /* $E000-$FFFF: the BIOS ROM */
    }
    if (addr <= 0x4092) register_write(addr, value);
}

bool fds_cpu_read(uint16_t addr, uint8_t *value)
{
    if (addr >= 0x6000) {                         /* $8000+ is read through prg_off */
        *value = hw_cart.wram[(addr - 0x6000) & 0x7FFF];
        return true;
    }
    if (addr <= 0x4092) return register_read(addr, value);
    return false;
}

bool fds_irq(void) { return F.timer_irq || F.disk_irq; }

/* ------------------------------------------------------------------------- */
/* The drive, one CPU cycle at a time                                        */
/* ------------------------------------------------------------------------- */

/* lr:335-348: the register shifts right and takes each data bit in at
 * the top, so a message followed by its CRC leaves 0 two bytes late. */
static void crc_augmented(uint8_t value)
{
    for (unsigned n = 1; n <= 0x80; n <<= 1) {
        unsigned carry = F.crc & 1;
        F.crc >>= 1;
        if (carry) F.crc ^= 0x8408;
        if (value & n) F.crc ^= 0x8000;
    }
}

/* m2:380-390: CRC-16/KERMIT, which reaches 0 right after the CRC bytes. */
static void crc_direct(uint8_t value)
{
    F.crc ^= value;
    for (unsigned n = 0; n < 8; ++n) F.crc = (uint16_t)((F.crc >> 1) ^ (0x8408u & (0u - (F.crc & 1u))));
}

static void crc_update(uint8_t value)
{
    if (prof()->crc_direct) crc_direct(value);
    else crc_augmented(value);
}

/* A write run ends when the drive leaves write mode, stops, rewinds or loses
 * its disk: one ring event with where it started, the bytes it stored and
 * how many of them changed the disk. */
static void write_run_end(void)
{
    FdsWriteRun *r = &media.run;
    if (!r->active) return;
    cyc_ring_push_len(CYC_EV_FDS_WRITE_RUN, (uint16_t)(r->changed > 0xFFFF ? 0xFFFF : r->changed),
                      (uint32_t)r->side << 24 | (r->start & 0xFFFFFF), r->bytes);
    memset(r, 0, sizeof(*r));
}

/* Blocks as the BIOS writes them: the first nonzero byte stored with CRC
 * enabled is the gap's end mark ($80), the next the block code, and the
 * block ends with the second byte stored under CRC control. */
static void write_run_byte(uint32_t at, uint8_t value, bool changed)
{
    FdsWriteRun *r = &media.run;
    if (!r->active) {
        memset(r, 0, sizeof(*r));
        r->active = true;
        r->side = media.side;
        r->start = at;
    }
    r->bytes++;
    r->changed += changed;
    if (!F.crc_enable) { r->block = 0; return; }
    if (r->block == 0 && value && !F.crc_control) { r->block = 1; r->mark = at; r->crc_bytes = 0; }
    else if (r->block == 1) { r->block = 2; r->code = value; }
    else if (r->block == 2 && F.crc_control && ++r->crc_bytes == 2) {
        cyc_ring_push_len(CYC_EV_FDS_WRITE_BLOCK, (uint16_t)(r->side << 8 | r->code), r->mark, at - r->mark + 1);
        r->block = 0;
    }
}

static void disk_write(uint32_t index, uint8_t value, uint16_t *flags)
{
    FdsSide *s = &media.sides[media.side];
    if (media.opt.write_protect || index >= s->len) return;
    bool changed = s->bytes[index] != value;
    if (changed) {
        s->bytes[index] = value;
        media.write_hash = (media.write_hash ^ ((uint64_t)media.side << 32 | index << 8 | value)) * 0x100000001B3ull;
        media.writes++;
        media.generation++;
    }
    *flags |= CYC_FDS_BYTE_STORED;
    write_run_byte(index, value, changed);
}

static void clock_byte(void)
{
    const FdsProfile *p = prof();
    FdsSide *s = &media.sides[media.side];
    uint8_t data = 0;
    uint16_t flags = 0;
    bool need_irq = F.transfer_irq != 0;
    if (!F.scanning) {
        cyc_ring_push(CYC_EV_FDS_READY, 0, F.position);
        fds_hle_ready();
    }
    F.scanning = 1;
    if (!F.reset_transfer) fds_hle_transfer();   /* a transfer (or its wait for a mark) is under way */
    if (F.read_mode) {
        write_run_end();
        /* lr:264-285, m2:301-327. */
        data = F.position < s->len ? s->bytes[F.position] : 0;
        if (!F.prev_crc_control) crc_update(data);
        if (!F.crc_enable) {
            F.gap_ended = 0;
            F.crc = 0;
            if (p->crc_direct) F.bad_crc = 0;
        } else if (data && !F.gap_ended) {
            F.gap_ended = 1;
            need_irq = false;
            flags |= CYC_FDS_BYTE_GAP_END;
        }
        if (F.gap_ended) {
            F.transfer = 1;
            F.read_data = data;
            flags |= CYC_FDS_BYTE_TRANSFER;
            if (need_irq) {
                if (!F.disk_irq) cyc_ring_push(CYC_EV_FDS_IRQ, 0, CYC_FDS_IRQ_DISK);
                F.disk_irq = 1;
                flags |= CYC_FDS_BYTE_IRQ;
            }
        }
        if (!F.prev_crc_control && F.crc_control) {
            /* The check runs whatever the profile; whether $4030.4 shows it
             * is crc_reported(). */
            F.bad_crc = F.crc != 0;
            cyc_ring_push(CYC_EV_FDS_CRC, F.bad_crc, F.crc);
        }
    } else {
        /* lr:286-313, m2:328-352. */
        flags |= CYC_FDS_BYTE_WRITE;
        if (!F.crc_control) {
            F.transfer = 1;
            data = F.write_data;
            flags |= CYC_FDS_BYTE_TRANSFER;
            if (need_irq) {
                if (!F.disk_irq) cyc_ring_push(CYC_EV_FDS_IRQ, 0, CYC_FDS_IRQ_DISK);
                F.disk_irq = 1;
                flags |= CYC_FDS_BYTE_IRQ;
            }
        }
        if (!F.crc_enable) {
            data = 0;
            if (p->crc_direct) F.crc = 0;
        }
        if (!F.crc_control) {
            crc_update(data);
        } else {
            if (!p->crc_direct && !F.prev_crc_control) {
                crc_augmented(0);        /* lr:302-306: finish the augmented CRC */
                crc_augmented(0);
            }
            data = (uint8_t)F.crc;
            F.crc >>= 8;
        }
        if (media.opt.write_at == CYC_FDS_WRITE_MESEN) {
            if (F.position >= 2) disk_write(F.position - 2, data, &flags);   /* lr:96-98 */
        } else {
            disk_write(F.position, data, &flags);                            /* m2:131 */
        }
        F.gap_ended = 0;
        if (p->crc_direct) F.bad_crc = 0;
    }
    if (F.crc_control) flags |= CYC_FDS_BYTE_CRC;
    cyc_ring_push(CYC_EV_FDS_BYTE, flags, (F.position & 0xFFFFFF) | (uint32_t)data << 24);
    F.prev_crc_control = F.crc_control;
    F.position++;
    if (F.position >= s->len) {
        /* lr:317-326: the drive stops at the end of the side. */
        write_run_end();
        F.motor_on = 0;
        F.at_end = 1;
        cyc_ring_push(CYC_EV_FDS_END, 0, s->len);
        cyc_ring_push(CYC_EV_FDS_MOTOR, 1, 0);
        if (p->end_irq && F.transfer_irq) {
            if (!F.disk_irq) cyc_ring_push(CYC_EV_FDS_IRQ, 0, CYC_FDS_IRQ_DISK);
            F.disk_irq = 1;              /* m2:359-364 */
        }
    } else {
        F.delay = p->byte_delay;
    }
}

void fds_cpu_clock(void)
{
    /* lr:103-116: the timer. It counts down from the reload value and
     * fires on the cycle after it reaches 0. */
    if (F.irq_enabled) {
        if (F.irq_counter == 0) {
            if (!F.timer_irq) cyc_ring_push(CYC_EV_FDS_IRQ, 0, CYC_FDS_IRQ_TIMER);
            F.timer_irq = 1;
            F.irq_counter = F.irq_reload;
            if (!F.irq_repeat) F.irq_enabled = 0;
        } else {
            F.irq_counter--;
        }
    }
    fds_audio_clock();                  /* lr:233: the sound unit, every cycle */
    /* lr:235-252: no disk or no motor -> the head is at the end; the
     * motor turning on rewinds it and starts the spin-up delay. */
    if (media.side < 0 || !F.motor_on) {
        write_run_end();
        F.end_of_head = 1;
        F.scanning = 0;
        return;
    }
    if (F.reset_transfer && !F.scanning) return;
    if (F.end_of_head) {
        write_run_end();
        F.delay = prof()->spinup;
        F.end_of_head = 0;
        F.at_end = 0;
        F.position = 0;
        F.gap_ended = 0;
        cyc_ring_push(CYC_EV_FDS_REWIND, 0, F.delay);
        fds_hle_rewind();
        return;
    }
    if (F.delay > 0) {
        F.delay--;
        return;
    }
    clock_byte();
}

/* ------------------------------------------------------------------------- */
/* Native device intervals (hw_mapper.h hw_cart_native_deadline)             */
/* ------------------------------------------------------------------------- */

/* The RAM Adapter as a set of deadlines instead of a per-cycle clock. What
 * the program can observe of the timer and the drive is /IRQ and the
 * registers; a register access is an ordinary bus cycle that ends a native
 * interval (hw_cycle_start publishes it first), so between two accesses only
 * an IRQ edge is visible. The deadline is the number of clocks that cannot
 * assert /IRQ; fds_native_run() then advances the timer and the drive to the
 * end of the interval event by event, and keeps the sound unit on every
 * cycle in order with the APU (the mixer samples both). */

uint64_t fds_native_quiet_cycles, fds_native_event_cycles;
uint64_t fds_native_refusals[FDS_NATIVE_REFUSALS];

/* Clocks before the drive next runs clock_byte (UINT32_MAX: none until a
 * register write or a disk change, both outside any interval). */
static uint32_t drive_clocks_before_byte(void)
{
    if (media.side < 0 || !F.motor_on) return UINT32_MAX;
    if (F.reset_transfer && !F.scanning) return UINT32_MAX;
    if (F.end_of_head) return 1u + prof()->spinup;     /* the rewind clock, then the spin-up */
    return F.delay;
}

unsigned fds_native_deadline(void)
{
    if (F.timer_irq || F.disk_irq) { ++fds_native_refusals[FDS_NATIVE_REFUSE_ASSERTED]; return 0; }
    uint32_t limit = 65535, drive = UINT32_MAX;
    /* lr:103-116: clocks 1..counter count down; the next one fires. */
    if (F.irq_enabled && F.irq_counter < limit) limit = F.irq_counter;
    /* Every disk IRQ (a byte's transfer, Mesen2's end of side) needs $4025.7
     * and is raised by clock_byte. */
    if (F.transfer_irq) drive = drive_clocks_before_byte();
    if (drive < limit) {
        if (!drive) ++fds_native_refusals[FDS_NATIVE_REFUSE_DRIVE];
        return drive;
    }
    if (!limit) ++fds_native_refusals[FDS_NATIVE_REFUSE_TIMER];
    return limit;
}

/* Clocks from now in which the timer only counts down and the drive does
 * nothing or only counts its delay down: each of them is exactly the sound
 * unit's clock. 0: the next clock is an event (fds_cpu_clock in full). */
static uint32_t quiet_clocks(void)
{
    uint32_t q = UINT32_MAX;
    if (F.irq_enabled) q = F.irq_counter;
    if (media.side < 0 || !F.motor_on) {
        /* the head is parked once the first such clock has run */
        if (!F.end_of_head || F.scanning || media.run.active) return 0;
    } else if (!(F.reset_transfer && !F.scanning)) {
        if (F.end_of_head) return 0;
        if (F.delay < q) q = F.delay;
    }
    return q;
}

void fds_native_run(unsigned cycles, void (*after_cycle)(void))
{
    uint64_t start = hw.cycles;
    unsigned i = 0;
    while (i < cycles) {
        uint32_t quiet = quiet_clocks();
        if (quiet > cycles - i) quiet = cycles - i;
        if (quiet) {
            if (F.irq_enabled) F.irq_counter = (uint16_t)(F.irq_counter - quiet);
            if (media.side >= 0 && F.motor_on && !(F.reset_transfer && !F.scanning)) F.delay -= quiet;
            for (uint32_t k = 0; k < quiet; ++k, ++i) {
                hw.cycles = start + i;      /* the sound unit's ring events keep their cycle */
                fds_audio_clock();
                hw.cycles = start + i + 1;
                if (after_cycle) after_cycle();
            }
            fds_native_quiet_cycles += quiet;
            continue;
        }
        hw.cycles = start + i;
        fds_cpu_clock();
        hw.cycles = start + i + 1;
        if (after_cycle) after_cycle();
        ++i;
        ++fds_native_event_cycles;
    }
    hw.cycles = start;
}

/* ------------------------------------------------------------------------- */
/* Comparison                                                                */
/* ------------------------------------------------------------------------- */

uint64_t fds_state_hash(uint64_t acc)
{
    const uint8_t *b = (const uint8_t *)&F;
    for (size_t i = 0; i < sizeof(F); ++i) acc = acc * 131 + b[i];
    acc = acc * 131 + (uint64_t)(media.side + 1);
    acc = acc * 131 + (uint64_t)media.opt.profile;
    acc = acc * 131 + (uint64_t)media.opt.write_at;
    return fds_hle_state_hash(acc);
}

/* The disks are memory a program can read back after writing them. */
/* ---- state (cyc_state.c) ---- */

size_t fds_media_snapshot_size(void) { return sizeof(media); }
void   fds_media_snapshot(void *buf) { memcpy(buf, &media, sizeof(media)); }
void   fds_media_restore(const void *buf)
{
    /* the sides themselves are not in a snapshot: the drive (not clocked in
     * isolation) is the only writer of their bytes */
    FdsSide *sides = media.sides;
    unsigned count = media.count;
    memcpy(&media, buf, sizeof(media));
    media.sides = sides;
    media.count = count;
}

/* Serialized: the options, the side in the drive, the change counters, the
 * write run, then per side its base identity (length, CRC-32 of the stream the
 * loader built: a state of another image is refused) and its bytes now. */
typedef struct {
    CycFdsOptions opt;
    uint32_t count;
    int32_t  side;
    uint8_t  qd;
    uint64_t write_hash;
    uint32_t writes;
    uint64_t generation;
    FdsWriteRun run;
} FdsMediaHead;

size_t fds_media_serialize(uint8_t *buf, size_t cap)
{
    size_t need = sizeof(FdsMediaHead);
    for (unsigned s = 0; s < media.count; ++s) need += 12 + media.sides[s].len;
    if (!buf || cap < need) return need;
    FdsMediaHead h;
    memset(&h, 0, sizeof(h));
    h.opt = media.opt;
    h.count = media.count;
    h.side = media.side;
    h.qd = media.qd;
    h.write_hash = media.write_hash;
    h.writes = media.writes;
    h.generation = media.generation;
    h.run = media.run;
    memcpy(buf, &h, sizeof(h));
    size_t at = sizeof(h);
    for (unsigned s = 0; s < media.count; ++s) {
        const FdsSide *d = &media.sides[s];
        uint32_t base_crc = nes_crc32(0, d->base, d->base_len);
        memcpy(buf + at, &d->base_len, 4);
        memcpy(buf + at + 4, &base_crc, 4);
        memcpy(buf + at + 8, &d->len, 4);
        memcpy(buf + at + 12, d->bytes, d->len);
        at += 12 + d->len;
    }
    return at;
}

bool fds_media_deserialize(const uint8_t *buf, size_t len, bool apply)
{
    FdsMediaHead h;
    if (len < sizeof(h)) return false;
    memcpy(&h, buf, sizeof(h));
    if (h.count != media.count || memcmp(&h.opt, &media.opt, sizeof(h.opt)) ||
        h.side < -1 || h.side >= (int32_t)media.count)
        return false;
    size_t at = sizeof(h);
    for (unsigned s = 0; s < media.count; ++s) {
        uint32_t base_len, base_crc, n;
        if (len - at < 12) return false;
        memcpy(&base_len, buf + at, 4);
        memcpy(&base_crc, buf + at + 4, 4);
        memcpy(&n, buf + at + 8, 4);
        if (base_len != media.sides[s].base_len || base_crc != nes_crc32(0, media.sides[s].base, base_len) ||
            !n || len - at - 12 < n)
            return false;
        at += 12 + n;
    }
    if (at != len) return false;
    if (!apply) return true;
    at = sizeof(h);
    for (unsigned s = 0; s < media.count; ++s) {
        uint32_t n;
        memcpy(&n, buf + at + 8, 4);
        FdsSide *d = &media.sides[s];
        if (n != d->len) {
            uint8_t *grown = (uint8_t *)realloc(d->bytes, n);
            if (!grown) return false;
            d->bytes = grown;
            d->len = n;
        }
        memcpy(d->bytes, buf + at + 12, n);
        at += 12 + n;
    }
    media.side = h.side;
    media.qd = h.qd;
    media.write_hash = h.write_hash;
    media.writes = h.writes;
    /* Generations only move forward: the loaded disk is a change the host's
     * disk save has not written (its bookkeeping compares generations). */
    media.generation++;
    media.run = h.run;
    return true;
}

uint64_t fds_media_hash(uint64_t h)
{
    return cyc_trace_mix(h, media.write_hash ^ ((uint64_t)(media.side + 1) << 56));
}

void fds_state_dump(void *file)
{
    FILE *f = (FILE *)file;
    fprintf(f, "fds.side %d\nfds.profile %d\nfds.irq_reload %04X\nfds.irq_counter %04X\nfds.irq_enabled %u\n"
               "fds.irq_repeat %u\nfds.disk_regs %u\nfds.sound_regs %u\nfds.write_data %02X\nfds.ctrl %02X\n"
               "fds.ext_out %02X\nfds.timer_irq %u\nfds.disk_irq %u\nfds.transfer %u\nfds.read_data %02X\n"
               "fds.bad_crc %u\nfds.end_of_head %u\nfds.gap_ended %u\nfds.scanning %u\nfds.prev_crc_control %u\n"
               "fds.at_end %u\nfds.crc %04X\nfds.delay %u\nfds.position %u\nfds.disk_writes %u\n",
            media.side, (int)media.opt.profile, F.irq_reload, F.irq_counter, F.irq_enabled, F.irq_repeat,
            F.disk_regs, F.sound_regs, F.write_data, F.ctrl, F.ext_out, F.timer_irq, F.disk_irq, F.transfer,
            F.read_data, F.bad_crc, F.end_of_head, F.gap_ended, F.scanning, F.prev_crc_control, F.at_end, F.crc,
            F.delay, F.position, media.writes);
}
