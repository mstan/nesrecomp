/* hw_ppu_native.inc - the native picture service (NESRECOMP_PPU_IMPL=NATIVE).
 *
 * A host-native replacement of the 2C02's guest-visible operation, not a
 * cheaper dot machine. Nothing here is clocked per dot or per CPU cycle:
 *
 *  - Time. The PPU position is a function of the master clock. PPU clock i
 *    (1-based since power-on) starts at master tick 4i - align (NTSC), so
 *    the clocks a CPU access at master tick A can see are those with an index
 *    below pn_target(A). ppu.nat.synced is the next clock whose effects are
 *    not applied yet; frame_base locates the frame's (0, 0), moved one clock
 *    on odd frames that skip it.
 *  - CPU-visible behavior is resolved lazily. A register access first brings
 *    the PPU to its own timestamp (pn_sync) and then applies its effect.
 *    VBlank/NMI, the pre-render clear, the extra-line APU pause, observation
 *    lines and the next MMC3 IRQ edge are deadlines: the machine services the
 *    PPU only when one of its sample ticks reaches ppu_native_deadline, and
 *    native intervals and waits run straight up to it.
 *  - The picture is produced at those same catch-up points: every span
 *    between two state changes is processed in one step with constant state.
 *    Background tiles are read from nametable + pattern data through the
 *    mapper's current mapping at their fetch times, objects are selected
 *    from OAM per line and their rows fetched at their own fetch times, and
 *    whole pixel runs are composed from those. No shifters, fetch lanes,
 *    latch chains or per-dot loop remain.
 *  - Mappers that watch PPU A12 (MMC3's scanline counter) get the A12
 *    transitions of each line from a template derived from the rendering
 *    state, delivered with their timestamps; the transition that will assert
 *    an IRQ is predicted and becomes a deadline. CHR/mirroring writes catch
 *    the picture up first.
 *
 * Sprite-0 hit and overflow come from the same span processing (overflow
 * with the hardware's diagonal OAM scan); their $2002 visibility follows the
 * reference latch timing. Fine timing that no game-visible output depends on
 * (palette/OAM corruption on mid-frame rendering toggles, $2004 reads during
 * rendering, $2007 bus phases) is not modeled; see docs/NES_ENGINE_HLE.md.
 */

bool        ppu_native_on;
uint64_t    ppu_native_deadline = UINT64_MAX;
HwPpuRaster hw_ppu_raster;

#define PN_NEVER UINT64_MAX
#define PN_LINE  341u
enum { PN_LAND_MASK, PN_LAND_EMPH, PN_LAND_SCROLL, PN_LAND_ADDR, PN_LAND_FETCH, PN_LANDS };
_Static_assert(sizeof(((HwPpu *)0)->nat.land_at) / sizeof(uint64_t) == PN_LANDS, "one land slot per delayed effect");

/* Derived, never saved: rebuilt from saved state whenever invalid. */
static struct {
    uint8_t  n[240], idx[240][8];   /* objects in range of each line's evaluation */
    uint8_t  table_valid, height;
    uint8_t  row[256];              /* composed object row of the displayed line */
    uint8_t  row_valid;
    uint8_t  plain_nt, plain_chr;   /* no cartridge nametables / read side effects */
    uint8_t  fetch_always;          /* background fetches change mapper state */
    uint8_t  irq_valid;
    uint64_t irq_at, irq_horizon;   /* predicted IRQ edge (clock index) */
    uint64_t zbase;                 /* Zapper dot count minus clock index */
    const char *fallback;           /* why this power-on uses the reference */
} pn;

static uint64_t pn_hr_syncs, pn_hr_spans, pn_hr_services, pn_hr_lines_drawn, pn_hr_frames_drawn,
    pn_hr_frames_undrawn, pn_hr_a12_offers, pn_hr_predictions, pn_hr_lands, pn_hr_oam_read_approx,
    pn_hr_fallback_powerons, pn_hr_hdpack_frames, pn_hr_interval_cycles, pn_hr_reads, pn_hr_writes,
    pn_hr_cart_syncs, pn_hr_pipe_approx, pn_hr_a12_prg_edges, pn_hr_switches;

/* An HD pack records per-fetch tile data, which only the dot machine
 * produces: while one records, the reference serves the picture, switched
 * at VBlank and counted. */
static inline bool pn_hdpack_wanted(void)
{
#ifdef NESRECOMP_CYCLE_HDPACK
    return hdpack_recording() != 0;
#else
    return false;
#endif
}

/* ---- time ---- */

/* NTSC: 12 master ticks per CPU cycle, a PPU clock every 4, the first on
 * tick 4 - align. PAL: 16 per CPU cycle, a clock every 5 on the ticks where
 * (tick + power-on divider phase) is a multiple of 5 (hw_machine.c
 * run_pal_tick_at: the phase advances once per CPU cycle and 16 = 1 mod 5). */
static inline unsigned pn_tpc(void) { return hw_pal() ? 16u : 12u; }
static inline unsigned pn_step(void) { return hw_pal() ? 5u : 4u; }
static inline unsigned pn_m0(void) { return hw_pal() ? 5u - ppu.nat.phase0 : 4u - hw.align; }
static inline uint64_t pn_target(uint64_t master)
{
    unsigned m0 = pn_m0();
    return master > m0 ? (master - m0 - 1) / pn_step() + 2 : 1;
}
static inline uint64_t pn_clock_tick(uint64_t clock) { return pn_m0() + pn_step() * (clock - 1); }
static inline uint64_t pn_clock_cycle(uint64_t clock) { return pn_clock_tick(clock) / pn_tpc(); }
/* Master tick of a CPU access: run inside hw_cycle_start/finish, where the
 * cycle counter still holds the previous cycle (see hw_machine.c). */
static inline uint64_t pn_access_master(void) { return (hw.cycles + 1) * pn_tpc() + hw.tick; }
static inline uint64_t pn_now_master(void) { return hw.cycles * pn_tpc() + hw.tick; }

static inline unsigned pn_extra(void) { return ppu.nat.extra; }
static inline unsigned pn_lines(void) { return (unsigned)hw_prerender_line() + 1u; }
static inline uint64_t pn_frame_len(unsigned extra) { return (uint64_t)(pn_lines() + extra) * PN_LINE; }
/* Logical line r of a frame -> the scanline the 2C02 is on. Extra lines
 * repeat scanline 240 before VBlank (hw_internal.h, HwExtraTiming). */
static inline unsigned pn_phys(unsigned r, unsigned extra)
{
    return r <= 240 ? r : r < 241u + extra ? 240u : r - extra;
}
static inline bool pn_rendering(void) { return ppu.show_bg || ppu.show_spr; }
/* Fetches, scroll updates and the bus see $2001 one dot after the pixels do
 * (hw_ppu.c: eval_bg/eval_spr and the scroll copies use the previous dot's
 * mask). */
static inline bool pn_fetching(void) { return ppu.eval_bg || ppu.eval_spr; }

/* ---- reads through the cartridge ---- */

static uint8_t pn_chr_slow(uint16_t a)
{
    if (hw_cart.chr_ciram >> (a >> 10) & 1) return ppu.ciram[hw_cart.chr_off[a >> 10] | (a & 0x3ff)];
    uint8_t value = hw_cart_chr_read(a);
    /* MMC2/MMC4 latch on the fetched address once /RD rises again. */
    if (hw_cart.m.pattern_pending) hw_cart_ppu_rd(false);
    return value;
}
static inline uint8_t pn_chr(uint16_t a)
{
    if (pn.plain_chr && !hw_cart.chr_ciram) return hw_cart.chr[hw_cart_chr_index(a)];
    return pn_chr_slow(a);
}
static inline uint8_t pn_nt(uint16_t addr)
{
    uint8_t value;
    if (!pn.plain_nt && hw_cart_nt_read(addr, true, &value)) return value;
    return ppu.ciram[(addr & 0x3ff) | hw_cart_ciram_a10(addr)];
}
static uint8_t pn_vram_read(uint16_t a)
{
    a &= 0x3fff;
    if (a >= 0x2000) return pn_nt(a);
    return pn_chr_slow(a);
}
static void pn_vram_write(uint16_t a, uint8_t value)
{
    a &= 0x3fff;
    if (a >= 0x3f00) {
        ppu.palette[a & ((a & 3) ? 0x1f : 0x0f)] = value & 0x3f;
    } else if (a >= 0x2000) {
        if (!hw_cart_nt_write(a, value)) ppu.ciram[(a & 0x3ff) | hw_cart_ciram_a10(a)] = value;
    } else if (hw_cart.chr_ciram >> (a >> 10) & 1) {
        ppu.ciram[hw_cart.chr_off[a >> 10] | (a & 0x3ff)] = value;
    } else if (hw_cart.chr_write[(a >> 10) & 7]) {
        hw_cart.chr[hw_cart_chr_index(a)] = value;
    }
}

/* ---- scroll ---- */

static inline void pn_incx(void)
{
    if ((ppu.v & 0x1f) == 31) ppu.v = (uint16_t)((ppu.v & 0xffe0) ^ 0x0400);
    else ppu.v++;
    ppu.v &= 0x7fff;
}
static inline void pn_incy(void)
{
    if ((ppu.v & 0x7000) != 0x7000) { ppu.v += 0x1000; return; }
    ppu.v &= 0x0fff;
    unsigned y = (ppu.v & 0x03e0) >> 5;
    if (y == 29) { y = 0; ppu.v ^= 0x0800; }
    else if (y == 31) y = 0;
    else ++y;
    ppu.v = (uint16_t)((ppu.v & 0xfc1f) | (y << 5));
}

/* ---- the open bus of the PPU registers (absolute-clock hold deadlines) ---- */

static void pn_io_decay(void)
{
    if (!ppu.io_bus) return;
    for (unsigned i = 0; i < 8; ++i)
        if ((ppu.io_bus >> i & 1) && ppu.io_decay_deadline[i] <= ppu.nat.synced)
            ppu.io_bus &= (uint8_t)~(1u << i);
}
static void pn_io_refresh(uint8_t bits)
{
    for (unsigned i = 0; i < 8; ++i)
        if (bits >> i & 1) ppu.io_decay_deadline[i] = ppu.nat.synced + IO_DECAY_DOTS;
}

/* ---- objects ---- */

static void pn_object_table(void)
{
    unsigned h = ppu.sprite16 ? 16 : 8;
    memset(pn.n, 0, sizeof(pn.n));
    for (unsigned i = 0; i < 64; ++i) {
        unsigned y = ppu.oam[i * 4];
        for (unsigned r = 0; r < h && y + r < 240; ++r) {
            unsigned line = y + r, c = pn.n[line];
            if (c < 8) pn.idx[line][c] = (uint8_t)i;
            pn.n[line] = (uint8_t)(c + 1);
        }
    }
    pn.table_valid = 1;
    pn.height = (uint8_t)h;
}
static inline void pn_objects_ready(void)
{
    if (!pn.table_valid || pn.height != (ppu.sprite16 ? 16 : 8)) pn_object_table();
}

/* The dot evaluation sets the overflow flag on, or 0: after eight objects,
 * the scan steps the byte index along with the object index (nesdev wiki,
 * PPU sprite evaluation, the sprite overflow bug). An object check takes two
 * dots and a copy eight, from dot 65. */
static unsigned pn_overflow_dot(unsigned line)
{
    unsigned h = pn.height, t = 65, found = 0, n = 0;
    for (; n < 64 && found < 8; ++n) {
        if (line - ppu.oam[n * 4] < h) { ++found; t += 8; }
        else t += 2;
    }
    if (found < 8) return 0;
    for (unsigned m = 0; n < 64 && t <= 255; t += 2) {
        if (line - ppu.oam[n * 4 + m] < h) return t + 1;
        ++n;
        m = (m + 1) & 3;
    }
    return 0;
}

/* Dots 65-256 of a visible line: the objects for the next line. */
static void pn_evaluate(unsigned line, uint64_t ls)
{
    pn_objects_ready();
    unsigned n = pn.n[line];
    ppu.nat.next_n = (uint8_t)(n > 8 ? 8 : n);
    ppu.nat.next_s0 = n && pn.idx[line][0] == 0;
    ppu.nat.next_s0k = (uint8_t)(ppu.oam[3] >> 3);
    memset(ppu.oam2, 0xff, sizeof(ppu.oam2));
    for (unsigned s = 0; s < ppu.nat.next_n; ++s) memcpy(ppu.oam2 + s * 4, ppu.oam + pn.idx[line][s] * 4, 4);
    if (n >= 8 && ppu.nat.ovf_at == PN_NEVER) {
        unsigned o = pn_overflow_dot(line);
        if (o) ppu.nat.ovf_at = ls + o + 1;
    }
}

static inline uint8_t pn_flip(uint8_t b)
{
    b = (uint8_t)(((b & 0xf0) >> 4) | ((b & 0x0f) << 4));
    b = (uint8_t)(((b & 0xcc) >> 2) | ((b & 0x33) << 2));
    return (uint8_t)(((b & 0xaa) >> 1) | ((b & 0x55) << 1));
}

/* Dots 257-320: slot s's pattern row for the next line. An empty slot
 * fetches tile $FF, which no supported mapper reacts to. */
static void pn_fetch_object(unsigned line, unsigned s)
{
    if (s >= ppu.nat.next_n) return;
    pn_objects_ready();
    const uint8_t *o = ppu.oam + pn.idx[line][s] * 4;
    unsigned h = pn.height, row = (line - o[0]) & 15, tile = o[1], attr = o[2];
    if (attr & 0x80) row = h - 1 - row;
    uint16_t a = h == 16 ? (uint16_t)(((tile & 1) << 12) | ((tile & 0xfe) << 4) | ((row & 8) << 1) | (row & 7))
                         : (uint16_t)((ppu.sprite_table << 12) | (tile << 4) | row);
    uint8_t lo = pn_chr(a), hi = pn_chr((uint16_t)(a | 8));
    if (attr & 0x40) { lo = pn_flip(lo); hi = pn_flip(hi); }
    ppu.nat.next_lo[s] = lo;
    ppu.nat.next_hi[s] = hi;
    ppu.nat.next_attr[s] = (uint8_t)attr;
    ppu.nat.next_x[s] = o[3];
}

/* The A12 levels slot s drives at dots 261-264+8s: its pattern table. */
static unsigned pn_object_tables(unsigned line)
{
    if (!ppu.sprite16) return ppu.sprite_table ? 0xffu : 0u;
    pn_objects_ready();
    unsigned n = pn.n[line], mask = 0xff;
    if (n > 8) n = 8;
    for (unsigned s = 0; s < n; ++s)
        if (!(ppu.oam[pn.idx[line][s] * 4 + 1] & 1)) mask &= ~(1u << s);
    return mask;
}

/* ---- A12 ---- */

typedef struct { uint16_t dot; uint8_t level; } PnEdge;
typedef struct { uint8_t n, ok; PnEdge e[46]; } PnEdges;
static PnEdges pn_edges_cache[1024];

/* The A12 level on every dot of a rendering line (hw_ppu.c bg_fetch,
 * eval_load), as its transitions. kind 1 = the pre-render line, and line 0
 * of a frame that skipped dot 0: no address change on dot 0. A low pulse of
 * six dots or fewer (two CPU cycles) cannot pass the A12 filter of the
 * watching boards (MMC3: three CPU cycles), so it is dropped together with
 * the rise that ends it; edges bordering an unknown level are kept. */
static const PnEdges *pn_line_edges(unsigned kind, unsigned b, unsigned tables)
{
    unsigned key = kind << 9 | b << 8 | tables;
    PnEdges *t = &pn_edges_cache[key];
    if (t->ok) return t;
    uint8_t lv[PN_LINE];
    for (unsigned d = 1; d < PN_LINE; ++d) {
        if (d <= 256 || (d >= 321 && d <= 336)) lv[d] = ((d - 1) & 7) < 4 ? 0 : (uint8_t)b;
        else if (d <= 320) lv[d] = ((d - 257) & 7) < 4 ? 0 : (uint8_t)(tables >> ((d - 257) >> 3) & 1);
        else lv[d] = 0;
    }
    PnEdge raw[PN_LINE];
    unsigned n = 0, d = 1, prev;
    if (!kind) { raw[n++] = (PnEdge){ 0, (uint8_t)b }; prev = b; }
    else { raw[n++] = (PnEdge){ 1, lv[1] }; prev = lv[1]; d = 2; }
    for (; d < PN_LINE; ++d)
        if (lv[d] != prev) { raw[n++] = (PnEdge){ (uint16_t)d, lv[d] }; prev = lv[d]; }
    t->n = 0;
    for (unsigned k = 0; k < n; ++k) {
        if (k && !raw[k].level && k + 1 < n && raw[k + 1].dot - raw[k].dot <= 6) { ++k; continue; }
        t->e[t->n++] = raw[k];
    }
    t->ok = 1;
    return t;
}

static inline void pn_a12_offer(unsigned level, uint64_t clock)
{
    if (level == ppu.nat.a12) return;
    ppu.nat.a12 = (uint8_t)level;
    HR_COUNT(++pn_hr_a12_offers);
    /* SxROM boards whose PRG/RAM lines follow A12 see it per fetch on the
     * reference; here only at these edges (counted). */
    HR_COUNT(if ((hw_cart.mapper == 1 || hw_cart.mapper == 155) && (hw_cart.m.ctrl & 0x10) &&
                 ((hw_cart.m.chr0 ^ hw_cart.m.chr1) & 0x1c)) ++pn_hr_a12_prg_edges);
    hw_cart_picture_addr(level ? 0x1000 : 0, pn_clock_cycle(clock));
}

static inline bool pn_mmc3_family(void)
{
    return hw_cart.mapper == 4 || hw_cart.mapper == 118 || hw_cart.mapper == 119 || hw_cart.mapper == 48;
}
/* RAMBO-1 in A12 mode: every filtered rise is a deadline (its counter and
 * CPU-cycle IRQ delay run in the mapper). */
static inline bool pn_rise_deadlines(void)
{
    return (hw_cart.mapper == 64 || hw_cart.mapper == 158) && !hw_cart.m.rambo.cycle_mode;
}

/* ---- presentation ---- */

/* A frame is drawn unless the host said nobody will see it; the Zapper's
 * light sensor reads pixels, so with one attached every frame is drawn. */
static bool pn_draw_wanted(void)
{
    return !picture_unobserved || hw_zapper.port;
}

static void pn_object_row(void)
{
    memset(pn.row, 0, sizeof(pn.row));
    for (int s = (int)ppu.nat.cur_n - 1; s >= 0; --s) {
        unsigned lo = ppu.nat.cur_lo[s], hi = ppu.nat.cur_hi[s], attr = ppu.nat.cur_attr[s], x = ppu.nat.cur_x[s];
        if (!(lo | hi)) continue;
        uint8_t base = (uint8_t)(((attr & 3) << 2) | ((attr & 0x20) ? 0x10 : 0) | (!s && ppu.nat.cur_s0 ? 0x20 : 0));
        for (unsigned j = 0; j < 8 && x + j < 256; ++j) {
            unsigned c = ((lo >> (7 - j)) & 1) | (((hi >> (7 - j)) & 1) << 1);
            if (c) pn.row[x + j] = (uint8_t)(base | c);
        }
    }
    pn.row_valid = 1;
}

/* Pixels [xa, xb) of visible line `line`, each computed on dot x + 1 with
 * the state of this span. */
static void pn_draw(unsigned line, unsigned xa, unsigned xb, uint64_t ls)
{
    unsigned off = line * 256u;
    unsigned emphasis = ppu.emphasis;
    if (hw_pal()) emphasis = (emphasis & 4) | ((emphasis & 1) << 1) | ((emphasis & 2) >> 1);
    uint16_t high = (uint16_t)(emphasis << 6);
    uint8_t mask = ppu.greyscale ? 0x30 : 0x3f;
    bool grey = ppu.greyscale != 0;
    HR_COUNT(if (!xa) ++pn_hr_lines_drawn);
    if (!pn_rendering()) {
        uint8_t addr = 0;
        if ((ppu.v & 0x3f00) == 0x3f00) { addr = (uint8_t)(ppu.v & 0x1f); if (!(addr & 3)) addr &= 0x0f; }
        uint8_t c = ppu.palette[addr] & 0x3f;
        for (unsigned x = xa; x < xb; ++x) {
            hw_frame_index[off + x] = (uint16_t)((c & mask) | high);
            hw_frame_bg[off + x] = 0;
            if (cyc_background_enabled) { cyc_background_pipe[3] = c; cyc_render_background_output(off + x, emphasis, grey); }
            if (hw_zapper.port) { hw_zapper.dots = pn.zbase + ls + x + 4; hw_zapper_pixel((int)x, (int)line, hw_frame_index[off + x]); }
        }
        return;
    }
    if (!pn.row_valid) pn_object_row();
    const uint8_t (*t)[4] = hw_ppu_raster.tile[hw_ppu_raster.cur];
    unsigned fx = ppu.fine_x;
    bool bg = ppu.show_bg, spr = ppu.show_spr;
    for (unsigned x = xa; x < xb; ++x) {
        unsigned p = x + fx, sh = 7 - (p & 7);
        const uint8_t *tile = t[p >> 3];
        unsigned c = ((tile[0] >> sh) & 1) | (((tile[1] >> sh) & 1) << 1);
        unsigned bgi = c ? (unsigned)(tile[2] << 2) | c : 0;
        if (p < 16 && hw_ppu_raster.head_valid && !(hw_ppu_raster.loaded[hw_ppu_raster.cur] >> (p >> 3) & 1)) {
            bgi = hw_ppu_raster.head[p];
            c = bgi & 3;
            if (!c) bgi = 0;
        }
        if (!bg || (x < 8 && !ppu.show_bg8)) c = bgi = 0;
        unsigned s = spr && (x >= 8 || ppu.show_spr8) ? pn.row[x] : 0;
        unsigned idx = (s & 3) && (!c || !(s & 0x10)) ? 0x10u | (s & 0x0f) : bgi;
        uint16_t out = (uint16_t)((ppu.palette[idx] & mask) | high);
        hw_frame_index[off + x] = out;
        hw_frame_bg[off + x] = c != 0;
        if (cyc_background_enabled) {
            cyc_background_pipe[3] = ppu.palette[bgi] & 0x3f;
            cyc_render_background_output(off + x, emphasis, grey);
        }
        if (hw_zapper.port) { hw_zapper.dots = pn.zbase + ls + x + 4; hw_zapper_pixel((int)x, (int)line, out); }
    }
}

/* ---- spans ---- */

static inline void pn_store_tile(unsigned row, unsigned k, uint8_t lo, uint8_t hi, uint8_t pal)
{
    uint8_t *e = hw_ppu_raster.tile[row][k];
    e[0] = lo; e[1] = hi; e[2] = pal;
    hw_ppu_raster.loaded[row] |= UINT64_C(1) << k;
    hw_ppu_raster.fill = pal;
}

/* The background shifter only matters where the tile model cannot say what
 * is on screen: after rendering stops mid-line and restarts late, the 2C02
 * shows its frozen 16-pixel window (and the color-2 fill shifted in behind
 * the last reload) in the next line's slots that were not reloaded. This
 * runs on mask toggles only (pn_land), never per dot. */
static uint8_t pn_pipe_pixel(unsigned row, unsigned pos)
{
    const HwPpuRaster *R = &hw_ppu_raster;
    unsigned k = pos >> 3;
    if (k >= 34 || !(R->loaded[row] >> k & 1)) return (uint8_t)(2 | R->fill << 2);
    const uint8_t *t = R->tile[row][k];
    unsigned sh = 7 - (pos & 7), c = ((t[0] >> sh) & 1) | (((t[1] >> sh) & 1) << 1);
    return (uint8_t)(c ? (t[2] << 2) | c : 0);
}

static void pn_pipe_toggle(bool on)
{
    HwPpuRaster *R = &hw_ppu_raster;
    if (!R->on) return;
    uint64_t rel = ppu.nat.synced - ppu.nat.frame_base;
    unsigned r = (unsigned)(rel / PN_LINE), d = (unsigned)(rel % PN_LINE);
    unsigned phys = pn_phys(r, pn_extra()), pre = (unsigned)hw_prerender_line();
    if (phys >= 240 && phys != pre) return;
    if (!on) {
        /* Shifts ran on halves 1..d-1 (to 256 at most); past 336 the window
         * is the next line's first two tiles. */
        unsigned row = R->cur, s = d == 0 ? 0 : d <= 257 ? d - 1 : 256;
        if (d >= 337) { row ^= 1; s = 0; }
        else if (d >= 321) HR_COUNT(++pn_hr_pipe_approx);
        for (unsigned i = 0; i < 16; ++i) R->pipe[i] = pn_pipe_pixel(row, s + i);
        R->pipe_pending = 0;
    } else {
        /* Shifting resumes; the window has moved on by the shifts left before
         * the next line (halves d..336). */
        if (d >= 1 && d <= 256 && phys != pre) HR_COUNT(++pn_hr_pipe_approx);
        R->pipe_shift = (uint8_t)(d >= 337 || d == 0 ? 0 : d >= 321 ? 337 - d : 16);
        R->pipe_pending = 1;
    }
}


/* Background slot k of the displayed line (next = 0) or the next line,
 * fetched over dots b+1..b+8: nametable byte on b+2, attribute b+4, pattern
 * low b+6, high b+8, where the slot is reloaded into the picture. Each read's
 * address is put out in two halves as on the reference (hw_ppu.c bg_fetch):
 * the low byte on the dot before (latched), the rest on the read dot; the
 * pattern row and table are taken on the dot before. Inside one span v is
 * constant, so only a $2006 copy (or a $2000 table change) landing on a read
 * dot splits a read; ppu.nat.vprev/tableprev hold the earlier dot's value.
 * The raster keeps the step latches across spans, so a slot that rendering
 * enables part-way reloads stale data as the 2C02 does. The sprite-0 test
 * uses the bytes these same reads fetch, on drawn and undrawn frames. */
static void pn_bg_slot(unsigned k, bool next, unsigned b, unsigned d0, unsigned d1, bool draw, uint64_t ls)
{
    HwPpuRaster *R = &hw_ppu_raster;
    uint16_t v = ppu.v;
    uint64_t base = ls + b;
#define PN_BEFORE_V(read) (ppu.nat.vprev_at == base + (read) ? ppu.nat.vprev : v)
#define PN_BEFORE_TABLE(read)     ((unsigned)(ppu.nat.tableprev_at == base + (read) ? ppu.nat.tableprev : ppu.bg_table) << 12)
    uint8_t s0k = next ? ppu.nat.next_s0k : ppu.nat.cur_s0k;
    bool s0 = (next ? ppu.nat.next_s0 : ppu.nat.cur_s0) && k >= s0k && k < s0k + 3u;
    /* Boards that react to fetched addresses see every step whether or not
     * the frame is drawn. */
    bool steps = draw || pn.fetch_always || s0;
    if (steps) {
        if (b + 2 >= d0 && b + 2 < d1)
            R->nt = pn_nt((uint16_t)(0x2000 | (v & 0x0f00) | (PN_BEFORE_V(2) & 0xff)));
        if (b + 4 >= d0 && b + 4 < d1) {
            uint16_t low = PN_BEFORE_V(4);
            uint8_t at = pn_nt((uint16_t)(0x23c0 | (v & 0x0c00) | ((low >> 4) & 0x38) | ((low >> 2) & 7)));
            R->at = (uint8_t)((at >> (((v >> 4) & 4) | (v & 2))) & 3);
        }
        if (b + 6 >= d0 && b + 6 < d1)
            R->lo = pn_chr((uint16_t)(PN_BEFORE_TABLE(6) | R->nt << 4 | ((PN_BEFORE_V(6) >> 12) & 7)));
    }
    if (b + 8 < d0 || b + 8 >= d1) return;
    uint8_t hi = steps ? pn_chr((uint16_t)(PN_BEFORE_TABLE(8) | R->nt << 4 | ((PN_BEFORE_V(8) >> 12) & 7) | 8)) : 0;
#undef PN_BEFORE_V
#undef PN_BEFORE_TABLE
    if (s0) (next ? ppu.nat.next_s0m : ppu.nat.cur_s0m)[k - s0k] = (uint8_t)(R->lo | hi);
    if (draw) pn_store_tile(R->cur ^ (next ? 1u : 0u), k, R->lo, hi, R->at);
}
/* Sprite-0 hit over pixels [xa, xb) of the displayed line. Visible to a
 * $2002 read from the clock two dots after the pixel's (the two half-dot
 * stages of the reference). */
static void pn_sprite0(unsigned xa, unsigned xb, uint64_t ls)
{
    if (!ppu.nat.cur_s0 || !ppu.can_s0hit || !ppu.show_bg || !ppu.show_spr) return;
    unsigned x0 = ppu.nat.cur_x[0], opaque = ppu.nat.cur_lo[0] | ppu.nat.cur_hi[0];
    if (!opaque) return;
    if (xa < x0) xa = x0;
    if (xb > x0 + 8) xb = x0 + 8;
    if (xb > 255) xb = 255;
    if (!(ppu.show_bg8 && ppu.show_spr8) && xa < 8) xa = 8;
    for (unsigned x = xa; x < xb; ++x) {
        if (!(opaque >> (7 - (x - x0)) & 1)) continue;
        unsigned p = x + ppu.fine_x, k = p >> 3;
        if (k < ppu.nat.cur_s0k || k >= ppu.nat.cur_s0k + 3u) continue;
        if (ppu.nat.cur_s0m[k - ppu.nat.cur_s0k] >> (7 - (p & 7)) & 1) {
            ppu.can_s0hit = 0;
            ppu.nat.s0_at = ls + x + 3;
            return;
        }
    }
}

/* Dots [d0, d1) of a rendering line (visible or pre-render) with rendering
 * on: fetches, scroll increments, object evaluation and fetch. */
static void pn_render_span(unsigned line, unsigned d0, unsigned d1, uint64_t ls, bool pre, bool draw)
{
    bool draw_cur = draw && !pre;
    if (d0 <= 256 && d1 > 2) {
        for (unsigned j = d0 >= 8 ? (d0 - 1) / 8 : 0; j < 32; ++j) {
            unsigned b = 8 * j;
            if (b + 2 >= d1) break;
            if (!pre) pn_bg_slot(j + 2, false, b, d0, d1, draw_cur, ls);
            if (b + 8 >= d0 && b + 8 < d1) pn_incx();
        }
    }
    if (!pre && d0 <= 65 && d1 > 65) pn_evaluate(line, ls);
    if (d0 <= 256 && d1 > 256) pn_incy();
    if (d0 <= 257 && d1 > 257) {
        ppu.v = (uint16_t)((ppu.v & 0x7be0) | (ppu.t & 0x041f));
        ppu.oam_addr = 0;
    }
    if (pre && d0 <= 304 && d1 > 280) ppu.v = (uint16_t)((ppu.v & 0x041f) | (ppu.t & 0x7be0));
    if (!pre && d1 > 262 && d0 <= 318)
        for (unsigned s = 0; s < 8; ++s) {
            unsigned f = 262 + 8 * s;
            if (f >= d0 && f < d1) pn_fetch_object(line, s);
        }
    if (d0 <= 336 && d1 > 322) {
        bool draw_next = draw && (pre || line < 239);
        pn_bg_slot(0, true, 320, d0, d1, draw_next, ls);
        if (d0 <= 328 && d1 > 328) pn_incx();
        pn_bg_slot(1, true, 328, d0, d1, draw_next, ls);
        if (d0 <= 336 && d1 > 336) pn_incx();
    }
}

static void pn_a12_span(unsigned r, unsigned phys, unsigned d0, unsigned d1, uint64_t ls)
{
    if (!pn_fetching()) { pn_a12_offer((ppu.v >> 12) & 1, ls + d0); return; }
    unsigned pre = (unsigned)hw_prerender_line();
    if (phys < 240 || phys == pre) {
        unsigned kind = phys == pre || (r == 0 && ppu.skipped_dot);
        unsigned tables = pn_object_tables(phys == pre ? 239 : phys);
        const PnEdges *t = pn_line_edges(kind, ppu.bg_table, tables);
        for (unsigned k = 0; k < t->n; ++k) {
            unsigned d = t->e[k].dot;
            if (d >= d1) break;
            if (d >= d0) pn_a12_offer(t->e[k].level, ls + d);
        }
    } else if (phys == 240 && r == 240 && d0 == 0) {
        pn_a12_offer(ppu.bg_table, ls);   /* bg_fetch_tail's pattern address */
    }
}

static void pn_span(unsigned r, unsigned d0, unsigned d1, uint64_t ls)
{
    unsigned extra = pn_extra(), phys = pn_phys(r, extra), pre = (unsigned)hw_prerender_line();
    bool extra_line = r > 240 && r < 241u + extra;
    HR_COUNT(++pn_hr_spans);
    if (d0 == ppu.skipped_dot * (r == 0)) {
        hw_extra_timing.active = extra_line;
        hw_extra_timing.line = (uint16_t)(extra_line ? r - 240 : 0);
        if (!extra_line && (int)phys == hw_observe_line) hw_observe_hit = hw_frame_done = true;
    }
    if (d0 <= 1 && d1 > 1) {
        if (phys == 241 && !extra_line) {
            if (!ppu.nat.vblank_suppress) ppu.vblank = 1;
            ppu.nat.vblank_done = 1;
            ++picture_native_frames;
            hw_frame_done = hw_frame_end_hit = true;
        } else if (phys == pre) {
            ppu.vblank = ppu.s0hit = ppu.s0hit_late = ppu.overflow = ppu.overflow_late = 0;
            ppu.can_s0hit = 1;
            ppu.nat.s0_at = ppu.nat.ovf_at = PN_NEVER;
        }
    }
    bool draw = hw_ppu_raster.on;
    if (phys < 240) {
        if (draw && d0 <= 1 && d1 > 1) capture_line((int)phys);
        if (pn_fetching()) pn_render_span(phys, d0, d1, ls, false, draw);
        unsigned xa = d0 ? d0 - 1 : 0, xb = d1 > 257 ? 256 : d1 ? d1 - 1 : 0;
        if (xa < xb) {
            if (pn_rendering()) pn_sprite0(xa, xb, ls);
            if (draw) pn_draw(phys, xa, xb, ls);
        }
    } else if (phys == pre && pn_fetching()) {
        pn_render_span(phys, d0, d1, ls, true, draw);
    }
    if (hw_cart.watch_ppu_addr) pn_a12_span(r, phys, d0, d1, ls);
}

static void pn_line_end(unsigned r)
{
    /* The added lines follow scanline 240 (the reference consults the
     * setting there too), so a change takes effect from the next one. */
    if (r == 240) {
        unsigned setting = hw_extra_timing.extra_scanlines;
        ppu.nat.extra = (uint16_t)setting;
    }
    unsigned extra = pn_extra(), phys = pn_phys(r, extra), pre = (unsigned)hw_prerender_line();
    if (phys < 240 || phys == pre) {
        ppu.nat.cur_n = ppu.nat.next_n; ppu.nat.cur_s0 = ppu.nat.next_s0; ppu.nat.cur_s0k = ppu.nat.next_s0k;
        memcpy(ppu.nat.cur_attr, ppu.nat.next_attr, 8); memcpy(ppu.nat.cur_x, ppu.nat.next_x, 8);
        memcpy(ppu.nat.cur_lo, ppu.nat.next_lo, 8); memcpy(ppu.nat.cur_hi, ppu.nat.next_hi, 8);
        memcpy(ppu.nat.cur_s0m, ppu.nat.next_s0m, 3);
        ppu.nat.next_n = ppu.nat.next_s0 = 0;
        memset(ppu.nat.next_lo, 0, 8); memset(ppu.nat.next_hi, 0, 8); memset(ppu.nat.next_s0m, 0, 3);
        HwPpuRaster *R = &hw_ppu_raster;
        R->cur ^= 1;
        memset(R->tile[R->cur ^ 1], 0, sizeof(R->tile[0]));
        R->loaded[R->cur ^ 1] = 0;
        R->head_valid = R->pipe_pending;
        if (R->pipe_pending) {
            for (unsigned i = 0; i < 16; ++i)
                R->head[i] = R->pipe_shift + i < 16 ? R->pipe[R->pipe_shift + i] : (uint8_t)(2 | R->fill << 2);
            R->pipe_pending = 0;
        }
        pn.row_valid = 0;
    }
    if (phys == 239 && hw_ppu_raster.on) HR_COUNT(++pn_hr_frames_drawn);
    if (r + 1 == pre + extra) {
        /* The picture of the coming frame starts with the pre-render line's
         * fetch of line 0's first tiles. */
        hw_ppu_raster.on = pn_draw_wanted();
        HR_COUNT(if (!hw_ppu_raster.on) ++pn_hr_frames_undrawn);
#ifdef NESRECOMP_CYCLE_HDPACK
        HR_COUNT(if (hdpack_recording()) ++pn_hr_hdpack_frames);
#endif
    }
}

static void pn_new_frame(void)
{
    uint64_t boundary = ppu.nat.frame_base + pn_frame_len(pn_extra());
    ppu.odd_frame = !ppu.odd_frame;
    bool skip = !hw_pal() && ppu.odd_frame && pn_fetching();
    ppu.nat.frame_base = boundary - (skip ? 1 : 0);
    ppu.skipped_dot = skip;
    ppu.nat.vblank_done = ppu.nat.vblank_suppress = 0;
}

static void pn_advance(uint64_t target)
{
    /* The Zapper counts PPU clocks since it was attached. */
    pn.zbase = hw_zapper.dots - ppu.nat.synced;
    while (ppu.nat.synced < target) {
        uint64_t rel = ppu.nat.synced - ppu.nat.frame_base;
        if (rel >= pn_frame_len(pn_extra())) { pn_new_frame(); continue; }
        unsigned r = (unsigned)(rel / PN_LINE), d0 = (unsigned)(rel % PN_LINE);
        uint64_t room = target - ppu.nat.synced;
        unsigned d1 = room < PN_LINE - d0 ? d0 + (unsigned)room : PN_LINE;
        pn_span(r, d0, d1, ppu.nat.frame_base + (uint64_t)r * PN_LINE);
        ppu.nat.synced += d1 - d0;
        if (d1 == PN_LINE) pn_line_end(r);
    }
    if (hw_ppu_raster.on) hw_ppu_raster.synced = ppu.nat.synced;
    uint64_t rel = ppu.nat.synced - ppu.nat.frame_base;
    unsigned r = (unsigned)(rel / PN_LINE);
    ppu.scanline = (uint16_t)(r >= pn_lines() + pn_extra() ? 0 : pn_phys(r, pn_extra()));
    ppu.dot = (uint16_t)(rel % PN_LINE);
    if (ppu.nat.s0_at <= ppu.nat.synced) ppu.s0hit = ppu.s0hit_late = 1;
    if (ppu.nat.ovf_at <= ppu.nat.synced) ppu.overflow = ppu.overflow_late = 1;
    if (hw_zapper.port) hw_zapper.dots = pn.zbase + ppu.nat.synced;
}

/* A delayed register effect reaching its land time. */
static void pn_land(unsigned k)
{
    uint16_t value = ppu.nat.land_value[k];
    ppu.nat.land_at[k] = PN_NEVER;
    HR_COUNT(++pn_hr_lands);
    switch (k) {
    case PN_LAND_MASK:
        if (pn_rendering() != ((value & 0x18) != 0)) pn_pipe_toggle((value & 0x18) != 0);
        ppu.show_bg8 = (value & 0x02) != 0;
        ppu.show_spr8 = (value & 0x04) != 0;
        ppu.show_bg = ppu.instant_bg = (value & 0x08) != 0;
        ppu.show_spr = ppu.instant_spr = (value & 0x10) != 0;
        break;
    case PN_LAND_FETCH: {
        bool was = pn_fetching();
        ppu.eval_bg = (value & 0x08) != 0;
        ppu.eval_spr = (value & 0x10) != 0;
        if (was != pn_fetching()) pn.irq_valid = 0;
        break;
    }
    case PN_LAND_EMPH:
        ppu.greyscale = value & 1;
        ppu.emphasis = (uint8_t)(value >> 5);
        break;
    case PN_LAND_SCROLL:
        if (!ppu.nat.land_half) {
            ppu.fine_x = value & 7;
            ppu.t = (uint16_t)((ppu.t & 0x7fe0) | (value >> 3));
        } else {
            ppu.t = (uint16_t)((ppu.t & 0x0c1f) | ((value & 0xf8) << 2) | ((value & 7) << 12));
        }
        break;
    default:
        ppu.nat.vprev = ppu.v;
        ppu.nat.vprev_at = ppu.nat.synced;
        ppu.v = value;
        ppu.vbus = value;
        break;
    }
    ppu_native_deadline = 0;
}

static void pn_sync(uint64_t target)
{
    HR_COUNT(++pn_hr_syncs);
    for (;;) {
        unsigned k = PN_LANDS;
        uint64_t at = PN_NEVER;
        for (unsigned i = 0; i < PN_LANDS; ++i)
            if (ppu.nat.land_at[i] < at) { at = ppu.nat.land_at[i]; k = i; }
        if (k == PN_LANDS || at > target) break;
        pn_advance(at);
        pn_land(k);
    }
    pn_advance(target);
}

/* ---- deadlines ---- */

/* The next IRQ-asserting A12 edge of an MMC3-family board if nothing the
 * CPU does changes the inputs: the delivery rules above, run on a copy of
 * the counter. Searches about two frames; the horizon is itself a deadline. */
static void pn_predict_irq(void)
{
    pn.irq_valid = 1;
    pn.irq_at = pn.irq_horizon = PN_NEVER;
    bool rises = pn_rise_deadlines();
    if (!hw_cart.watch_ppu_addr || !pn_fetching() || !(rises || (pn_mmc3_family() && hw_cart.m.irq_enable))) return;
    HR_COUNT(++pn_hr_predictions);
    unsigned counter = hw_cart.m.irq_counter, reload = hw_cart.m.irq_reload, a12 = ppu.nat.a12;
    uint64_t low = hw_cart.m.a12_low_cycle, base = ppu.nat.frame_base, from = ppu.nat.synced;
    unsigned extra = pn_extra(), odd = ppu.odd_frame, skipped = ppu.skipped_dot;
    unsigned pre = (unsigned)hw_prerender_line();
    uint64_t limit = from + 2 * pn_frame_len(extra) + PN_LINE;
    pn.irq_horizon = limit;
    for (;;) {
        uint64_t len = pn_frame_len(extra);
        uint64_t rel = from > base ? from - base : 0;
        for (unsigned r = (unsigned)(rel / PN_LINE); r < pn_lines() + extra; ++r) {
            uint64_t ls = base + (uint64_t)r * PN_LINE;
            if (ls >= limit) return;
            unsigned phys = pn_phys(r, extra);
            const PnEdges *t = NULL;
            PnEdge one;
            unsigned n = 0;
            if (phys < 240 || phys == pre) {
                unsigned kind = phys == pre || (r == 0 && skipped);
                t = pn_line_edges(kind, ppu.bg_table, pn_object_tables(phys == pre ? 239 : phys));
                n = t->n;
            } else if (r == 240) {
                one = (PnEdge){ 0, ppu.bg_table };
                n = 1;
            }
            for (unsigned k = 0; k < n; ++k) {
                const PnEdge *e = t ? &t->e[k] : &one;
                uint64_t clock = ls + e->dot;
                if (clock < from || e->level == a12) continue;
                a12 = e->level;
                uint64_t cycle = pn_clock_cycle(clock);
                if (!a12) { low = cycle; continue; }
                if (cycle - low < 3) continue;
                if (rises) { pn.irq_at = clock; return; }
                if (!counter || reload) counter = hw_cart.m.irq_latch; else --counter;
                reload = 0;
                if (!counter) { pn.irq_at = clock; return; }
            }
        }
        base += len;
        odd = !odd;
        skipped = !hw_pal() && odd;
        if (skipped) --base;
        extra = hw_extra_timing.extra_scanlines;
    }
}

static inline void pn_min(uint64_t *best, uint64_t clock, uint64_t from)
{
    if (clock >= from && clock < *best) *best = clock;
}

/* The frame-relative events of a frame starting at clock b with x added
 * lines: VBlank, the pre-render clear, the added lines' APU pause edges and
 * the observation line. */
static void pn_frame_events(uint64_t *best, uint64_t b, unsigned x, uint64_t from)
{
    pn_min(best, b + (241u + x) * PN_LINE + 1, from);      /* VBlank */
    pn_min(best, b + (pn_lines() - 1u + x) * PN_LINE + 1, from);   /* pre-render clear */
    if (x) {
        /* hw_extra_timing.active (the APU pause) changes at these line
         * starts; the APU's next tick-0 clock must see it. */
        pn_min(best, b + 241u * PN_LINE, from);
        pn_min(best, b + (241u + x) * PN_LINE, from);
    }
    if (hw_observe_line >= 0 && hw_observe_line < (int)pn_lines()) {
        unsigned line = (unsigned)hw_observe_line;
        pn_min(best, b + (uint64_t)(line <= 240 ? line : line + x) * PN_LINE, from);
    }
}

static uint64_t pn_next_event(void)
{
    uint64_t from = ppu.nat.synced, best = PN_NEVER;
    unsigned setting = hw_extra_timing.extra_scanlines;
    /* Before scanline 240 ends, this frame's added lines are not decided:
     * they will be the setting then (pn_line_end). Both the setting now and
     * none are candidates, because the host can change it in between; an
     * early deadline only costs a service, a late one would deliver the
     * first pause edge (and with it the APU's freeze) a dot late. */
    bool decided = from - ppu.nat.frame_base >= 241u * PN_LINE;
    unsigned extra = decided ? pn_extra() : setting;
    pn_frame_events(&best, ppu.nat.frame_base, extra, from);
    if (!decided && extra) pn_frame_events(&best, ppu.nat.frame_base, 0, from);
    /* The next frame: one clock shorter if it skips, so its events can only
     * be late by assuming no skip; the setting can still change. */
    for (unsigned k = 0; k < (decided || !extra ? 1u : 2u); ++k) {
        uint64_t b = ppu.nat.frame_base + pn_frame_len(k ? 0 : extra) - 1;
        pn_frame_events(&best, b, setting, from);
        if (setting) pn_frame_events(&best, b, 0, from);
    }
    for (unsigned i = 0; i < PN_LANDS; ++i) pn_min(&best, ppu.nat.land_at[i], from);
    if (pn.irq_valid && pn.irq_at != PN_NEVER && pn.irq_at < from) pn.irq_valid = 0;
    if (pn.irq_valid && pn.irq_horizon <= from) pn.irq_valid = 0;
    if (!pn.irq_valid) pn_predict_irq();
    pn_min(&best, pn.irq_at, from);
    pn_min(&best, pn.irq_horizon, from);
    return best;
}

static void pn_refresh_deadline(void)
{
    if (!ppu_native_on) { ppu_native_deadline = PN_NEVER; return; }
    if (pn_hdpack_wanted()) { ppu_native_deadline = 0; return; }   /* hand over at VBlank */
    uint64_t e = pn_next_event();
    ppu_native_deadline = e == PN_NEVER ? PN_NEVER : pn_clock_tick(e) + 1;
}

static void pn_to_reference(void);
static void pn_classify(void);
void ppu_native_service(uint64_t master)
{
    HR_COUNT(++pn_hr_services);
    if (!hw_isolated) pn_sync(pn_target(master));
    /* Hand over only on tick 0 (its dot is already done here; the reference
     * takes every later one) and inside VBlank. */
    if (pn_hdpack_wanted() && !hw_isolated && master % pn_tpc() == 1 && !hw_extra_timing.active &&
        ppu.scanline >= 241 && ppu.scanline < (unsigned)hw_prerender_line()) {
        pn_to_reference();
        return;
    }
    pn_refresh_deadline();
}

/* Switches between this service and the reference dot machine, at VBlank
 * where neither carries pipeline state the other needs. */
static void pn_to_reference(void)
{
    for (unsigned k = 0; k < PN_LANDS; ++k)
        if (ppu.nat.land_at[k] != PN_NEVER) pn_land(k);
    uint64_t rel = ppu.nat.synced - 1 - ppu.nat.frame_base;
    ppu.scanline = (uint16_t)pn_phys((unsigned)(rel / PN_LINE), pn_extra());
    ppu.dot = (uint16_t)(rel % PN_LINE);
    ppu.instant_bg = ppu.eval_bg = ppu.show_bg;
    ppu.instant_spr = ppu.eval_spr = ppu.show_spr;
    ppu.render_count = pn_rendering() ? 5 : 0;
    ppu.w2001_delay = ppu.w2001_oam_delay = ppu.w2001_emph_delay = ppu.w2005_delay = ppu.w2006_delay = 0;
    ppu.rd_sr = ppu.wr_sr = ppu.pd_rb = ppu.rd_ale = ppu.wr_ale = ppu.db_par = ppu.tstep_latch = 0;
    memset(ppu.rl, 0, sizeof(ppu.rl)); memset(ppu.wl, 0, sizeof(ppu.wl));
    ppu.rl[1] = ppu.rl[3] = ppu.wl[1] = ppu.wl[3] = 1;
    ppu.vset = ppu.vblank_pending = ppu.read2002 = 0;
    ppu.vset_latch1 = 1; ppu.vset_latch2 = 0;
    ppu.s0hit_pending1 = ppu.s0hit_pending2 = ppu.oam2_reset = ppu.commit = 0;
    ppu.oamc_disabled = ppu.oamc_disabled_now = ppu.oamc_pending = ppu.palc_disabled = ppu.palc_v_left = 0;
    memset(ppu.spr_x, 0, 8); memset(ppu.spr_lo, 0, 8); memset(ppu.spr_hi, 0, 8);
    ppu.io_decay_clock = ppu.nat.synced;
    ppu.io_decay_next = UINT64_MAX;
    for (unsigned i = 0; i < 8; ++i)
        if (ppu.io_decay_deadline[i] > ppu.io_decay_clock && ppu.io_decay_deadline[i] < ppu.io_decay_next)
            ppu.io_decay_next = ppu.io_decay_deadline[i];
    hw_ppu_raster.on = 0;
    ppu_native_on = false;
    ppu.nat.active = 0;
    ppu_native_deadline = PN_NEVER;
    reference_ppu_state_reloaded();
    if (!pn.fallback) fprintf(stderr, "[ppu native] HD pack recording: reference picture while it records; counted on HR_ppu_native\n");
    pn.fallback = "hdpack";
    HR_COUNT(++pn_hr_switches);
}

static void pn_from_reference(void)
{
    unsigned extra = hw_extra_timing.extra_scanlines;
    ppu.nat.extra = (uint16_t)extra;
    ppu.nat.frame_base = ppu.nat.synced - 1 - ((241u + extra) * PN_LINE + 1);
    ppu.nat.vblank_done = 1;
    ppu.nat.vblank_suppress = 0;
    ppu.nat.s0_at = ppu.s0hit ? 0 : PN_NEVER;
    ppu.nat.ovf_at = ppu.overflow ? 0 : PN_NEVER;
    for (unsigned k = 0; k < PN_LANDS; ++k) ppu.nat.land_at[k] = PN_NEVER;
    ppu.nat.cur_n = ppu.nat.next_n = ppu.nat.cur_s0 = ppu.nat.next_s0 = 0;
    ppu.nat.a12 = hw_cart.m.a12;
    for (unsigned i = 0; i < 8; ++i)
        if (ppu.io_decay_deadline[i] > ppu.io_decay_clock)
            ppu.io_decay_deadline[i] = ppu.nat.synced + (ppu.io_decay_deadline[i] - ppu.io_decay_clock);
    hw_ppu_raster.on = 0;
    ppu_native_on = true;
    ppu.nat.active = 1;
    pn_classify();
    ppu_native_deadline = 0;
    HR_COUNT(++pn_hr_switches);
}

void ppu_native_observe(void)
{
    if (!ppu_native_on || hw_isolated) return;
    pn_sync(pn_target(pn_now_master()));
}

/* Writes that can reach the cartridge's registers (CHR banks, mirroring,
 * IRQ counter) catch the picture up first; MMC3 IRQ writes renew the
 * prediction afterwards. Work RAM writes do neither. */
void ppu_native_cart_write(uint16_t addr, bool after)
{
    if (!ppu_native_on) return;
    bool registers = addr >= 0x8000 || addr < 0x6000 ||
        hw_cart.mapper == 34 || hw_cart.mapper == 140 || hw_cart.mapper == 86 ||
        hw_cart.mapper == 87 || hw_cart.mapper == 101 || hw_cart.mapper == 184;
    if (!registers) return;
    if (!after) {
        HR_COUNT(++pn_hr_cart_syncs);
        if (!hw_isolated) pn_sync(pn_target(pn_access_master()));
        return;
    }
    if ((pn_mmc3_family() && addr >= 0xc000) || pn_rise_deadlines() || hw_cart.mapper == 64 || hw_cart.mapper == 158) {
        pn.irq_valid = 0;
        ppu_native_deadline = 0;
    }
}

/* ---- the machine's interface ---- */

const char *cyc_ppu_implementation(void) { return "NATIVE"; }

static void pn_from_reference(void);
void ppu_dot(void)
{
    if (ppu_native_on) return;
    reference_ppu_dot();
    ++ppu.nat.synced;   /* the clock index runs on under the reference too */
    if (ppu.nat.mode && ppu.scanline == 241 && ppu.dot == 1 && !hw_extra_timing.active && !pn_hdpack_wanted())
        pn_from_reference();
}
void ppu_half_dot(void)
{
    if (!ppu_native_on) reference_ppu_half_dot();
}
bool ppu_clock_cpu_tail(unsigned align)
{
    return !ppu_native_on && reference_ppu_clock_cpu_tail(align);
}

/* Cycles from tick 1 of the current cycle during which no service point can
 * reach the deadline. An n-cycle interval covers the rest of this cycle, n-1
 * whole cycles and tick 0 of the cycle after them (the access that ends it,
 * hw_native_interval_run), so the last service point it covers is that tick
 * 0 (base + n * tpc + 1), later than any sample tick of the cycle before.
 * Covering it would move every effect of a deadline on that tick - VBlank's
 * frame end, which the scheduler sees at the next instruction boundary - to
 * the next sample, an instruction later than the dot machine puts it. */
unsigned ppu_native_interval_limit(void)
{
    if (!ppu_native_on) return reference_ppu_native_interval_limit();
    if (ppu_native_deadline == 0) pn_refresh_deadline();
    unsigned tpc = pn_tpc();
    uint64_t deadline = ppu_native_deadline, base = hw.cycles * tpc;
    if (deadline < base + 2 + tpc) return 0;
    uint64_t n = (deadline - base - 2) / tpc;
    return n > UINT16_MAX ? UINT16_MAX : (unsigned)n;
}

void ppu_native_interval_run(unsigned cycles, unsigned align)
{
    if (!ppu_native_on) { reference_ppu_native_interval_run(cycles, align); return; }
    HR_COUNT(pn_hr_interval_cycles += cycles);
}

static uint8_t pn_oam_read(void)
{
    unsigned pre = (unsigned)hw_prerender_line();
    if (!pn_rendering() || (ppu.scanline >= 240 && ppu.scanline != pre)) return ppu.oam[ppu.oam_addr];
    /* Mid-evaluation bus values are not modeled; the nearest stable one. */
    HR_COUNT(++pn_hr_oam_read_approx);
    unsigned d = ppu.dot;
    if (d >= 1 && d <= 64) return 0xff;
    if (d >= 257 && d <= 320) { unsigned b = (d - 257) & 7; return ppu.oam2[((d - 257) >> 3) * 4 + (b > 3 ? 3 : b)]; }
    if (d > 320) return ppu.oam2[0];
    return ppu.oam[ppu.oam_addr];
}

static inline bool pn_in_render(void)
{
    return pn_fetching() && (ppu.scanline < 240 || ppu.scanline == (unsigned)hw_prerender_line());
}

/* A $2007 access puts v on the bus; with rendering off it stays there. */
static void pn_data_bus(uint16_t before)
{
    if (!hw_cart.watch_ppu_addr || pn_in_render()) return;
    pn_a12_offer((before >> 12) & 1, ppu.nat.synced);
    if (!pn_fetching()) pn_a12_offer((ppu.v >> 12) & 1, ppu.nat.synced);
}

static void pn_data_increment(void)
{
    if (pn_in_render()) { pn_incx(); pn_incy(); }
    else ppu.v = (uint16_t)((ppu.v + (ppu.inc32 ? 32 : 1)) & 0x7fff);
}

uint8_t ppu_read(uint16_t addr)
{
    if (!ppu_native_on) return reference_ppu_read(addr);
    HR_COUNT(++pn_hr_reads);
    uint64_t start = pn_access_master();
    if (!hw_isolated) pn_sync(pn_target(start));
    pn_io_decay();
    uint8_t value;
    switch (addr & 7) {
    case 2: {
        bool vblank = ppu.vblank;
        /* A read that starts just before VBlank's clock returns 0 and keeps
         * the flag (and NMI) from rising this frame. */
        uint64_t vbl = ppu.nat.frame_base + (241u + pn_extra()) * PN_LINE + 1;
        if (!vblank && !ppu.nat.vblank_done && vbl == pn_target(start)) ppu.nat.vblank_suppress = 1;
        /* The flag clears on the read's first dot, before the cycle's NMI
         * sample: a VBlank that rose after the previous sample raises no NMI. */
        ppu.vblank = 0;
        hw_clock_run_ticks(7);
        uint64_t end = pn_access_master();
        if (!hw_isolated) pn_sync(pn_target(end));
        bool s0 = ppu.nat.s0_at != PN_NEVER && pn_target(end - 2) > ppu.nat.s0_at;
        bool ovf = ppu.nat.ovf_at != PN_NEVER && pn_target(end) > ppu.nat.ovf_at;
        value = (uint8_t)((vblank ? 0x80 : 0) | (s0 ? 0x40 : 0) | (ovf ? 0x20 : 0) | (ppu.io_bus & 0x1f));
        ppu.addr_latch = 0;
        ppu.io_bus = value;
        pn_io_refresh(0xe0);
        break;
    }
    case 4:
        hw_clock_run_ticks(7);
        if (!hw_isolated) pn_sync(pn_target(pn_access_master()));
        value = pn_oam_read();
        ppu.io_bus = value;
        pn_io_refresh(0xff);
        break;
    case 7: {
        hw_cart_ppu_data_read();
        uint16_t a = ppu.v & 0x3fff, before = ppu.v;
        if (a >= 0x3f00) {
            unsigned pal = a & 0x1f;
            if (!(pal & 3)) pal &= 0x0f;
            value = (uint8_t)((ppu.palette[pal] & (ppu.greyscale ? 0x30 : 0x3f)) | (ppu.io_bus & 0xc0));
        } else {
            value = ppu.read_buffer;
        }
        ppu.read_buffer = pn_vram_read(a);
        ppu.io_bus = value;
        pn_io_refresh(0xff);
        hw_clock_run_ticks(7);
        pn_data_increment();
        pn_data_bus(before);
        break;
    }
    default:
        value = ppu.io_bus;
        break;
    }
    return value;
}

void ppu_write(uint16_t addr, uint8_t value)
{
    if (!ppu_native_on) { reference_ppu_write(addr, value); return; }
    HR_COUNT(++pn_hr_writes);
    uint64_t start = pn_access_master();
    if ((addr & 7) == 0 && !hw_isolated) {
        /* As on the reference (hw_ppu.c write_register): the register
         * latches before the CPU drives the new byte, so for its first two
         * master ticks t's nametable bits hold the bus's previous value. t
         * only reaches v through the scroll copies, and the reference makes
         * those at the end of a dot (dot 257's horizontal copy when dot 258
         * starts), while a span here makes them at the dot's own clock: so
         * the window is placed one PPU clock earlier. A copy inside it takes
         * the old nametable and the next line is fetched from that one. */
        unsigned step = pn_step();
        pn_sync(pn_target(start - step));
        ppu.t = (uint16_t)((ppu.t & 0x73ff) | ((hw.data_bus & 3) << 10));
        pn_sync(pn_target(start + 2 - step));
        ppu.t = (uint16_t)((ppu.t & 0x73ff) | ((value & 3) << 10));
    }
    if (!hw_isolated) pn_sync(pn_target(start));
    uint64_t now = ppu.nat.synced;
    ppu.io_bus = value;
    pn_io_refresh(0xff);
    switch (addr & 7) {
    case 0: {
        if (hw_isolated) ppu.t = (uint16_t)((ppu.t & 0x73ff) | ((value & 3) << 10));
        hw_clock_run_ticks(2);
        if (!hw_isolated) pn_sync(pn_target(pn_access_master()));
        unsigned old = ppu.bg_table | ppu.sprite_table << 1 | ppu.sprite16 << 2;
        ppu.nat.tableprev = ppu.bg_table;
        ppu.nat.tableprev_at = ppu.nat.synced;
        ppu.nmi_enable = (value & 0x80) != 0;
        ppu.inc32 = (value & 0x04) != 0;
        ppu.sprite16 = (value & 0x20) != 0;
        ppu.sprite_table = (value & 0x08) != 0;
        ppu.bg_table = (value & 0x10) != 0;
        ppu.t = (uint16_t)((ppu.t & 0x73ff) | ((value & 3) << 10));
        if (old != (unsigned)(ppu.bg_table | ppu.sprite_table << 1 | ppu.sprite16 << 2)) pn.irq_valid = 0;
        break;
    }
    case 1: {
        static const uint8_t mask_delay[4] = { 2, 2, 3, 2 };
        unsigned d = hw_pal() ? 2 : mask_delay[hw.align];
        ppu.nat.land_at[PN_LAND_MASK] = now + d - 1;
        ppu.nat.land_value[PN_LAND_MASK] = value;
        ppu.nat.land_at[PN_LAND_FETCH] = now + d;
        ppu.nat.land_value[PN_LAND_FETCH] = value;
        ppu.nat.land_at[PN_LAND_EMPH] = now + 1;
        ppu.nat.land_value[PN_LAND_EMPH] = value;
        ppu.w2001_value = value;
        break;
    }
    case 3:
        ppu.oam_addr = value;
        break;
    case 4:
        if (!pn_in_render() && !(hw_pal() && ppu.scanline >= 265 && ppu.scanline < 311)) {
            if ((ppu.oam_addr & 3) == 2) value &= 0xe3;
            ppu.oam[ppu.oam_addr++] = value;
            pn.table_valid = 0;
            if (ppu.sprite16) pn.irq_valid = 0;
        } else {
            ppu.oam_addr = (uint8_t)((ppu.oam_addr + 4) & 0xfc);
        }
        break;
    case 5:
        ppu.nat.land_at[PN_LAND_SCROLL] = now + (!hw_pal() && hw.align == 2 ? 2 : 1) - 1;
        ppu.nat.land_value[PN_LAND_SCROLL] = value;
        ppu.nat.land_half = ppu.addr_latch;
        ppu.addr_latch = !ppu.addr_latch;
        break;
    case 6:
        if (!ppu.addr_latch) {
            ppu.t = (uint16_t)((ppu.t & 0x00ff) | ((value & 0x3f) << 8));
        } else {
            ppu.t = (uint16_t)((ppu.t & 0x7f00) | value);
            if (content_write_hook && !hw_isolated)
                content_write_hook(6, ppu.t & 0x3fff, value, ppu.inc32 ? 32 : 1);
            ppu.nat.land_at[PN_LAND_ADDR] = now + (!hw_pal() && hw.align == 2 ? 5 : 4) - 1;
            ppu.nat.land_value[PN_LAND_ADDR] = ppu.t;
        }
        ppu.addr_latch = !ppu.addr_latch;
        break;
    case 7: {
        if (content_write_hook && !hw_isolated)
            content_write_hook(7, ppu.v & 0x3fff, value, ppu.inc32 ? 32 : 1);
        ppu.write_data = value;
        hw_clock_run_ticks(7);
        if (!hw_isolated) pn_sync(pn_target(pn_access_master()));
        uint16_t before = ppu.v;
        pn_vram_write(ppu.v, value);
        pn_data_increment();
        pn_data_bus(before);
        break;
    }
    default:
        break;
    }
    ppu_native_deadline = 0;
}

/* ---- power-on and restore ---- */

/* What this service cannot take over, and why. MMC5 observes every PPU read
 * (in-frame detection, ExRAM attributes, split screen, separate 8x16 sets);
 * Oeka Kids switches CHR on nametable-fetch addresses; the Bandai Datach and
 * BA-JUMP2 select PRG/EEPROM lines from PPU A10-A13 per fetch. HD packs
 * record per-fetch tile data. */
static const char *pn_unsupported(void)
{
    switch (hw_cart.mapper) {
    case 5: return "mmc5_ppu_reads";
    case 96: return "nametable_fetch_latch";
    case 153: case 157: return "ppu_address_prg_lines";
    default: break;
    }
    return NULL;
}



static void pn_classify(void)
{
    unsigned m = hw_cart.mapper;
    pn.plain_nt = !(m == 5 || m == 68 || m == 19 || m == 24 || m == 26);
    pn.plain_chr = !(m == 185 || m == 93 || m == 5 || m == 9 || m == 10);
    /* MMC2/MMC4 switch CHR on the fetched pattern addresses: every background
     * fetch happens, drawn or not. */
    pn.fetch_always = m == 9 || m == 10;
    pn.table_valid = pn.row_valid = pn.irq_valid = 0;
}

void ppu_power_on(void)
{
    reference_ppu_power_on();
    memset(&ppu.nat, 0, sizeof(ppu.nat));
    memset(&hw_ppu_raster, 0, sizeof(hw_ppu_raster));
    ppu.nat.synced = 1;
    ppu.nat.phase0 = hw_region_timing.phase;
    ppu.nat.s0_at = ppu.nat.ovf_at = PN_NEVER;
    for (unsigned i = 0; i < PN_LANDS; ++i) ppu.nat.land_at[i] = PN_NEVER;
    for (unsigned i = 0; i < 8; ++i) ppu.io_decay_deadline[i] = 0;
    ppu.nat.extra = hw_extra_timing.extra_scanlines;
    pn.fallback = pn_unsupported();
    ppu.nat.mode = pn.fallback == NULL;
    if (ppu.nat.mode && pn_hdpack_wanted()) pn.fallback = "hdpack";
    ppu_native_on = ppu.nat.active = pn.fallback == NULL;
    if (!ppu_native_on) {
        ++pn_hr_fallback_powerons;
        fprintf(stderr, "[ppu native] mapper %u: reference picture for this cartridge (%s); counted on HR_ppu_native\n",
                hw_cart.mapper, pn.fallback);
    }
    pn_classify();
    hw_ppu_raster.on = ppu_native_on && pn_draw_wanted();
    pn_refresh_deadline();
}

void ppu_state_reloaded(void)
{
    reference_ppu_state_reloaded();
    ppu_native_on = ppu.nat.active != 0;
    pn_classify();
    if (hw_ppu_raster.synced != ppu.nat.synced) hw_ppu_raster.on = 0;
    ppu_native_deadline = ppu_native_on ? 0 : PN_NEVER;
}

#if NESRECOMP_HEADROOM_COUNTERS
static unsigned pn_hr_reason(void)
{
    if (ppu_native_interval_limit()) return 6;
    return pn.irq_valid && pn.irq_at != PN_NEVER && pn_clock_tick(pn.irq_at) + 1 == ppu_native_deadline ? 4u : 3u;
}

static void pn_hr_print(void)
{
    hr_print("HR_ppu_native on=%d fallback=%s fallback_powerons=%llu syncs=%llu spans=%llu services=%llu reads=%llu writes=%llu "
             "cart_syncs=%llu lands=%llu frames_drawn=%llu frames_undrawn=%llu lines_drawn=%llu a12_offers=%llu "
             "irq_predictions=%llu interval_cycles=%llu oam_read_approx=%llu hdpack_frames_unserved=%llu pipe_approx=%llu a12_prg_edges=%llu hdpack_switches=%llu\n",
             ppu_native_on ? 1 : 0, pn.fallback ? pn.fallback : "none", (unsigned long long)pn_hr_fallback_powerons,
             (unsigned long long)pn_hr_syncs, (unsigned long long)pn_hr_spans, (unsigned long long)pn_hr_services,
             (unsigned long long)pn_hr_reads, (unsigned long long)pn_hr_writes, (unsigned long long)pn_hr_cart_syncs,
             (unsigned long long)pn_hr_lands, (unsigned long long)pn_hr_frames_drawn,
             (unsigned long long)pn_hr_frames_undrawn, (unsigned long long)pn_hr_lines_drawn,
             (unsigned long long)pn_hr_a12_offers, (unsigned long long)pn_hr_predictions,
             (unsigned long long)pn_hr_interval_cycles, (unsigned long long)pn_hr_oam_read_approx,
             (unsigned long long)pn_hr_hdpack_frames, (unsigned long long)pn_hr_pipe_approx, (unsigned long long)pn_hr_a12_prg_edges, (unsigned long long)pn_hr_switches);
}
#endif
