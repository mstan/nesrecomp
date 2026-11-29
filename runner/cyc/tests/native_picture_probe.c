/* The native picture service against the reference dot machine.
 *
 * Built twice (CMakeLists.txt: cyc_native_picture_candidate with the native
 * service, cyc_native_picture_reference with the LLE dot machine) and run with
 * the same stimulus; tools/cyc/test_native_picture.py requires identical
 * output. What is printed is only what a program or the host can observe:
 * the CPU cycle at which an NMI edge is latched, the instruction boundary at
 * which the scheduler sees the frame end, $2002 values, the picture and the
 * memory hash. No internal state of either implementation is compared.
 *
 * Every register access is shaped like a 6502 absolute-mode instruction
 * (opcode and two operand reads, then the access; the bus holds the operand's
 * high byte before it), so only bus sequences a program can produce are
 * compared.
 *
 * Covered: NTSC (four CPU/PPU alignments) and PAL; 0, 1 and 128 extra
 * scanlines; rendering on and off (and so the odd-frame skipped dot); a
 * JMP-self loop that takes native intervals the way the native wait does,
 * and single-cycle stepping; NMI enabled through $2000 inside VBlank; $2002
 * reads on every cycle around the flag edge; $2000 writes whose two-tick
 * nametable window meets the dot-257 horizontal copy; sprite DMA lengths
 * after frames with added lines (the APU's get/put phase across their pause).
 */
#include "hw_internal.h"
#include "hw.h"
#include "cpu6502.h"
#include "cyc_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool ok, const char *what)
{
    if (!ok) { fprintf(stderr, "FAIL: %s\n", what); exit(1); }
}

static void access_bus(uint16_t addr, uint8_t value, bool write)
{
    hw_cycle_start(addr, write ? HW_WRITE : HW_READ);
    if (write) hw_write(addr, value); else (void)hw_read(addr);
    hw_cycle_finish(false);
}

static unsigned frames_seen;

/* What a CPU sees at an instruction boundary: a latched NMI edge (cleared
 * here: nothing takes the interrupt) and the scheduler's frame end. */
static void observe(const char *tag)
{
    if (cpu.nmi_edge) {
        printf("%s nmi %llu\n", tag, (unsigned long long)hw.cycles);
        cpu.nmi_edge = 0;
    }
    if (hw_frame_done) {
        printf("%s frame %llu\n", tag, (unsigned long long)hw.cycles);
        hw_frame_done = false;
        ++frames_seen;
    }
}

/* Opcode and operand fetches of an absolute-mode instruction at $8000. */
static void operand(uint16_t addr)
{
    access_bus(0x8000, 0, false);
    access_bus(0x8001, 0, false);
    access_bus(0x8002, 0, false);
    hw.data_bus = hw.internal_bus = (uint8_t)(addr >> 8);
}
static void sta(const char *tag, uint16_t addr, uint8_t value)
{
    operand(addr);
    access_bus(addr, value, true);
    observe(tag);
}
static uint8_t lda(const char *tag, uint16_t addr)
{
    operand(addr);
    hw_cycle_start(addr, HW_READ);
    uint8_t value = hw_read(addr);
    hw_cycle_finish(false);
    observe(tag);
    return value;
}
/* A one-cycle instruction's worth of time (as NOP's second cycle). */
static void tick(const char *tag)
{
    access_bus(0x8003, 0, false);
    observe(tag);
}

static void dma_phase(const char *tag);

/* The JMP-self loop as cpu_native_wait_jump runs it: whole iterations as one
 * native interval while the devices allow, single iterations otherwise. */
static void jmp_loop(const char *tag, unsigned frames, bool intervals)
{
    unsigned until = frames_seen + frames, guard = 0, seen = frames_seen;
    while (frames_seen < until) {
        observe(tag);
        check(++guard < 4000000, "loop reaches its frames");
        if (frames_seen != seen) {
            seen = frames_seen;
            dma_phase(tag);
            continue;
        }
        unsigned n = intervals ? hw_native_interval_limit() : 0;
        n -= n % 3;
        if (!n) {
            access_bus(0x8000, 0, false);
            access_bus(0x8001, 0, false);
            access_bus(0x8002, 0, false);
            continue;
        }
        hw.cpu_addr = 0x8002; hw.cpu_reading = 1;
        hw.data_driven = 1; hw.data_bus = hw.internal_bus = 0x80;
        hw_native_interval_run(n);
    }
}

/* The APU's get/put phase: the length of a sprite DMA (513 or 514 cycles). */
static void dma_phase(const char *tag)
{
    sta(tag, 0x4014, 0x02);
    uint64_t before = hw.cycles;
    access_bus(0x8000, 0, false);
    printf("%s dma %llu", tag, (unsigned long long)(hw.cycles - before));
    putchar(10);
    observe(tag);
}

/* Single cycles until the scheduler sees the frame end, then the APU phase
 * (which frames with added lines hold still for part of the frame). */
static uint64_t to_frame_end(const char *tag)
{
    unsigned until = frames_seen + 1, guard = 0;
    while (frames_seen < until) { tick(tag); check(++guard < 200000, "frame end reached"); }
    uint64_t end = hw.cycles;
    dma_phase(tag);
    return end;
}

/* A sprite DMA at the start of each VBlank for a few frames: its length (513
 * or 514 cycles) follows the APU's get/put phase, which the added lines'
 * pause (hw_extra_timing.active) holds still for a whole number of CPU
 * cycles that depends on where the pause edges fall. */
static void dma_parity_cases(void)
{
    for (unsigned f = 0; f < 6; ++f) {
        to_frame_end("dm");
        for (unsigned i = 0; i < f; ++i) tick("dm");
        sta("dm", 0x4014, 0x02);
        uint64_t before = hw.cycles;
        tick("dm");
        printf("dm %u took %llu at %llu\n", f, (unsigned long long)(hw.cycles - before),
               (unsigned long long)hw.cycles);
    }
}

/* NMI enabled through $2000 at each of the first cycles of VBlank. */
static void nmi_enable_cases(void)
{
    for (unsigned k = 0; k < 40; ++k) {
        sta("en", 0x2000, 0x00);
        to_frame_end("en");
        for (unsigned i = 0; i < k; ++i) tick("en");
        sta("en", 0x2000, 0x80);
        for (unsigned i = 0; i < 8; ++i) tick("en");
    }
    sta("en", 0x2000, 0x00);
}

/* $2002 read (the access cycle) on each cycle from a little before to a
 * little after the next VBlank flag edge: the value, suppression, and the
 * NMI that follows or not. The period estimate only places the sweep. */
static void status_edge_cases(void)
{
    sta("st", 0x2000, 0x80);
    uint64_t last = to_frame_end("st");
    uint64_t period = to_frame_end("st") - last;
    for (unsigned k = 0; k < 24; ++k) {
        uint64_t target = to_frame_end("st") + period - 16 + k;
        while (hw.cycles < target) tick("st");
        uint8_t value = lda("st", 0x2002);
        printf("st %u read %02x at %llu\n", k, value, (unsigned long long)hw.cycles);
        for (unsigned i = 0; i < 12; ++i) tick("st");
    }
    sta("st", 0x2000, 0x00);
}

/* The picture of the last frame alone. */
static uint64_t picture_hash(void)
{
    const uint16_t *index = cyc_frame_index();
    uint64_t h = 1469598103934665603ull;
    for (unsigned i = 0; i < 256 * 240; ++i) h = (h ^ index[i]) * 1099511628211ull;
    return h;
}

/* Distinct nametables, then STA $2000 of $81 (nametable 1; the bus held $20,
 * nametable 0) swept a cycle at a time across dot 257 of a visible line, with
 * $80 written back a few lines later. The next frame's picture shows which
 * nametable each following line came from. */
static void ctrl_window_cases(void)
{
    sta("ct", 0x2001, 0x00);
    to_frame_end("ct");
    for (unsigned table = 0; table < 2; ++table) {
        sta("ct", 0x2006, (uint8_t)(0x20 + table * 4));
        sta("ct", 0x2006, 0x00);
        for (unsigned i = 0; i < 960; ++i) sta("ct", 0x2007, (uint8_t)(table ? i * 7u + 3 : i));
    }
    sta("ct", 0x2000, 0x80);
    sta("ct", 0x2005, 0);
    sta("ct", 0x2005, 0);
    to_frame_end("ct");
    sta("ct", 0x2001, 0x1e);
    uint64_t last = to_frame_end("ct");
    uint64_t period = to_frame_end("ct") - last;
    for (unsigned k = 0; k < 16; ++k) {
        /* about line 100, dot 250 of the frame after this VBlank */
        uint64_t target = to_frame_end("ct") + (period * (21u + 100u)) / (262u + hw_extra_timing.extra_scanlines) + (250u / 3u) - 12u + k;
        while (hw.cycles < target) tick("ct");
        sta("ct", 0x2000, 0x81);
        for (unsigned i = 0; i < 400; ++i) tick("ct");
        sta("ct", 0x2000, 0x80);
        to_frame_end("ct");
        printf("ct %u picture %016llx at %llu\n", k, (unsigned long long)picture_hash(),
               (unsigned long long)hw.cycles);
    }
    /* A mid-line $2006 pair (as a raster split does: high byte, then low
     * byte 17 cycles later, then $2005 to finish the scroll), swept a cycle
     * at a time over two tile periods, so the copy to v lands on every
     * phase of the background fetch and its coarse-X increments. */
    for (unsigned k = 0; k < 24; ++k) {
        uint64_t target = to_frame_end("sp") + (period * (21u + 100u)) / (262u + hw_extra_timing.extra_scanlines) + (80u / 3u) + k;
        while (hw.cycles < target) tick("sp");
        sta("sp", 0x2006, 0x26);
        for (unsigned i = 0; i < 13; ++i) tick("sp");
        sta("sp", 0x2006, 0x60);
        for (unsigned i = 0; i < 8; ++i) tick("sp");
        sta("sp", 0x2005, 0x00);
        sta("sp", 0x2005, 0x00);
        to_frame_end("sp");
        printf("sp %u picture %016llx at %llu\n", k, (unsigned long long)picture_hash(),
               (unsigned long long)hw.cycles);
        const char *dump = getenv("NATIVE_PICTURE_PROBE_DUMP");   /* a directory: raw frame index per sweep */
        if (dump && *dump) {
            char path[1024];
            snprintf(path, sizeof path, "%s/sp_a%u_e%u_k%u.bin", dump, (unsigned)hw.align,
                     (unsigned)hw_extra_timing.extra_scanlines, k);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(cyc_frame_index(), 2, 256 * 240, f); fclose(f); }
        }
    }
    sta("ct", 0x2000, 0x00);
}

int main(void)
{
    static uint8_t image[16 + 65536 + 16384];
    memcpy(image, "NES\032", 4);
    for (size_t i = 16; i < sizeof(image); ++i) image[i] = (uint8_t)(i * 37u + (i >> 3));
    image[4] = 4; image[5] = 2; image[6] = 0x40; image[7] = 0x00;   /* MMC3: extra scanlines allowed */
    static const unsigned extras[] = { 0, 1, 128 };
    for (unsigned region = 0; region < 2; ++region)
        for (unsigned align = 0; align < 4; ++align) {
            if (region && align) continue;   /* PAL: one alignment */
            for (unsigned e = 0; e < 3; ++e)
                for (unsigned render = 0; render < 2; ++render) {
                    check(cyc_load_ines(image, sizeof(image)), "load fixture");
                    check(cyc_set_region(region ? CYC_REGION_PAL : CYC_REGION_NTSC), "region");
                    cyc_power_on((uint8_t)align);
                    check(cyc_set_extra_scanlines(extras[e]), "extra scanlines");
                    printf("case region=%u align=%u extra=%u render=%u\n", region, align, extras[e], render);
                    frames_seen = 0;
                    hw_frame_done = false;
                    sta("go", 0x4017, 0x40);   /* no APU frame IRQ: it would refuse every interval */
                    sta("go", 0x2000, 0x80);
                    sta("go", 0x2001, render ? 0x1e : 0x00);
                    jmp_loop("jl", 6, true);
                    jmp_loop("js", 3, false);
                    jmp_loop("jl", 3, true);
                    dma_parity_cases();
                    nmi_enable_cases();
                    status_edge_cases();
                    if (render && !region) ctrl_window_cases();
                    printf("end picture %016llx at %llu\n", (unsigned long long)picture_hash(),
                           (unsigned long long)hw.cycles);
                }
        }
    return 0;
}
