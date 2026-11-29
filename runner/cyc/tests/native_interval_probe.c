/* Compare independent PPU/APU ownership with the original coupled clock.
 * Both modes query identical interval boundaries; only the candidate uses
 * the interval executor. Hashes include devices, bus, RAM and raster output. */
#include "hw_internal.h"
#include "hw.h"
#include "cpu6502.h"
#include "cyc_state.h"
#include "cyc_mod.h"
#include "cyc_trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool ok, const char *what)
{
    if (!ok) { fprintf(stderr, "FAIL: %s\n", what); exit(1); }
}

/* Exercise the maximum isolated credit without advancing physical devices.
 * The final legal reservation fills both halves; the next needs a publish. */
static void cursor_count_boundary(void)
{
#if NESRECOMP_HEADROOM_COUNTERS
    HwNativeInterval saved=hw_native_interval;int stalls=hw_dma_stalls;
    hw_native_interval.enabled=true;hw_native_interval.credit=UINT16_MAX;
    hw_native_interval.pending=0;
    for(unsigned i=0;i<UINT16_MAX;++i)
        check(hw_native_reserve_fetch(),"maximum counted reservation");
    check(!hw_native_interval.credit && hw_native_pending_cycles()==UINT16_MAX &&
          hw_native_pending_fetches()==UINT16_MAX && hw_native_interval.pending==UINT32_MAX,
          "both cursor halves retain65535 without overflow");
    hw_native_interval=saved;hw_dma_stalls=stalls;
#endif
}

static void access_bus(uint16_t addr, uint8_t value, bool write)
{
    hw_cycle_start(addr, write ? HW_WRITE : HW_READ);
    if (write) hw_write(addr, value); else (void)hw_read(addr);
    hw_cycle_finish(false);
}

/* CPU-clocked IRQ counters: program each board's counter to fire within a
 * few hundred cycles, and acknowledge it later so intervals resume. The
 * board deadline (hw_cart_native_deadline) must stop every interval before
 * the clock that asserts /IRQ; the coupled clock is the reference. */
static unsigned board_irq_edges;
static void board_irq_stimulus(unsigned i)
{
    unsigned phase = i % 257;
    uint8_t lo = (uint8_t)(i >> 3), mode = (i & 2048) ? 1 : 0;
    if (phase < 20 || phase > 26) return;
    switch (hw_cart.mapper) {
    case 69:   /* FME-7: $8000 command, $A000 parameter */
        if (phase == 20) { access_bus(0x8000, 0x0e, true); access_bus(0xa000, lo, true); }
        if (phase == 21) { access_bus(0x8000, 0x0f, true); access_bus(0xa000, 0, true); }
        if (phase == 22 || phase == 26) { access_bus(0x8000, 0x0d, true); access_bus(0xa000, phase == 22 ? 0x81 : 0, true); }
        break;
    case 21:   /* VRC4a: latch $F000/$F002, control $F004, acknowledge $F006 */
    case 24: case 85: {   /* VRC6 $F000-$F002; VRC7 $E008 latch, $F000 control, $F008 acknowledge */
        uint16_t latch = hw_cart.mapper == 85 ? 0xe008 : 0xf000;
        uint16_t control = hw_cart.mapper == 21 ? 0xf004 : hw_cart.mapper == 24 ? 0xf001 : 0xf000;
        uint16_t ack = hw_cart.mapper == 21 ? 0xf006 : hw_cart.mapper == 24 ? 0xf002 : 0xf008;
        if (phase == 20) access_bus(latch, (uint8_t)(0xf0 | (lo & 0x0f)), true);
        if (phase == 20 && hw_cart.mapper == 21) access_bus(0xf002, 0x0f, true);
        if (phase == 21) access_bus(control, (uint8_t)(0x03 | (mode ? 4 : 0)), true);
        if (phase == 26) access_bus(ack, 0, true);
        break;
    }
    case 19:   /* N163: $5000 low, $5800 high + enable */
        if (phase == 20) access_bus(0x5000, (uint8_t)(0x80 | lo), true);
        if (phase == 21) access_bus(0x5800, 0xff, true);
        if (phase == 26) access_bus(0x5800, 0x7f, true);
        break;
    case 65:   /* Irem H3001: reload $9005/$9006, $9004 reload+acknowledge, $9003 enable */
        if (phase == 20) { access_bus(0x9005, 0, true); access_bus(0x9006, lo, true); }
        if (phase == 21) { access_bus(0x9004, 0, true); access_bus(0x9003, 0x80, true); }
        if (phase == 26) access_bus(0x9004, 0, true);
        break;
    case 67:   /* Sunsoft-3: $C800 high then low, $D800 enable */
        if (phase == 20) { access_bus(0xc800, 0, true); access_bus(0xc800, lo, true); }
        if (phase == 21) access_bus(0xd800, 0x10, true);
        if (phase == 26) { access_bus(0x8000, 0, true); access_bus(0xd800, 0, true); }
        break;
    case 18:   /* Jaleco SS88006: reload nibbles $E000-$E003, $F000 reload, $F001 control */
        if (phase == 20) { access_bus(0xe000, lo, true); access_bus(0xe001, (uint8_t)(lo >> 4), true);
                           access_bus(0xe002, 0, true); access_bus(0xe003, 0, true); }
        if (phase == 21) { access_bus(0xf000, 0, true); access_bus(0xf001, (uint8_t)(mode ? 0x09 : 0x01), true); }
        if (phase == 26) access_bus(0xf001, 0, true);
        break;
    case 16:   /* Bandai FCG: $800B/$800C counter, $800A enable/acknowledge */
        if (phase == 20) { access_bus(0x800b, lo, true); access_bus(0x800c, 0, true); }
        if (phase == 21) access_bus(0x800a, 1, true);
        if (phase == 26) access_bus(0x800a, 0, true);
        break;
    case 40:   /* $8000 disable/acknowledge, $A000 enable */
        if (phase == 21) access_bus(0xa000, 0, true);
        if (phase == 26 && (i & 4096)) access_bus(0x8000, 0, true);
        break;
    case 73:   /* VRC3: latch nibbles $8000-$B000, $C000 control, $D000 acknowledge */
        if (phase == 20) { access_bus(0x8000, lo, true); access_bus(0x9000, (uint8_t)(lo >> 4), true);
                           access_bus(0xa000, 0x0f, true); access_bus(0xb000, 0x0f, true); }
        if (phase == 21) access_bus(0xc000, (uint8_t)(0x02 | (mode ? 4 : 0)), true);
        if (phase == 26) access_bus(0xd000, 0, true);
        break;
    case 2: case 3: case 7:
        if (phase == 20) access_bus(0x8000, (uint8_t)(i >> 8), true);
        break;
    }
}

static void stimulus(unsigned i)
{
    board_irq_stimulus(i);
    if (hw_cart.mapper == 4) {
        switch (i % 257) {
        case 11: access_bus(0xc000, (uint8_t)(i >> 8), true); break;
        case 12: access_bus(0xc001, 0, true); break;
        case 13: access_bus(0xe001, 0, true); break;
        case 14: access_bus(0xe000, 0, true); break;
        case 15: access_bus(0x8000, (uint8_t)(i >> 8), true); break;
        case 16: access_bus(0x8001, (uint8_t)(i >> 4), true); break;
        }
    } else if (hw_cart.mapper == 66 && i % 257 == 11) {
        access_bus(0x8000, (uint8_t)((i >> 8) & 0x11), true);
    }
    switch (i % 1031) {
    case 0: access_bus(0x2001, (i & 2048) ? 0x1e : 0, true); break;
    case 1: access_bus(0x2000, (uint8_t)((i >> 5) & 0x7f), true); break;
    case 2: access_bus(0x2005, (uint8_t)i, true); break;
    case 3: access_bus(0x2005, (uint8_t)(i >> 4), true); break;
    case 4: access_bus(0x4014, 2, true); break;
    case 5: access_bus(0x4017, (i & 4096) ? 0 : 0x40, true); break;
    case 6: access_bus(0x4010, 0x8f, true); break;
    case 7: access_bus(0x4013, 1, true); break;
    case 8: access_bus(0x4015, (i & 8192) ? 0x1f : 0x0f, true); break;
    case 9: access_bus(0x4015, 0, false); break;
    case 10: access_bus(0x2002, 0, false); break;
    default: access_bus((uint16_t)(i & 0x7ff), 0, false); break;
    }
}

static uint8_t operand_observer(uint16_t pc, uint16_t addr, uint8_t value)
{
    (void)pc; (void)addr;
    check(!hw_native_interval.pending && !hw_native_interval.credit,
          "operand observer sees committed hardware");
    return value;
}

static void cursor_stimulus(unsigned i)
{
    (void)cpu_fetch_rom(0x8123, 0x63);
    uint16_t addr = (uint16_t)(i & 0x1fff);
    uint8_t value = cpu_read(addr, CYC_POLL);
    if (hw_native_interval.pending) check(hw_dma_stalls == 0, "fast cycle has no DMA stalls");
    value = cpu_ram_read_value(0x8123, addr, value);
    cpu_write(addr, (uint8_t)(value + i), CYC_DONE);
    (void)cpu_read_rom(0x8124, 0x8c, CYC_POLL | CYC_DONE);
    if (i % 17 == 0 && cyc_cpu_rts_observer) cyc_cpu_rts_observer();
    if (i % 37 == 0) stimulus(i);
}

static void return_observer(void)
{
    check(!hw_native_interval.pending && !hw_native_interval.credit,
          "return observer sees committed hardware");
}

/* Cross two complete five-step sequences with no writes in between. This
 * covers the long gap after22371 and the adjacent37281/37282 events. */
static void apu_five_step_cases(bool reference)
{
    access_bus(0x4017, 0xc0, true);
    access_bus(0x2001, 0x1e, true);
    for (unsigned i = 0; i < 80000;) {
        unsigned n = hw_native_interval_limit();
        if (!n || reference) { access_bus(0, 0, false); ++i; }
        else {
            if (n > 80000 - i) n = 80000 - i;
            unsigned checkpoint = 4096 - i % 4096;
            if (n > checkpoint) n = checkpoint;
            hw.cpu_addr = 0; hw.cpu_reading = 1;
            hw.data_driven = 1; hw.data_bus = hw.internal_bus = hw.ram[0];
            hw_native_interval_run(n); i += n;
        }
        if (i % 4096 == 0)
            printf("five-step %u %016llx %016llx\n", i,
                   (unsigned long long)cyc_hw_state_hash(),
                   (unsigned long long)cyc_mem_state_hash());
    }
    printf("five-step %016llx %016llx\n",
           (unsigned long long)cyc_hw_state_hash(),
           (unsigned long long)cyc_mem_state_hash());
}

/* Sweep all DMC rates and request phases. Every allowed interval crosses
 * ordinary output-bit events but must stop before a memory-reader request.
 * Alternating $4015 reads/writes, sprite DMA and controller accesses around
 * the sweep also retain the original DMA side effects and cancellation. */
static void dmc_deadline_cases(bool reference)
{
    unsigned spans = 0, admitted = 0;
    access_bus(0x4017, 0x40, true);
    access_bus(0x2000, 0, true);
    access_bus(0x2001, 0x1e, true);
    for (unsigned rate = 0; rate < 16; ++rate) {
        access_bus(0x4015, 0, true);
        access_bus(0x4010, (uint8_t)(0x40 | rate), true);
        access_bus(0x4012, (uint8_t)(rate * 7), true);
        access_bus(0x4013, 1, true);
        access_bus(0x4015, 0x10, true);
        for (unsigned i = 0; i < 10000;) {
            unsigned n = hw_native_interval_limit();
            if (n > 10000 - i) n = 10000 - i;
            unsigned checkpoint = 257 - i % 257;
            if (n > checkpoint) n = checkpoint;
            if (!n || reference) { access_bus(0, 0, false); ++i; }
            else {
                hw.cpu_addr = 0; hw.cpu_reading = 1;
                hw.data_driven = 1; hw.data_bus = hw.internal_bus = hw.ram[0];
                hw_native_interval_run(n); i += n;
                ++spans; admitted += n;
            }
            if (i % 257 == 0)
                printf("dmc %u %u %016llx %016llx\n", rate, i,
                       (unsigned long long)cyc_hw_state_hash(),
                       (unsigned long long)cyc_mem_state_hash());
        }
        ApuDmcView dmc;
        apu_debug_dmc(&dmc);
        check(dmc.playing && dmc.enable && dmc.bytes,
              "looping DMC reader commits delayed enable and sample fetches");
        access_bus(0x4016, 1, true);
        access_bus(0x4016, 0, true);
        for (unsigned j = 0; j < 8; ++j) access_bus(0x4016, 0, false);
        access_bus(0x4014, 2, true);
        access_bus(0x4015, 0, false);
        printf("dmc-end %u %016llx %016llx\n", rate,
               (unsigned long long)cyc_hw_state_hash(),
               (unsigned long long)cyc_mem_state_hash());
    }
    if (!reference) check(spans > 100 && admitted > 10000,
                          "DMC playback admits independent intervals");
    access_bus(0x4015, 0, true);
}

static void sprite_output_cases(bool reference)
{
    static const uint8_t positions[] = { 0, 1, 2, 7, 8, 9, 15, 16, 239, 240, 255 };
    static const uint8_t planes[] = { 0, 0xff, 0x80, 0x01, 0xaa, 0x55, 0x81 };
    for (unsigned q = 0; q < 96; ++q) {
        static const unsigned periods[] = { 0, 1, 2, 7, 8, 23, 127, 2047 };
        unsigned period = periods[q % 8];
        access_bus(0x4002, (uint8_t)period, true);
        access_bus(0x4003, (uint8_t)(0x80 | period >> 8), true);
        access_bus(0x400a, (uint8_t)period, true);
        access_bus(0x400b, (uint8_t)(0x80 | period >> 8), true);
        access_bus(0x400e, (uint8_t)(q & 15), true);
        access_bus(0x400f, 0x80, true);
        access_bus(0x2001, q % 3 == 0 ? 0x0a : q % 3 == 1 ? 0x14 : 0x1e, true);
        unsigned limit = 0, wait;
        for (wait = 0; wait < 100000; ++wait) {
            limit = hw_native_interval_limit();
            if (limit >= 12 && ppu.scanline < 240) break;
            access_bus(0, 0, false);
        }
        check(wait < 100000, "reach stable sprite fixture");
        for (unsigned i = 0; i < 8; ++i) {
            ppu.spr_x[i] = q % 4 ? positions[(q + i * 3) % sizeof(positions)] : (uint8_t)(q % 9);
            ppu.spr_lo[i] = planes[(q + i) % sizeof(planes)];
            ppu.spr_hi[i] = planes[(q * 3 + i) % sizeof(planes)];
            ppu.spr_attr[i] = (uint8_t)(q * 29u + i * 11u);
        }
        ppu.fine_x = (uint8_t)(q & 7);
#if NESRECOMP_PPU_HLE
        ppu.bg_pixels = 0x924936c9u ^ (q * 0x01020408u);
        ppu.attr_pixels = 0xe4e4e4e4u;
#else
        ppu.bg_lo = 0xa57c; ppu.bg_hi = 0x65a3;
        ppu.attr_lo = 0x5a; ppu.attr_hi = 0xa5;
#endif
        ppu.can_s0hit = ppu.cur_has_s0 = 1;
        ppu.s0hit = ppu.s0hit_late = ppu.s0hit_pending1 = ppu.s0hit_pending2 = 0;
        unsigned n = q % 4 == 0 ? limit : (q % limit) + 1;
        if (reference) {
            for (unsigned j = 0; j < n; ++j) access_bus(0, 0, false);
        } else {
            hw.cpu_addr = 0; hw.cpu_reading = 1;
            hw.data_driven = 1; hw.data_bus = hw.internal_bus = hw.ram[0];
            hw_native_interval_run(n);
        }
        printf("sprite %u %016llx %016llx\n", q,
               (unsigned long long)cyc_hw_state_hash(),
               (unsigned long long)cyc_mem_state_hash());
    }
    if (!reference) {
#if !NESRECOMP_PPU_FRAME
        check(ppu_native_sprite_spans > 10, "prepared sprite output exercised");
#endif
        check(apu_native_event_spans > 10, "APU event spans exercised");
    }
}

/* Rendering-on VBlank: acknowledge real NMI edges, then retain the asserted
 * input while the device cursor owns settled nonvisible intervals. Register
 * accesses, status reads and frame/pre-render boundaries use the bus clock. */
static void idle_output_cases(bool reference)
{
    unsigned idle_spans = 0, high_spans = 0, edges = 0;
    bool decay = false;
    /* Let the real power-on register-write inhibit expire. */
    for (unsigned i = 0; i < 30000; ++i) access_bus(0, 0, false);
    access_bus(0x4017, 0x40, true);
    access_bus(0x4015, 0, true);
    access_bus(0x2000, 0x80, true);
    access_bus(0x2001, 0x1e, true);
    for (unsigned q = 0; q < 64; ++q) {
        if (q >= 24 && q % 11 == 0) access_bus(0x2001, (q & 1) ? 0 : 0x1e, true);
        if (q >= 24 && q % 7 == 0) access_bus(0x2002, 0, false);
        if (q >= 24 && q % 13 == 0) access_bus(0x2000, (q & 1) ? 0 : 0x80, true);
        for (unsigned i = 0; i < 2048;) {
            if (cpu.nmi_edge) { ++edges; cpu.nmi_edge = 0; }
            unsigned n = hw_native_interval_limit();
            if (n > 2048 - i) n = 2048 - i;
            if (n && ppu.scanline >= 240) {
                if (!decay && n >= 3) {
                    /* Cross two actual decay deadlines within this span. */
                    ppu.io_bus = 0x81;
                    ppu.io_decay_clock = 900;
                    ppu.io_decay_next = ppu.io_decay_deadline[0] = 902;
                    ppu.io_decay_deadline[7] = 907;
                    decay = true;
                }
                ++idle_spans;
                high_spans += cpu.nmi_input != 0;
                cpu.nmi_edge = 1;
                check(!hw_native_interval_limit(), "pending NMI edge refusal");
                cpu.nmi_edge = 0;
            }
            if (!n || reference) { access_bus(0, 0, false); ++i; }
            else {
                hw.cpu_addr = 0; hw.cpu_reading = 1;
                hw.data_driven = 1; hw.data_bus = hw.internal_bus = hw.ram[0];
                hw_native_interval_run(n); i += n;
            }
        }
        printf("idle %u %016llx %016llx %u%u %u\n", q,
               (unsigned long long)cyc_hw_state_hash(),
               (unsigned long long)cyc_mem_state_hash(),
               cpu.nmi_input, cpu.nmi_edge, edges);
    }
    if (idle_spans <= 10 || high_spans <= 10)
        fprintf(stderr, "idle coverage mapper=%u align=%u spans=%u high=%u edges=%u\n",
                hw_cart.mapper, hw.align, idle_spans, high_spans, edges);
    check(idle_spans > 10 && high_spans > 10, "settled VBlank and high NMI exercised");
    check(decay, "idle decay deadlines exercised");
    access_bus(0x2000, 0, true);
    cpu.nmi_edge = 0;
}

/* Sprite DMA from many start points: VBlank lines (the native transfer),
 * the pre-render edge and a visible line (outside the OAM store window), a
 * held $4016, a ROM page, $2003 offsets including the attribute mask, I/O
 * latch decay deadlines inside the transfer, rendering off, and sample DMA at
 * every rate colliding with it. A build without the native transfer must
 * print exactly the same rows (test_native_intervals.py). */
static void oam_transfer_cases(void)
{
    uint64_t native_before = hw_native_oam_cycles;
    for (unsigned i = 0; i < sizeof(hw.ram); ++i) hw.ram[i] = (uint8_t)(i * 7u + 3u + (i >> 8));
    access_bus(0x4017, 0x40, true);
    for (unsigned q = 0; q < 112; ++q) {
        unsigned rate = q % 16;
        access_bus(0x4015, 0, true);
        if (q % 3) {
            access_bus(0x4010, (uint8_t)(0x40 | rate), true);
            access_bus(0x4012, (uint8_t)q, true);
            access_bus(0x4013, 1, true);
            access_bus(0x4015, 0x10, true);
        }
        access_bus(0x2000, q % 4 == 1 ? 0 : 0x80, true);
        access_bus(0x2001, q % 5 == 4 ? 0 : 0x1e, true);
        unsigned line = q % 8 == 7 ? 100u : q % 8 == 6 ? 260u : 241u + q % 17u;
        unsigned dot = (q * 37u) % 330u;
        for (unsigned guard = 0; guard < 200000; ++guard) {
            if ((unsigned)ppu.scanline == line && (unsigned)ppu.dot >= dot) break;
            access_bus(0, 0, false);
            cpu.nmi_edge = 0;
        }
        cpu.nmi_edge = 0;
        if (q % 7 == 3) {
            /* Decay deadlines that fall inside the transfer's first gap. */
            ppu.io_bus = 0x81;
            ppu.io_decay_next = ppu.io_decay_deadline[0] = ppu.io_decay_clock + 2;
            ppu.io_decay_deadline[7] = ppu.io_decay_clock + 7;
        }
        access_bus(0x2003, (uint8_t)(q * 5u), true);
        uint8_t page = q % 11 == 5 ? 0x80 : q % 11 == 8 ? 0x60 : (uint8_t)(q % 8u);
        access_bus(0x4014, page, true);
        int stalls = 0;
        access_bus(q % 13 == 6 ? 0x4016 : (uint16_t)(0x0100 + q), 0, false);
        stalls = hw_dma_stalls;
        for (unsigned j = 0; j < 8; ++j) access_bus((uint16_t)j, 0, false);
        printf("oam %u %d %016llx %016llx\n", q, stalls,
               (unsigned long long)cyc_hw_state_hash(),
               (unsigned long long)cyc_mem_state_hash());
    }
    access_bus(0x4015, 0, true);
    access_bus(0x2000, 0, true);
    cpu.nmi_edge = 0;
#if NESRECOMP_NATIVE_OAM_DMA
    check(hw_native_oam_cycles - native_before > 112u * 128u, "native OAM transfers exercised");
#else
    check(hw_native_oam_cycles == native_before, "reference build keeps every sprite DMA cycle coupled");
#endif
}

int main(int argc, char **argv)
{
    cursor_count_boundary();
    bool reference = argc > 1 && strstr(argv[1], "reference") != NULL;
    bool cursor = argc > 1 && strstr(argv[1], "cpu") != NULL;
    cyc_set_audio_synthesis(argc > 1 && strstr(argv[1], "band") != NULL
        ? CYC_AUDIO_SYNTH_BAND_LIMITED : CYC_AUDIO_SYNTH_LEGACY);
    static uint8_t image[16 + 65536 + 16384];
    /* The first four run every case at every alignment; the rest (plain
     * discrete boards and CPU-clocked IRQ counters/expansion audio) run the
     * idle, OAM and stimulus cases at two alignments. */
    static const unsigned mappers[] = { 0, 1, 4, 66, 2, 3, 7, 69, 21, 24, 85, 19, 65, 67, 18, 16, 40, 73 };
    memcpy(image, "NES\032", 4);
    for (size_t i = 16; i < sizeof(image); ++i) image[i] = (uint8_t)(i * 37u + (i >> 3));
    for (unsigned board = 0; board < sizeof(mappers) / sizeof(mappers[0]); ++board) {
        unsigned mapper = mappers[board];
        image[4] = mapper >= 4 ? 4 : 2;
        image[5] = mapper == 73 ? 0 : mapper == 40 ? 1 : mapper >= 4 ? 2 : 1;
        image[6] = (uint8_t)(mapper << 4);
        image[7] = (uint8_t)(mapper & 0xf0);
        bool core = board < 4;
        board_irq_edges = 0;
        for (unsigned align = 0; align < 4; ++align) {
            if (!core && (align == 1 || align == 2)) continue;
            check(cyc_load_ines(image, 16u + image[4] * 16384u + image[5] * 8192u), "load fixture");
            check(cyc_set_region(CYC_REGION_NTSC), "region");
            cyc_power_on((uint8_t)align);
            check(cyc_audio_enable(align & 1 ? 48000 : 44100), "idle audio");
            check(cyc_zapper_attach(2), "idle Zapper");
            cyc_set_zapper(120, 100, true);
            idle_output_cases(reference);
            oam_transfer_cases();
            cyc_power_on((uint8_t)align);
            check(cyc_audio_enable(align & 1 ? 48000 : 44100), "audio");
            check(cyc_zapper_attach(2), "Zapper");
            cyc_set_zapper(120, 100, true);
            access_bus(0x4017, 0x40, true);
            access_bus(0x4015, 0x0f, true);
            for (unsigned i = 0; i < 16; ++i)
                access_bus((uint16_t)(0x4000 + i), (uint8_t)(i * 31u + 7), true);
            for (unsigned i = 0; i < sizeof(hw.ram); ++i) hw.ram[i] = (uint8_t)(i * 13u);
            access_bus(0x2001, 0x1e, true);
            cpu.do_reset = cpu.power_on = 0;
            cyc_cpu_ram_read_policy = cursor ? operand_observer : NULL;
            cyc_mod_set_return_hook(cursor ? return_observer : NULL);
            unsigned spans = 0, cycles = 0;
            printf("case mapper=%u align=%u\n", mapper, align);
            if (core) {
                dmc_deadline_cases(reference);
                sprite_output_cases(reference);
                apu_five_step_cases(reference);
            }
            if (cursor && !reference) hw_native_begin();
            for (unsigned i = 1; i <= 50000; ++i) {
                if (cursor) {
                    cursor_stimulus(i);
                    if (i % 127 == 0) {
                        hw_native_end();
                        printf("%u %016llx %016llx %u%u%u\n", i,
                               (unsigned long long)cyc_hw_state_hash(),
                               (unsigned long long)cyc_mem_state_hash(),
                               cpu.do_irq, cpu.do_nmi, cpu.nmi_edge);
                        if (!reference) hw_native_begin();
                    }
                    continue;
                }
                /* Normal accesses exercise eligibility invalidation and edges.
                 * Then vary run length, including the last admissible cycle. */
                {
                    uint8_t before = hw.irq_line;
                    stimulus(i);
                    if (!before && hw.irq_line) ++board_irq_edges;
                }
                unsigned n = hw_native_interval_limit();
                if (n) {
#if NESRECOMP_PPU_FRAME
                    /* A native row has no fetch/shifter phase boundary. Its
                     * credit still stops before the next scanline. The exact
                     * hardware/PCM comparison below verifies IRQ/NMI events. */
                    check(n <= (340u - ppu.dot) / 3u, "bounded native row span");
#else
                    check(n <= (ppu.scanline < 240 ? 80u : 109u), "bounded native span");
#endif
                    uint8_t saved_tick = hw.tick;
                    hw.tick = 0;
                    check(!hw_native_interval_limit(), "partial cycle refusal");
                    hw.tick = saved_tick;
                    cyc_trace_enabled = true;
                    check(!hw_native_interval_limit(), "trace refusal");
                    cyc_trace_enabled = false;
                    uint8_t saved_nmi = cpu.nmi_input;
                    cpu.nmi_input = !ppu_nmi_output();
                    check(!hw_native_interval_limit(), "NMI refusal");
                    cpu.nmi_input = saved_nmi;
                    hw.irq_line = 1;
                    check(!hw_native_interval_limit(), "IRQ refusal");
                    hw.irq_line = 0;
                    hw_cart.mapper = 48;
                    check(!hw_native_interval_limit(), "unsupported IRQ board refusal");
                    hw_cart.mapper = (uint16_t)mapper;
                    if (mapper == 4) {
                        uint8_t saved_out = hw_cart.m.irq_out;
                        hw_cart.m.irq_out = 1;
                        check(!hw_native_interval_limit(), "unsampled mapper IRQ refusal");
                        hw_cart.m.irq_out = saved_out;
#if !NESRECOMP_PPU_FRAME
                        uint8_t saved_table = ppu.bg_table, saved_a12 = hw_cart.m.a12;
                        ppu.bg_table = 1; hw_cart.m.a12 = 0;
                        if (ppu.scanline < 240)
                            check(!hw_native_interval_limit(), "possible first A12 rise refusal");
                        ppu.bg_table = saved_table; hw_cart.m.a12 = saved_a12;
#endif
                    }
                    /* Extra blank lines are a PPU-bounded region, not a
                     * refusal: the limit is unchanged outside added lines. */
                    hw_extra_timing.extra_scanlines = 1;
                    check(hw_native_interval_limit() == n, "extra lines keep the interval");
                    hw_extra_timing.extra_scanlines = 0;
                    n = (i % n) + 1;
                    uint8_t line_before = hw.irq_line;
                    if (reference) {
                        for (unsigned j = 0; j < n; ++j) access_bus(0, 0, false);
                    } else {
                        hw.cpu_addr = 0; hw.cpu_reading = 1;
                        hw.data_driven = 1; hw.data_bus = hw.internal_bus = hw.ram[0];
                        hw_native_interval_run(n);
                    }
                    /* The board deadline held on the coupled clock too. */
                    check(hw.irq_line == line_before, "IRQ line constant across an admitted interval");
                    ++spans; cycles += n;
                }
                if (i % 127 == 0)
                    printf("%u %016llx %016llx\n", i,
                           (unsigned long long)cyc_hw_state_hash(),
                           (unsigned long long)cyc_mem_state_hash());
            }
            hw_native_end();
            if (cursor) {
                if (!reference) check(hw_native_interval_cycles > 100, "CPU cursor actually used");
                /* A snapshot may close an unfinished interval. Its derived
                 * credit must be rebuilt, and current-build replay must agree. */
                CycSnapshot *snapshot = cyc_snapshot_new();
                check(snapshot != NULL, "snapshot");
                cyc_snapshot_take(snapshot);
                if (!reference) hw_native_begin();
                for (unsigned j = 1; j <= 257; ++j) cursor_stimulus(j);
                hw_native_end();
                uint64_t after = cyc_hw_state_hash(), picture = cyc_mem_state_hash();
                cyc_snapshot_restore(snapshot);
                if (!reference) hw_native_begin();
                for (unsigned j = 1; j <= 257; ++j) cursor_stimulus(j);
                hw_native_end();
                check(after == cyc_hw_state_hash() && picture == cyc_mem_state_hash(), "cursor replay");
                cyc_snapshot_free(snapshot);
            } else {
                printf("coverage %u %u\n", spans, cycles);
                check(spans > 100, "native intervals actually selected");
            }
            int16_t pcm[8192];
            size_t count = cyc_audio_read(pcm, sizeof(pcm) / sizeof(pcm[0]));
            uint64_t hash = UINT64_C(1469598103934665603);
            for (size_t i = 0; i < count; ++i) {
                hash = (hash ^ (uint8_t)pcm[i]) * UINT64_C(1099511628211);
                hash = (hash ^ (uint8_t)((uint16_t)pcm[i] >> 8)) * UINT64_C(1099511628211);
            }
            printf("pcm %zu %016llx\n", count, (unsigned long long)hash);
            check(cyc_set_region(CYC_REGION_PAL), "set PAL");
            cyc_power_on((uint8_t)align);
            check(hw_pal(), "PAL active");
            check(!hw_native_interval_limit(), "PAL refusal");
        }
        /* Every CPU-clocked counter actually fired inside the comparison. */
        if (!cursor && board >= 7) {
            if (!board_irq_edges) fprintf(stderr, "mapper %u: no IRQ edge\n", mapper);
            check(board_irq_edges > 0, "board IRQ counter exercised");
        }
    }
    /* Boards that cannot state a deadline yet stay on the full clock. */
    check(cyc_set_region(CYC_REGION_NTSC), "region");
    cyc_power_on(0);
    static const unsigned declined[] = { 5, 20, 48, 64, 118, 119, 153, 158 };
    for (unsigned k = 0; k < sizeof(declined) / sizeof(declined[0]); ++k) {
        uint16_t saved = hw_cart.mapper;
        hw_cart.mapper = (uint16_t)declined[k];
        check(hw_cart_native_decline() != NULL, "declined board names a reason");
        check(!hw_native_interval_limit(), "declined board refusal");
        hw_cart.mapper = saved;
    }
    return 0;
}
