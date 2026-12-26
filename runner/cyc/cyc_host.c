/*
 * cyc_host.c - host for NESRecomp --cycle-accurate builds, and for the
 * TriCNES oracle (built with CYC_ORACLE, see runner/cyc/oracle).
 *
 *   <exe> <rom.nes> [options]
 *     --interp-only        never run recompiled code (not in the oracle)
 *     --align N            CPU/PPU clock alignment 0-3 (default 0)
 *     --ram-init MODE      CPU RAM at power-on: pattern (default, the reference
 *                          console's), zeros or ones (what other emulators do)
 *     --scale N            window scale (default: config.ini WindowScale, 3)
 *
 *   Headless (implied by any of the options below, or --headless):
 *     --frames N           frames to run (default 600; with --acccoin, a limit)
 *     --acccoin            drive AccuracyCoin's "run all tests" and report
 *     --spam PAGE ROW      play one AccuracyCoin test over and over the way a
 *                          player does: walk to PAGE (0 based) and ROW, then
 *                          mash A while tapping Down and Up between ROW and the
 *                          row below it. Reports every result the ROM writes.
 *     --spam-seed N        seed for which frames those taps land on
 *     --spam-no-dpad       mash A only, leaving the cursor where it is
 *     --input FILE         hold buttons on a schedule, so a headless run can be
 *                          driven into a game rather than sitting on its title
 *                          screen. One `<frame> [buttons]` line per change,
 *                          buttons being A, B, SELECT, START, UP, DOWN, LEFT and
 *                          RIGHT joined by + (none, or -, releases everything);
 *                          `2:` before the list sets controller 2. Each line
 *                          holds until the next one's frame. Both a recompiled
 *                          build and the oracle read the same file, so a run
 *                          driven this way stays comparable.
 *     --hash-out FILE      write, per frame, hashes of the observable trace
 *                          (cyc_trace.h) and of memory and the picture, the CPU
 *                          registers, and last a hash of the hardware internals;
 *                          recompiled, --interp-only and oracle runs of the same
 *                          ROM must match line for line
 *     --trace-frame N      with --trace-out, print every trace record of frame N
 *     --trace-out FILE
 *     --state-frame N      with --state-out, write every hashed hardware field
 *     --state-out FILE     at the end of frame N (cyc_hw_state_dump)
 *     --mem-frame N        with --mem-out, write the memories and picture the
 *     --mem-out FILE       mem= hash covers at the end of frame N
 *     --miss-log FILE      ROM addresses that began an instruction on the
 *                          interpreter, with counts, merged into FILE (use it
 *                          as game.toml [game] cycle_seed_file)
 *     --capture-log FILE   RAM code that ran on the interpreter with no
 *                          compiled view (instructions, chunk snapshots, bytes
 *                          stores changed under a view), merged into FILE (use
 *                          it as game.toml [game] cycle_capture_file)
 *     --ram-view-list FILE the program's compiled RAM views and their state at exit
 *     --screenshot FILE    save the last frame as PNG
 *     --shot-every N       also save every Nth frame, as FILE with the frame
 *                          number before its extension (shot.png -> shot_00120.png)
 *     --wav-out FILE       record the audio output (48 kHz mono)
 *     --console MODEL      the analog output stage the audio goes through
 *                          (cyc_core.h cyc_set_console): nes (front-loader:
 *                          90 Hz + 440 Hz high-pass, 14 kHz low-pass), famicom
 *                          (37 Hz high-pass) or default: famicom for boards
 *                          made only for the Famicom with expansion audio (FDS,
 *                          Namco 163, VRC6, VRC7), nes otherwise. A compiled
 *                          program's default is game.toml [game] console.
 *     --frame-log FILE     binary per-frame snapshot of CPU RAM, CIRAM, palette,
 *                          OAM, cartridge/PRG RAM, CHR RAM, the picture's
 *                          color indices and the FDS sound unit's state
 *                          (format: write_frame_log below)
 *     --frame-log-frames A:B  only frames A..B
 *     --frame-log-at WHEN  vblank (default: at the frame's end) or mesen (at
 *                          scanline 240 dot 0, where Mesen/nesref end a frame)
 *     --ring-out FILE      the event ring (cyc_ring.h) at exit; development
 *                          builds only (a player build has no ring)
 *     --ring-frames A:B    only events of frames A..B
 *
 *   Famicom Disk System (<exe> <image.fds|.qd>, or no image for a program
 *   compiled with game.toml [fds] image):
 *     --fds-bios FILE      the RAM Adapter BIOS; default the window's config.ini
 *                          [FDS] Bios (the launcher's Select BIOS...); headless
 *                          runs use game.toml [fds] bios instead (cyc_fds_bios.h).
 *                          Any file name: only the identity counts, 8192 bytes
 *                          and the CRC32 the compiled program (or its .toml) records.
 *     --fds-boot-disk S    side in the drive at power-on: none, or a side (0 =
 *                          disk 1 side A, 1 = 1B, ...; A, B, 1A, 2B also work).
 *                          Default 0; nesref's default is none.
 *     --fds-event F:ACTION eject, insert[=SIDE] or select=SIDE before frame F
 *                          (nesref DISK_EJECT / DISK_INSERT / DISK_SELECT at
 *                          f=F). --input files take `F DISK_EJECT`,
 *                          `F DISK_INSERT [SIDE]` and `F DISK_SELECT SIDE`.
 *     --fds-profile P      mesen (default, nesref's core), mesen2, hardware
 *     --fds-crc MODE       computed (real CRC-16 in the side streams, default)
 *                          or mesen (Mesen's constant $4D $62)
 *     --fds-crc-check      report CRC mismatches in $4030.4 in any profile
 *     --fds-write-protect  the disk's write-protect tab is broken off
 *     --fds-write-at W     where a written byte lands: head (default) or mesen
 *                          (two bytes behind, as nesref's core; hw_fds.c)
 *     --save-file FILE     the disk save: what the game writes to its disk,
 *                          loaded at start and saved when the drive stops, on
 *                          eject and at exit (cyc_fds_save.inc). The image is
 *                          never written. A windowed run without it saves to
 *                          <exe dir>/saves/<image stem>.fdssave; --no-save
 *                          turns that off.
 *     --fds-import-ips FILE  start from a Mesen/nesref disk save (<stem>.ips)
 *     --fds-export-ips FILE  also write the disk as a Mesen .ips at each save
 *     --fds-hle LIST       the HLE tier (common/nes_fds_hle.h): auto-swap,
 *                          fast-load, all, off, no-auto-swap, no-fast-load.
 *                          Overrides NESRECOMP_FDS_HLE, which overrides
 *                          game.toml [fds] hle; default off. An axis the BIOS or
 *                          image cannot support is refused with the reason.
 *     --realtime           headless: pace frames at the console's 60.0988 Hz as
 *                          the window does (fast load then skips the pacing of
 *                          load frames), and report the wall-clock time of loads
 *     --input lines `F DISK_ACTION` (or --fds-event F:action) press the Disk
 *                          action (cyc_disk_action.h) before frame F: the first
 *                          press shows the drive, presses while its toast is up
 *                          swap to the next side. The toast's clock is emulated
 *                          time headless.
 *     --present-out FILE   headless: also save what a window would present
 *     --present-every N    (the picture plus the toast), every Nth frame and the
 *                          last, numbered like --shot-every. Never the picture
 *                          --screenshot, --hash-out or --frame-log see. A game
 *                          with its own compositor (cyc_render.h) presents at
 *                          its width (cyc_video.h).
 *     --present-size WxH   headless: the drawable size a window of that size
 *                          would have, for a game presenting at "fit"
 *
 *   Save states (cyc_state.h): the whole machine, the host's frame counter and
 *   drive, and the mods' records, at a frame's end:
 *     --save-state F:FILE  write one after frame F (repeatable)
 *     --replay-exact       a diagnostic replay (tools/cyc/replay_diagnostic.py,
 *                          cyc_replay.h): the Disk action's own timer is off, so
 *                          the drive changes only as the --input file says
 *     --load-state FILE    start from one: the run continues at the frame it
 *                          was saved after (inputs and disk events before it
 *                          are skipped), and its --hash-out lines continue the
 *                          saved run's
 *
 *   Mods (a game built with nesrecomp_add_cycle_game ... MODS, cyc_session.h):
 *     --mods-root DIR      read the mod catalog DIR (packages/, state.toml) and
 *                          activate its selection; headless runs read none
 *                          without it. The window reads <exe dir>/mods.
 *   A game's own options (cyc_host_extras.h) follow its --help lines.
 *
 *   Window (SDL builds without headless options): config.ini beside the
 *   executable holds the settings and every binding (cyc_settings.h); a build
 *   with recomp-ui opens its launcher first and has an in-game menu (the Menu
 *   shortcut, Escape by default). NESRECOMP_NO_LAUNCHER=1 skips the launcher.
 *     --virtual-pad FILE   attach an SDL virtual game controller and press its
 *                          buttons on a schedule (`<frame> <names>`, SDL names
 *                          joined by +, `-` releases): drives the controller
 *                          bindings end to end without a physical pad
 *     --present-out FILE / --present-every N   read back what the window
 *                          presented (picture, toast, menu, dev bar)
 *     --window-input FILE replay the NES pad/disk --input format through SDL
 *     --exit-after N       close the window after N frames
 *     --uncapped           omit pacing; requires --exit-after, retains normal
 *                          rendering/audio synthesis and reports measured FPS
 *     --config FILE        the settings file (default <exe dir>/config.ini)
 *     --tcp PORT           development builds only: the TCP debug server
 *                          (cyc_tcp.h; also NESRECOMP_CYC_TCP,
 *                          or debug.ini beside the executable: port 4370): input,
 *                          the Disk action, the menu, screenshots of the picture
 *                          and of the window, state, the event ring
 *                          (development builds)
 *     --hidden             never show the window (with SDL_VIDEODRIVER=dummy,
 *                          nothing reaches a desktop); drive it over --tcp
 *
 * Without CYC_WITH_SDL the host is always headless.
 */
#include "cyc_accuracycoin.h"
#include "cyc_core.h"
#include "cyc_host.h"
#include "../../common/nes_cart.h"
#include "retro_presentation/png.h"
#include "cyc_ring.h"
#include "cyc_tcp.h"
#include "cyc_trace.h"
#include "../../common/nes_fds.h"
#include "../../common/nes_fds_hle.h"
#include "cyc_disk_action.h"
#include "cyc_fds_bios.h"
#include "cyc_overlay.h"
#include "cyc_cheat.h"

#ifndef CYC_ORACLE
#include "cyc_diagnostics.h"
#ifndef CYC_ORACLE
#include "cyc_path_report.h"
#endif
#include "cyc_hooks.h"
#include "cyc_mod.h"
#include "cyc_ramview.h"
#include "cyc_recomp.h"
#include "cyc_render.h"
#include "cyc_run.h"
#include "cyc_session.h"
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
#include "cyc_hdpack.h"
#include "mod_runtime.h"
#endif
#include "cyc_state.h"
#include "cyc_video.h"
#if defined(CYC_LAUNCHER_SHORTCUTS)
#include "launcher_icons.h"   /* --desktop-shortcut / --steam-shortcut */
#endif
#ifdef NESRECOMP_NET
#include "cyc_net.h"
#include <SDL.h>
#ifdef NES_HOST_HAS_RECOMP_UI
#include "nes_host_lobby.h"
#endif
#endif
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#if defined(CYC_WITH_SDL) && !defined(CYC_ORACLE)
int cyc_sdl_main(const char *title, int scale);
void cyc_sdl_state_variant(const char *suffix);
void cyc_sdl_option(const char *name, const char *value);
void cyc_sdl_present_out(const char *path, long every);
void cyc_sdl_image_path(const char *path);
#endif
#ifdef CYC_ORACLE
void cyc_oracle_address_report(void *file);
#endif

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)n);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return buf;
}

#ifndef CYC_ORACLE
#ifdef CYC_EMBEDDED_ROM_PATCH
/* A program compiled from a patched image (a translation) can carry its patch:
 * the game project links cyc_rom_patch_ips (an IPS) and defines
 * CYC_EMBEDDED_PATCH_STOCK_CRC32 (CRC32 of the stock image after its 16-byte
 * iNES header) and CYC_EMBEDDED_PATCH_RESULT_CRC32 (CRC32 of the whole compiled
 * image). When the player's file is the stock image, the patch is applied in
 * memory and the result, checked, is what runs: the compiled program. Any other
 * file is left as it is. Nothing is written to disk. */
extern const unsigned char cyc_rom_patch_ips[];
extern const size_t cyc_rom_patch_ips_size;

static uint32_t ep_crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

static uint8_t *embedded_rom_patch(uint8_t *image, size_t *size)
{
    if (!image || *size <= 16 || memcmp(image, "NES\x1a", 4)) return image;
    if (ep_crc32(image + 16, *size - 16) != (uint32_t)(CYC_EMBEDDED_PATCH_STOCK_CRC32)) return image;
    const uint8_t *p = cyc_rom_patch_ips;
    size_t n = cyc_rom_patch_ips_size, len = *size, i = 5;
    uint8_t *out = (uint8_t *)malloc(len);
    if (!out || n < 8 || memcmp(p, "PATCH", 5)) goto fail;
    memcpy(out, image, len);
    while (i + 3 <= n && memcmp(p + i, "EOF", 3)) {
        if (i + 5 > n) goto fail;
        size_t off = (size_t)p[i] << 16 | (size_t)p[i + 1] << 8 | p[i + 2];
        size_t sz = (size_t)p[i + 3] << 8 | p[i + 4];
        const uint8_t *src = NULL;
        uint8_t fill = 0;
        i += 5;
        if (sz == 0) {                          /* RLE record */
            if (i + 3 > n) goto fail;
            sz = (size_t)p[i] << 8 | p[i + 1];
            fill = p[i + 2];
            i += 3;
        } else {
            if (i + sz > n) goto fail;
            src = p + i;
            i += sz;
        }
        if (off + sz > len) {
            uint8_t *grown = (uint8_t *)realloc(out, off + sz);
            if (!grown) goto fail;
            out = grown;
            memset(out + len, 0, off + sz - len);
            len = off + sz;
        }
        if (src) memcpy(out + off, src, sz);
        else memset(out + off, fill, sz);
    }
    if (ep_crc32(out, len) != (uint32_t)(CYC_EMBEDDED_PATCH_RESULT_CRC32)) goto fail;
    fprintf(stderr, "stock image: built-in patch applied in memory\n");
    free(image);
    *size = len;
    return out;
fail:
    free(out);
    fprintf(stderr, "stock image: the built-in patch could not be applied (left as it is)\n");
    return image;
}
#endif

static void write_miss_log(const char *path) {
    /* Merge with an existing log so runs accumulate; the recompiler reads the
     * first column (game.toml [game] cycle_seed_file). */
    size_t slots = cyc_run_miss_slots();
    unsigned bank_count = (unsigned)(slots / 32768);
    unsigned new_addrs = 0;
    for (size_t i = 0; i < slots; i++) new_addrs += cyc_run_miss[i] != 0;
    FILE *mf = fopen(path, "r");
    if (mf) {
        char line[128];
        unsigned bank, addr, count;
        while (fgets(line, sizeof(line), mf)) {
            if (line[0] == '#') continue;
            /* `BB:AAAA [count]`, or `AAAA [count]` from a run of an NROM
             * program or a hand-written seed: no bank means the one this
             * cartridge has there now. */
            int got = sscanf(line, "4k:%x:%x %u", &bank, &addr, &count);
            if (got >= 2) {
                if (got < 3) count = 0;
            } else if ((got = sscanf(line, "%x:%x %u", &bank, &addr, &count)) >= 2) {
                if (bank >= (bank_count + 1)/2) continue;
                bank = (bank * 2 + ((addr >> 12) & 1)) & (bank_count - 1);
                if (got < 3) count = 0;
            } else {
                got = sscanf(line, "%x %u", &addr, &count);
                if (got < 1 || addr < 0x8000 || addr > 0xffff) continue;
                bank = hw_prg_bank4((uint16_t)addr);
                count = got == 2 ? count : 0;
            }
            if (addr < 0x8000 || addr > 0xffff || bank >= bank_count) continue;
            unsigned index = ((bank * 8 + ((addr >> 12) & 7)) << 12) | (addr & 0xfff);
            if (index >= slots) continue;
            uint32_t add = count ? count : 1;
            uint32_t *slot = &cyc_run_miss[index];
            *slot = *slot + add < add ? UINT32_MAX : *slot + add;
        }
        fclose(mf);
    }
    mf = fopen(path, "w");
    if (mf) {
        fprintf(mf, "# ROM instruction starts executed by the interpreter: PRG bank, address, count.\n"
                    "# Written by %s --miss-log (merged across runs).\n",
                cyc_native_program_name ? cyc_native_program_name : "cyc_interp");
        for (size_t i = 0; i < slots; i++) {
            if (!cyc_run_miss[i]) continue;
            unsigned bank;
            uint16_t addr;
            cyc_run_miss_decode((unsigned)i, &bank, &addr);
            fprintf(mf, "4k:%02X:%04X %u\n", bank, addr, cyc_run_miss[i]);
        }
        /* RAM instruction starts (CPU RAM, and cartridge RAM such as the FDS's
         * PRG RAM), as comments: the recompiler skips them, since code the
         * program writes at run time is not in the ROM image to compile. They
         * are here to explain a coverage gap seeds cannot close. */
        if (cyc_run_ram_miss) {
            unsigned ram_addrs = 0;
            for (int a = 0; a < 0x10000; a++) ram_addrs += cyc_run_ram_miss[a] != 0;
            if (ram_addrs) {
                unsigned stable = 0, varied = 0;
                fprintf(mf, "#\n# %u RAM addresses also started an instruction this run (not seedable).\n"
                            "# 'opcodes' is how many distinct opcode bytes ever began an instruction\n"
                            "# there; 1 means only operands change at that address.\n"
                            "# address count opcodes\n", ram_addrs);
                for (int a = 0; a < 0x10000; a++) {
                    if (!cyc_run_ram_miss[a]) continue;
                    unsigned ops = 0;
                    if (cyc_run_ram_opcodes) {
                        const uint8_t *set = cyc_run_ram_opcodes + (size_t)a * 32;
                        for (int b = 0; b < 32; b++)
                            for (int k = 0; k < 8; k++) ops += (set[b] >> k) & 1;
                    }
                    if (ops > 1) varied++; else stable++;
                    fprintf(mf, "# %04X %u %u\n", a, cyc_run_ram_miss[a], ops);
                }
                fprintf(mf, "# %u addresses with one opcode, %u with several\n", stable, varied);
            }
        }
        fclose(mf);
    }
    printf("miss-log: %u ROM addresses started an instruction on the interpreter this run -> %s\n", new_addrs,
           path);
}
#endif

/* ---- --input: a button schedule ---- */

/* A NES pad, MSB first: A B Select Start Up Down Left Right (cyc_core.h). */
typedef struct {
    long    frame;
    uint8_t port, buttons;
    uint8_t logical;      /* 1: sets the logical seat `port` (L<n>:), 2: returns it to following the pad */
    uint32_t game_buttons; /* logical == 3: optional host actions X<n>:L+R */
} InputStep;

static InputStep *input_steps;
static int        input_count, input_next;
static bool       window_scripted_input;
static uint8_t    input_held[4];
/* A logical seat (what mods see, cyc_session.h) normally equals the pad; a
 * diagnostic replay (cyc_replay.h) records the rare frames where the window's
 * menu-release gate made them differ, as `L<n>:` lines. */
static uint8_t    input_logical[4];
static bool       input_logical_set[4];
static uint32_t   input_game[4];
static bool       input_game_set[4];
static bool       replay_exact;   /* --replay-exact: the drive changes only as the input file says */

#ifndef CYC_ORACLE
typedef struct { long frame; int x, y, trigger; } ZapperStep;
static ZapperStep *zapper_steps;
static int zapper_count, zapper_next;
static bool load_zapper_input(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "cannot read Zapper input %s\n", path); return false; }
    char line[256];
    long last = -1;
    bool ok = true;
    while (fgets(line, sizeof(line), f)) {
        char *comment = strchr(line, '#');
        if (comment) *comment = 0;
        char *text = line;
        while (*text == ' ' || *text == '\t') text++;
        if (!*text || *text == '\r' || *text == '\n') continue;
        ZapperStep step;
        char extra;
        if (sscanf(text, "%ld %d %d %d %c", &step.frame, &step.x, &step.y, &step.trigger, &extra) != 4 ||
            step.frame < 0 || step.frame < last || (step.trigger != 0 && step.trigger != 1)) { ok = false; break; }
        ZapperStep *grown = (ZapperStep *)realloc(zapper_steps, (size_t)(zapper_count + 1) * sizeof(*grown));
        if (!grown) { ok = false; break; }
        zapper_steps = grown;
        zapper_steps[zapper_count++] = step;
        last = step.frame;
    }
    fclose(f);
    if (!ok) fprintf(stderr, "%s: Zapper input is ordered lines of FRAME X Y TRIGGER(0|1)\n", path);
    return ok;
}

static void zapper_tick(long frame)
{
    while (zapper_next < zapper_count && zapper_steps[zapper_next].frame <= frame) {
        const ZapperStep *s = &zapper_steps[zapper_next++];
        cyc_set_zapper(s->x, s->y, s->trigger != 0);
    }
}
#endif

/* ---- FDS disk events: nesref's DISK_EJECT / DISK_SELECT / DISK_INSERT ----
 * Applied between frames, before frame F runs (after F frames), which is
 * where nesref applies them ("f=F", after F retro_runs). */
typedef struct {
    long frame;
    char action;   /* 'E'ject, 'S'elect, 'I'nsert, 'A': a press of the Disk action */
    int  side;     /* -1: the selected side */
} DiskEvent;

static DiskEvent *disk_events;
static int        disk_event_count, disk_event_next;
static unsigned   disk_selected;

/* A side: an index (0 = disk 1 side A), or A, B, 1A, 1B, 2A, ... as nesref. */
static int parse_side(const char *s) {
    if (!s || !*s) return -1;
    if (s[0] >= '1' && s[0] <= '9' && (s[1] == 'A' || s[1] == 'a' || s[1] == 'B' || s[1] == 'b') && !s[2])
        return (s[0] - '1') * 2 + (s[1] == 'B' || s[1] == 'b');
    if ((s[0] == 'A' || s[0] == 'a') && !s[1]) return 0;
    if ((s[0] == 'B' || s[0] == 'b') && !s[1]) return 1;
    char *end;
    long v = strtol(s, &end, 10);
    return end != s && !*end && v >= 0 && v < 256 ? (int)v : -1;
}

static bool add_disk_event(long frame, const char *action, const char *arg) {
    DiskEvent e = { frame, 0, -1 };
    if (!strcmp(action, "eject") || !strcmp(action, "DISK_EJECT")) e.action = 'E';
    else if (!strcmp(action, "insert") || !strcmp(action, "DISK_INSERT")) e.action = 'I';
    else if (!strcmp(action, "select") || !strcmp(action, "DISK_SELECT")) e.action = 'S';
    else if (!strcmp(action, "action") || !strcmp(action, "DISK_ACTION")) e.action = 'A';
    else return false;
    if (e.action == 'A' && arg && *arg) return false;
    if (arg && *arg && (e.side = parse_side(arg)) < 0) return false;
    if (e.action == 'S' && e.side < 0) return false;
    DiskEvent *grown = (DiskEvent *)realloc(disk_events, sizeof(DiskEvent) * (size_t)(disk_event_count + 1));
    if (!grown) return false;
    disk_events = grown;
    /* Frame order; events of one frame keep their order. */
    int i = disk_event_count++;
    while (i > 0 && disk_events[i - 1].frame > frame) { disk_events[i] = disk_events[i - 1]; --i; }
    disk_events[i] = e;
    return true;
}

static bool parse_disk_event_arg(const char *spec) {
    char buf[64], *colon, *eq;
    snprintf(buf, sizeof(buf), "%s", spec);
    if (!(colon = strchr(buf, ':'))) return false;
    *colon = 0;
    char *end;
    long frame = strtol(buf, &end, 10);
    if (end == buf || *end || frame < 0) return false;
    char *action = colon + 1;
    if ((eq = strchr(action, '='))) *eq++ = 0;
    return add_disk_event(frame, action, eq);
}

static bool name_is(const char *s, size_t n, const char *name) {
    size_t i = 0;
    for (; i < n && name[i]; i++) {
        char a = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
        if (a != name[i]) return false;
    }
    return i == n && !name[i];
}

static uint8_t parse_buttons(const char *s) {
    static const struct { const char *name; uint8_t bit; } NAMES[] = {
        { "A", 0x80 },     { "B", 0x40 },    { "SELECT", 0x20 }, { "START", 0x10 },
        { "UP", 0x08 },    { "DOWN", 0x04 }, { "LEFT", 0x02 },   { "RIGHT", 0x01 },
    };
    uint8_t b = 0;
    while (*s) {
        while (*s == '+' || *s == ' ' || *s == '\t') s++;
        size_t n = 0;
        while (s[n] && s[n] != '+' && s[n] != ' ' && s[n] != '\t' && s[n] != '\n' && s[n] != '\r') n++;
        if (!n) break;
        for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
            if (name_is(s, n, NAMES[i].name)) {
                b |= NAMES[i].bit;
                break;
            }
        }
        s += n;
    }
    return b;
}

static uint32_t parse_game_buttons(const char *s) {
    uint32_t bits = 0;
    while (*s) {
        while (*s == '+' || *s == ' ' || *s == '\t') s++;
        size_t n = 0;
        while (s[n] && s[n] != '+' && s[n] != ' ' && s[n] != '\t' && s[n] != '\n' && s[n] != '\r') n++;
        if (!n) break;
        if (name_is(s, n, "L")) bits |= 1u;
        if (name_is(s, n, "R")) bits |= 2u;
        s += n;
    }
    return bits;
}

static int cheat_count;
static bool load_input(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "cannot read %s\n", path);
        return false;
    }
    int cap = 64;
    input_steps = (InputStep *)malloc(sizeof(InputStep) * cap);
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || *p == '\r' || !*p) continue;
        char *end;
        long frame = strtol(p, &end, 10);
        if (end == p) continue;
        p = end;
        while (*p == ' ' || *p == '\t') p++;
        if (cyc_cheat_is_command(p)) {
#ifdef CYC_ORACLE
            fprintf(stderr, "%s: cheat commands are not available in the oracle: %s", path, p);
            fclose(f);
            return false;
#else
            CycCheat cheat;
            char err[96] = "out of memory";
            if (!cyc_cheat_parse(p, &cheat, err, sizeof err) || !cyc_cheat_schedule(frame, &cheat)) {
                fprintf(stderr, "%s: %s: %s", path, err, p);
                fclose(f);
                return false;
            }
            cheat_count++;
            continue;
#endif
        }
        if (!strncmp(p, "DISK_", 5)) {
            char action[32] = "", arg[32] = "";
            if (sscanf(p, "%31s %31s", action, arg) < 1 || !add_disk_event(frame, action, arg)) {
                fprintf(stderr, "%s: bad disk command: %s", path, p);
                fclose(f);
                return false;
            }
            continue;
        }
        uint8_t port = 0, logical = 0;
        if ((p[0] == 'X' || p[0] == 'x') && p[1] >= '1' && p[1] <= '4' && p[2] == ':')
            port = (uint8_t)(p[1]-'1'), p += 3, logical = 3;
        else if (p[0] >= '1' && p[0] <= '4' && p[1] == ':') port = (uint8_t)(p[0]-'1'), p += 2;
        else if ((p[0] == 'L' || p[0] == 'l') && p[1] >= '1' && p[1] <= '4' && p[2] == ':') {
            port = (uint8_t)(p[1]-'1'), p += 3;
            logical = *p == '=' ? 2 : 1;
        }
        if (input_count == cap) {
            cap *= 2;
            input_steps = (InputStep *)realloc(input_steps, sizeof(InputStep) * cap);
        }
        input_steps[input_count].frame = frame;
        input_steps[input_count].port = port;
        input_steps[input_count].buttons = (*p == '-' || logical == 2) ? 0 : parse_buttons(p);
        input_steps[input_count].logical = logical;
        input_steps[input_count].game_buttons = logical == 3 ? parse_game_buttons(p) : 0;
        input_count++;
    }
    fclose(f);
    printf("input: %d steps, %d disk events, %d cheat commands from %s\n", input_count, disk_event_count, cheat_count,
           path);
    return true;
}

static void input_tick(long frame) {
    while (input_next < input_count && input_steps[input_next].frame <= frame) {
        const InputStep *st = &input_steps[input_next];
        if (st->logical == 3) {
            input_game[st->port] = st->game_buttons;
            input_game_set[st->port] = true;
        } else if (st->logical) {
            input_logical_set[st->port] = st->logical == 1;
            input_logical[st->port] = st->buttons;
        } else {
            input_held[st->port] = st->buttons;
        }
        input_next++;
    }
    uint8_t buttons[2] = {input_held[0], input_held[1]};
#ifndef CYC_ORACLE
    uint8_t logical[4];
    for (int i = 0; i < 4; ++i) logical[i] = input_logical_set[i] ? input_logical[i] : input_held[i];
    cyc_session_logical_input(logical,4);
    cyc_session_game_input(input_game,4);
    cyc_session_input(buttons);
#endif
    cyc_set_controller(0, buttons[0]);
    cyc_set_controller(1, buttons[1]);
}

#ifndef CYC_ORACLE
static uint64_t emulated_ms(long frame);
static void disk_tick(long frame) {
    while (disk_event_next < disk_event_count && disk_events[disk_event_next].frame <= frame) {
        const DiskEvent *e = &disk_events[disk_event_next++];
        bool ok;
        if (e->action == 'E') {
            int side = cyc_fds_side();
            ok = cyc_fds_eject();
            if (ok) disk_selected = (unsigned)side;
            printf("[cyc disk] f=%ld eject%s\n", frame, ok ? "" : " (drive already empty)");
            if (ok) cyc_host_disk_ejected();
        } else if (e->action == 'A') {
            cyc_host_disk_press(emulated_ms(frame), frame);
        } else if (e->action == 'S') {
            ok = cyc_fds_side() < 0 && (unsigned)e->side < cyc_fds_side_count();
            if (ok) disk_selected = (unsigned)e->side;
            printf("[cyc disk] f=%ld select side %d%s\n", frame, e->side,
                   ok ? "" : " (refused: drive not empty or no such side)");
        } else {
            unsigned side = e->side >= 0 ? (unsigned)e->side : disk_selected;
            ok = cyc_fds_insert(side);
            if (ok) disk_selected = side;
            printf("[cyc disk] f=%ld insert side %u%s\n", frame, side,
                   ok ? "" : " (refused: drive not empty or no such side)");
        }
    }
}

/* Replay the existing NES-pad/disk route through normal SDL presentation.
 * The desktop loop still owns session input, rendering and audio production. */
bool cyc_host_window_scripted(void) { return window_scripted_input; }
bool cyc_host_window_replay(long frame, uint8_t *buttons, size_t count)
{
    if (!window_scripted_input) return false;
    while (input_next < input_count && input_steps[input_next].frame <= frame) {
        if (input_steps[input_next].logical == 3) {
            input_game[input_steps[input_next].port] = input_steps[input_next].game_buttons;
            input_game_set[input_steps[input_next].port] = true;
        } else if (!input_steps[input_next].logical) input_held[input_steps[input_next].port] = input_steps[input_next].buttons;
        ++input_next;
    }
    memcpy(buttons, input_held, count < 4 ? count : 4);
    if (disk_event_count) disk_tick(frame);
    return true;
}
void cyc_host_window_game_input(uint32_t *buttons, size_t count) {
    for (size_t p = 0; p < count && p < 4; p++) if (input_game_set[p]) buttons[p] = input_game[p];
}
/* ---- the FDS HLE tier: requests, capability facts, the plan ---- */
static NesFdsHleRequest hle_req;
static NesFdsHlePlan    hle_plan;
static CycFdsHle        hle_core;
static char             hle_text[48];

/* The disk-ID check anchor of the BIOS: the built-in one for a known image
 * (verified against its code), else hle_id_check / hle_id_pointer in the
 * BIOS's identity file (<bios>.toml), which must name a JSR in the BIOS. */
static NesFdsHleAnchor hle_anchor(const char *bios_path, uint32_t bios_crc) {
    NesFdsHleAnchor a = nes_fds_hle_builtin_anchor(bios_crc);
    if (!a.id_check) {
        char toml[1024];
        snprintf(toml, sizeof(toml), "%s", bios_path);
        char *dot = strrchr(toml, '.'), *slash = strrchr(toml, '/'), *bslash = strrchr(toml, '\\');
        if (dot && dot > slash && dot > bslash) *dot = 0;
        strncat(toml, ".toml", sizeof(toml) - strlen(toml) - 1);
        FILE *f = fopen(toml, "r");
        if (f) {
            char line[256];
            unsigned v;
            while (fgets(line, sizeof(line), f)) {
                if (sscanf(line, " hle_id_check = \"0x%x\"", &v) == 1 || sscanf(line, " hle_id_check = 0x%x", &v) == 1)
                    a.id_check = (uint16_t)v;
                else if (sscanf(line, " hle_id_pointer = \"0x%x\"", &v) == 1 ||
                         sscanf(line, " hle_id_pointer = 0x%x", &v) == 1)
                    a.id_pointer = (uint8_t)v;
            }
            fclose(f);
        }
        if (a.id_check) { a.check_len = 1; a.check[0] = 0x20; }   /* a JSR */
    }
    uint8_t b;
    if (a.id_check && a.id_check < 0xE000) a.id_check = 0;
    for (unsigned i = 0; a.id_check && i < a.check_len; ++i)
        if (!cyc_debug_peek((uint16_t)(a.id_check + i), &b) || b != a.check[i]) a.id_check = 0;
    return a;
}

static void hle_describe(void) {
    /* The drive bar's font: capitals, digits, space and -.:/()= */
    const NesFdsHlePlan *p = &hle_plan;
    snprintf(hle_text, sizeof(hle_text), "HLE%s%s%s%s", p->auto_swap ? " SWAP" : "", p->fast_load ? " FAST" : "",
             !p->auto_swap && !p->fast_load ? " OFF" : "", p->auto_swap_denied ? " (NO SWAP)" : "");
}

uint32_t cyc_host_settings_revision;   /* bumped when the FDS HLE plan changes (cyc_replay.h) */

static void hle_apply(bool banner) {
    ++cyc_host_settings_revision;
    hle_plan = nes_fds_hle_plan(hle_req);
    hle_core.auto_swap = hle_plan.auto_swap;
    hle_core.fast_load = hle_plan.fast_load;
    cyc_fds_hle_configure(&hle_core);
    hle_describe();
    if (!banner) return;
    /* Said whenever any source asked anything, so a refusal is never silent:
     * "fds hle: auto-swap on (cli), fast-load REFUSED (env): why", one entry
     * per axis of nes_fds_hle_axes(). */
    const NesFdsHlePlan *p = &hle_plan;
    NesFdsHleAsk *asks[5] = { &hle_req.config, &hle_req.user, &hle_req.env, &hle_req.cli, &hle_req.live };
    unsigned n;
    const NesFdsHleAxis *ax = nes_fds_hle_axes(&n);
    bool asked = false;
    for (int i = 0; i < 5; ++i)
        for (unsigned a = 0; a < n; ++a) asked |= *nes_fds_hle_ask_axis(asks[i], &ax[a]) >= 0;
    if (!asked) return;
    printf("fds hle:");
    for (unsigned a = 0; a < n; ++a) {
        bool denied = nes_fds_hle_plan_denied(p, &ax[a]);
        printf("%s %s %s (%s)%s%s", a ? "," : "", ax[a].word,
               nes_fds_hle_plan_on(p, &ax[a]) ? "on" : denied ? "REFUSED" : "off", nes_fds_hle_plan_from(p, &ax[a]),
               denied ? ": " : "", denied ? nes_fds_hle_plan_why(p, &ax[a]) : "");
    }
    printf("\n");
}

/* A live toggle (a dev build's keys): flip axis `axis` of nes_fds_hle_axes(). */
const char *cyc_host_hle_toggle(int axis) {
    unsigned n;
    const NesFdsHleAxis *ax = nes_fds_hle_axes(&n);
    if (axis < 0 || (unsigned)axis >= n) return hle_text;
    *nes_fds_hle_ask_axis(&hle_req.live, &ax[axis]) = nes_fds_hle_plan_on(&hle_plan, &ax[axis]) ? 0 : 1;
    hle_apply(true);
    fflush(stdout);
    return hle_text;
}

/* The player's saved choice for an axis (the runtime menu): -1 says nothing. */
void cyc_host_hle_user_set(unsigned axis, int8_t value) {
    unsigned n;
    const NesFdsHleAxis *ax = nes_fds_hle_axes(&n);
    if (axis >= n) return;
    *nes_fds_hle_ask_axis(&hle_req.user, &ax[axis]) = value < 0 ? -1 : value ? 1 : 0;
    hle_apply(true);
    fflush(stdout);
}

/* ---- the player's Disk action (cyc_disk_action.h) on the real drive ----
 * Both the window's bindable Disk shortcut and the headless --input
 * DISK_ACTION command drive this one state machine; it changes the drive
 * only through cyc_fds_eject/insert (as --fds-event does), and an eject saves
 * the disk like any other. */
static CycDiskAction disk_action;
static bool          disk_action_ready;
static long          disk_action_frame_now;

static int      dd_side(void *c) { (void)c; return cyc_fds_side(); }
static unsigned dd_count(void *c) { (void)c; return cyc_is_fds() ? cyc_fds_side_count() : 0; }
static bool     dd_motor(void *c) { (void)c; return cyc_fds_motor_on(); }
static bool     dd_writing(void *c) { (void)c; return cyc_fds_writing(); }
static const char *dd_save(void *c) { (void)c; return cyc_host_disk_save_status(); }
static bool dd_eject(void *c)
{
    (void)c;
    int side = cyc_fds_side();
    if (!cyc_fds_eject()) return false;
    disk_selected = (unsigned)side;
    printf("[cyc disk] f=%ld eject side %d (disk action)\n", disk_action_frame_now, side);
    fflush(stdout);
    cyc_host_disk_ejected();
    return true;
}
static bool dd_insert(void *c, unsigned side)
{
    (void)c;
    if (!cyc_fds_insert(side)) return false;
    disk_selected = side;
    printf("[cyc disk] f=%ld insert side %u (disk action)\n", disk_action_frame_now, side);
    fflush(stdout);
    return true;
}

CycDiskAction *cyc_host_disk_action(void)
{
    if (!disk_action_ready) {
        CycDiskDrive d = { NULL, dd_side, dd_count, dd_eject, dd_insert, dd_motor, dd_writing, dd_save };
        cyc_disk_action_init(&disk_action, &d);
        disk_action_ready = true;
    }
    return &disk_action;
}

CycDiskPress cyc_host_disk_press(uint64_t now_ms, long frame)
{
    disk_action_frame_now = frame;
    CycDiskPress r = cyc_disk_action_press(cyc_host_disk_action(), now_ms, frame);
    static const char *const WHAT[] = { "none", "peek", "swap", "next side", "insert" };
    CycDiskToast t;
    cyc_disk_action_toast(&disk_action, now_ms, &t);
    printf("[cyc disk] f=%ld disk action: %s (side %d, target %d)\n", frame, WHAT[r], t.side, t.target);
    fflush(stdout);
    return r;
}

CycDiskPress cyc_host_disk_choose(uint64_t now_ms, long frame, unsigned side)
{
    disk_action_frame_now = frame;
    return cyc_disk_action_choose(cyc_host_disk_action(), now_ms, frame, side);
}

bool cyc_host_disk_frame(uint64_t now_ms, long frame)
{
    if (!cyc_is_fds()) return false;
    disk_action_frame_now = frame;
    return cyc_disk_action_frame(cyc_host_disk_action(), now_ms, frame);
}

/* The dev build's F1/F3 and the menu's eject/insert rows change the drive
 * directly; a swap the Disk action had scheduled gives way to them. */
bool cyc_host_disk_eject(long frame)
{
    cyc_disk_action_cancel(cyc_host_disk_action());
    disk_action_frame_now = frame;
    int side = cyc_fds_side();
    if (!cyc_fds_eject()) return false;
    disk_selected = (unsigned)side;
    printf("[cyc disk] f=%ld eject side %d\n", frame, side);
    fflush(stdout);
    cyc_host_disk_ejected();
    return true;
}

bool cyc_host_disk_insert(long frame, unsigned side)
{
    cyc_disk_action_cancel(cyc_host_disk_action());
    if (!cyc_fds_insert(side)) return false;
    disk_selected = side;
    printf("[cyc disk] f=%ld insert side %u\n", frame, side);
    fflush(stdout);
    return true;
}

unsigned cyc_host_disk_selected(void) { return disk_selected; }
void     cyc_host_disk_select(unsigned side) { if (side < cyc_fds_side_count()) disk_selected = side; }

/* Headless runs use emulated time for the toast's clock, so a scripted
 * DISK_ACTION run is the same at any speed. */
static uint64_t emulated_ms(long frame) { return (uint64_t)((double)frame * 1000.0 / 60.0988); }

const NesFdsHlePlan    *cyc_host_hle_plan(void) { return &hle_plan; }
const NesFdsHleRequest *cyc_host_hle_request(void) { return &hle_req; }
const char *cyc_host_hle_text(void) { return hle_text; }

/* --realtime and the window: the console's frame rate, and fast load. */
double cyc_host_frame_seconds(void) {
#ifdef CYC_ORACLE
    return 1.0 / 60.0988;
#else
    return cyc_frame_seconds();
#endif
}
bool   cyc_host_frame_unpaced(void) { return hle_plan.fast_load && cyc_fds_hle_loading(); }

static double wall_seconds(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
#endif
}

static void wait_until(double t) {
    for (;;) {
        double left = t - wall_seconds();
        if (left <= 0) return;
#ifdef _WIN32
        if (left > 0.002) Sleep((DWORD)((left - 0.001) * 1000));
#else
        if (left > 0.002) usleep((useconds_t)((left - 0.001) * 1e6));
#endif
    }
}

/* --frame-log: "CYCFRAME" + u32 version (2), then per frame
 *   u32 frame, u32 cycles low, u32 cycles high, u32 lengths[6] (CPU RAM,
 *   CIRAM, cartridge RAM, CHR RAM, picture bytes, FDS sound unit state),
 *   u8 palette[32], u8 oam[256], then the six blobs; the picture is 256x240
 *   little-endian u16 color indices (color | emphasis << 6), the FDS state
 *   cyc_fds_audio_state() (0 bytes on a cartridge). Version 1 had no FDS
 *   length or blob. */
static void write_frame_log(FILE *f, long frame) {
    size_t ciram_len, cart_len, chr_len;
    const uint8_t *ciram = cyc_ppu_ciram(&ciram_len), *cart = cyc_cart_ram(&cart_len), *chr = cyc_chr_ram(&chr_len);
    uint8_t audio[CYC_FDS_AUDIO_STATE_BYTES];
    size_t audio_len = cyc_is_fds() ? cyc_fds_audio_state(audio) : 0;
    uint64_t cycles = cyc_cycle_count();
    uint32_t head[9] = { (uint32_t)frame, (uint32_t)cycles, (uint32_t)(cycles >> 32), 0x800,
                         (uint32_t)ciram_len, (uint32_t)cart_len, (uint32_t)chr_len, 256 * 240 * 2,
                         (uint32_t)audio_len };
    fwrite(head, sizeof(head), 1, f);
    fwrite(cyc_ppu_palette(), 1, 32, f);
    fwrite(cyc_ppu_oam(), 1, 256, f);
    fwrite(cyc_cpu_ram(), 1, 0x800, f);
    fwrite(ciram, 1, ciram_len, f);
    if (cart_len) fwrite(cart, 1, cart_len, f);
    if (chr_len) fwrite(chr, 1, chr_len, f);
    fwrite(cyc_frame_index(), 2, 256 * 240, f);
    if (audio_len) fwrite(audio, 1, audio_len, f);
}
#endif

#ifndef CYC_ORACLE
/* --frame-log-at mesen: the record is taken at Mesen's frame end instead. */
static FILE *observe_log;
static long  observe_frame, observe_first, observe_last;
static void observe_frame_log(void) {
    if (observe_frame >= observe_first && (observe_last < 0 || observe_frame <= observe_last))
        write_frame_log(observe_log, observe_frame);
}
#endif

static bool parse_range(const char *s, long *a, long *b) {
    char *end;
    *a = strtol(s, &end, 10);
    if (end == s || *end != ':') return false;
    const char *t = end + 1;
    *b = strtol(t, &end, 10);
    return end != t && !*end && *a >= 0 && *b >= *a;
}

static void write_hash_line(FILE *f, long frame) {
    CycCpuState s;
    cyc_cpu_state(&s);
    fprintf(f, "%ld trace=%016llX mem=%016llX PC=%04X A=%02X X=%02X Y=%02X S=%02X P=%02X int=%u%u cycles=%llu "
               "hw=%016llX\n",
            frame, (unsigned long long)cyc_trace_hash, (unsigned long long)cyc_mem_state_hash(), s.pc, s.a, s.x, s.y,
            s.s, s.p, s.do_nmi, s.do_irq, (unsigned long long)cyc_cycle_count(),
            (unsigned long long)cyc_hw_state_hash());
}

/* 16-bit mono PCM WAV, header rewritten with the final length on close. */
static void wav_header(FILE *f, int rate, uint32_t samples) {
    uint32_t data = samples * 2;
    uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0};
    uint32_t v[] = {36 + data, (uint32_t)rate, (uint32_t)rate * 2};
    memcpy(h + 4, &v[0], 4);
    memcpy(h + 24, &v[1], 4);
    memcpy(h + 28, &v[2], 4);
    h[32] = 2, h[34] = 16;
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data, 4);
    fseek(f, 0, SEEK_SET);
    fwrite(h, 1, sizeof(h), f);
    fseek(f, 0, SEEK_END);
}

/* "shots/run.png" + frame 120 -> "shots/run_00120.png" */
static void numbered_path(char *buf, size_t n, const char *base, long frame) {
    const char *slash = strrchr(base, '/'), *bslash = strrchr(base, '\\');
    const char *name = slash > bslash ? slash : bslash;
    const char *dot = strrchr(name ? name : base, '.');
    int stem = (int)(dot ? (size_t)(dot - base) : strlen(base));
    snprintf(buf, n, "%.*s_%05ld%s", stem, base, frame, dot ? dot : ".png");
}

#ifndef CYC_ORACLE
/* --present-out: what a window would present after frame `frame` -- the
 * picture, then the Disk action's toast when it is up at now_ms -- drawn in a
 * copy, never in the machine's picture. */
static void write_presentation(const char *base, long frame, uint64_t now_ms, bool numbered)
{
    static uint32_t *buf;
    static size_t capacity;
    int w, h;
    const CycHostExtras *extras = cyc_session_extras();
    const uint32_t *pic = extras && extras->present ? extras->present(extras->ctx, &w, &h) : NULL;
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
    const uint32_t *hd = cyc_hdpack_mod_present(&w, &h);
    if (hd) pic = hd;
#endif
    if (!pic || w <= 0 || h <= 0 || w > CYC_PRESENT_MAX_DIMENSION || h > CYC_PRESENT_MAX_DIMENSION)
        pic = cyc_render_present(&w, &h);
    size_t needed=(size_t)w*(size_t)h;
    if(needed>capacity) {
        uint32_t *next=realloc(buf,needed*sizeof(*buf));
        if(!next){fprintf(stderr,"cannot allocate presentation screenshot\n");return;}
        buf=next;capacity=needed;
    }
    memcpy(buf, pic, (size_t)w * (size_t)h * sizeof(uint32_t));
    CycDiskToast t;
    if (cyc_is_fds() && cyc_disk_action_toast(cyc_host_disk_action(), now_ms, &t)) {
        char title[64], body[256];
        cyc_disk_toast_text(&t, "DISK", title, sizeof(title), body, sizeof(body));
        cyc_overlay_toast(buf, w, h, title, body);
    }
    char path[1024];
    if (numbered) numbered_path(path, sizeof(path), base, frame);
    else snprintf(path, sizeof(path), "%s", base);
    if (rp_png_write_argb(path, buf, w, h, w) != 0) fprintf(stderr, "cannot write %s\n", path);
}

/* ---- save states: the headless host's section (cyc_state.h) ----
 * The next frame's number, the side a disk insert puts in, and a swap the
 * Disk action has in flight. */
typedef struct {
    uint32_t version;
    uint32_t disk_selected;
    int64_t  next_frame;
    int64_t  insert_at;
    int32_t  swap_target, last_side;
    uint8_t  eject_pending, pad[7];
} HostState;
static long s_loaded_frame = -1;

static size_t host_state_save(uint8_t *out, size_t cap)
{
    if (!out || cap < sizeof(HostState)) return sizeof(HostState);
    HostState h;
    memset(&h, 0, sizeof(h));
    const CycDiskAction *a = cyc_host_disk_action();
    h.version = 1;
    h.next_frame = (int64_t)cyc_ring_frame;
    h.disk_selected = disk_selected;
    h.swap_target = a->target;
    h.last_side = a->last_side;
    h.insert_at = a->insert_at;
    h.eject_pending = a->eject_pending;
    memcpy(out, &h, sizeof(h));
    return sizeof(h);
}

static bool host_state_load(const uint8_t *data, size_t len, bool apply)
{
    HostState h;
    if (len != sizeof(h)) return false;
    memcpy(&h, data, sizeof(h));
    if (h.version != 1 || h.next_frame < 0) return false;
    if (!apply) return true;
    CycDiskAction *a = cyc_host_disk_action();
    disk_selected = h.disk_selected;
    a->target = h.swap_target;
    a->last_side = h.last_side;
    a->insert_at = (long)h.insert_at;
    a->eject_pending = h.eject_pending != 0;
    s_loaded_frame = (long)h.next_frame;
    return true;
}

static const CycStateHost HOST_STATE = { host_state_save, host_state_load };

typedef struct { long frame; const char *path; } StateSave;
static StateSave *s_state_saves;
static int        s_state_save_count;

static bool add_state_save(const char *spec)
{
    char *end;
    long f = strtol(spec, &end, 10);
    if (end == spec || *end != ':' || f < 0 || !end[1]) return false;
    StateSave *grown = (StateSave *)realloc(s_state_saves, sizeof(StateSave) * (size_t)(s_state_save_count + 1));
    if (!grown) return false;
    s_state_saves = grown;
    s_state_saves[s_state_save_count].frame = f;
    s_state_saves[s_state_save_count].path = end + 1;
    s_state_save_count++;
    return true;
}
#endif

#include "cyc_save.inc"
#ifndef CYC_ORACLE
#ifdef NESRECOMP_HAS_FDS
#include <cyc_fds_save.inc>
#else
#include "cyc_disk_none.inc"
#endif
#endif

/* Shared with game-owned password saves and the launcher's password editor. */
#ifndef CYC_ORACLE
static bool s_saves_enabled = true;
bool cyc_host_saves_enabled(void) { return s_saves_enabled; }
#endif

/* Multi-image builds. A game whose executable regions are shared between
 * cartridge images can ship one executable for all of them by defining this
 * hook strongly; the weak default accepts only the image that was compiled.
 * `prg_hash` is the loaded payload's FNV-1a, the value compared below.
 * Acceptance is not a claim that the bytes agree: NESRECOMP_NATIVE_PRG_GUARDS
 * still checks every compiled byte, so a differing region falls back to the
 * interpreter instead of running stale native code. */
#if defined(__GNUC__)
__attribute__((weak))
#endif
bool cyc_game_image_accepted(uint32_t prg_hash) {
    (void)prg_hash;
    return false;
}

#ifdef NESRECOMP_CYCLE_HDPACK_MODS
/* The committed HD pack's patch made another cartridge of the player's ROM (more
 * graphics banks, a battery): insert it before any mod touches the machine. It
 * runs its own compiled program where this build has one. */
static bool s_pack_cartridge;
static bool insert_pack_cartridge(char *err, size_t err_len)
{
    s_pack_cartridge = false;                       /* a session restart may drop the pack */
#if defined(CYC_WITH_SDL)
    cyc_sdl_state_variant("");
#endif
    const NESModHdPack *pack = nes_mod_hd_pack();
    if (!pack || !pack->patched_image) return true;
    NesCartInfo info;
    if (!nes_cart_image(pack->patched_image, pack->image_size, &info) ||
        !cyc_load_ines(pack->patched_image, pack->image_size)) {
        snprintf(err, err_len, "The HD pack's patched cartridge is not supported.");
        return false;
    }
    s_pack_cartridge = true;
#if defined(CYC_WITH_SDL)
    cyc_sdl_state_variant(".hd");                   /* the original's save state stays its own */
#endif
    if (!cyc_native_program_name) return true;
#ifdef CYC_MULTI_PROGRAM
    cyc_native_program_select(cyc_prg_hash());
#endif
    if (cyc_prg_hash() == cyc_native_prg_hash &&
        nes_cart_identity_compatible_region(&info, cyc_native_cart_hash, cyc_cart_region() == CYC_REGION_PAL)) {
        cyc_diagnostics_note("HD pack cartridge %08X: running its own compiled program", cyc_prg_hash());
        return true;
    }
    if (cyc_run_native) {
        cyc_run_native = false;
        cyc_diagnostics_note("HD pack cartridge %08X was not compiled into this build: running the cycle interpreter", cyc_prg_hash());
        cyc_path_report_fallback("HD pack cartridge %08X (compiled %08X): the whole run is interpreted",
                                 cyc_prg_hash(), cyc_native_prg_hash);
    }
    return true;
}
#endif

#ifdef CYC_ORACLE
int main(int argc, char **argv) {
#else
static int host_main(int argc, char **argv) {
#endif
    const char *rom_path = NULL, *hash_out = NULL, *trace_out = NULL, *screenshot = NULL, *state_out = NULL,
               *wav_out = NULL, *mem_out = NULL;
    const char *save_file=NULL, *datach_save=NULL, *barcode=NULL;
    long barcode_frame=0; unsigned barcode_speed=1000;
    long mem_frame = -1, shot_every = 0;
#ifndef CYC_ORACLE
    const char *miss_log = NULL, *capture_log = NULL, *view_list = NULL, *play_miss_log = NULL;
#endif
    int align = 0, scale = 0;          /* 0: the window scale in config.ini */
    CycConsole console = CYC_CONSOLE_DEFAULT;
    bool console_given = false;
    long frames = 600, trace_frame = -1, state_frame = -1;
    int spam_page = -1, spam_row = 0;
    const char *input_file = NULL;
    unsigned spam_seed = 1;
    bool spam_dpad = true;
    bool acccoin = false, headless = false, frames_given = false;
    int shortcut_action = 0;   /* 1 = desktop shortcut, 2 = Steam, then exit */
#ifndef CYC_ORACLE
    const char *ring_out = NULL, *frame_log = NULL, *fds_bios = NULL;
    const char *fds_import_ips = NULL, *fds_export_ips = NULL, *fds_hle_arg = NULL;
    const char *present_out = NULL, *load_state = NULL, *mods_root = NULL;
    long present_every = 0;
    int present_w = 0, present_h = 0;
    int replay_video[4] = {-1, 0, 0, 0}, replay_view = -1;
    int extra_scanlines = -1;
    int region = -1;
    int zapper_port = -1;
    const char *zapper_input = NULL;
    bool bad_option = false;
    bool frame_log_mesen = false, no_save = false, realtime = false;
    NesFdsHleAsk saved_hle = NES_FDS_HLE_ASK_NONE;
    const char *saved_bios = NULL;     /* the window's config.ini [FDS] Bios */
    long ring_first = 0, ring_last = -1, log_first = 0, log_last = -1;
    CycFdsOptions fds_opt;
    cyc_fds_default_options(&fds_opt);
#if NESRECOMP_DEBUG_RINGS
    cyc_ring_dump_at_exit_from_env();
#endif
#endif
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--spam") && i + 2 < argc) {
            spam_page = atoi(argv[++i]);
            spam_row = atoi(argv[++i]);
            headless = true;
        }
        else if (!strcmp(argv[i], "--spam-seed") && i + 1 < argc) spam_seed = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--spam-no-dpad")) spam_dpad = false;
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) input_file = argv[++i], headless = true;
        else if (!strcmp(argv[i], "--window-input") && i + 1 < argc) input_file = argv[++i];
        else if (!strcmp(argv[i], "--datach-save-file") && i+1<argc) datach_save=argv[++i];
        else if (!strcmp(argv[i], "--barcode") && i+1<argc) { barcode=argv[++i]; headless=true; }
        else if (!strcmp(argv[i], "--barcode-frame") && i+1<argc) barcode_frame=atol(argv[++i]);
        else if (!strcmp(argv[i], "--barcode-module-cycles") && i+1<argc) barcode_speed=(unsigned)strtoul(argv[++i],NULL,10);
        else if (!strcmp(argv[i], "--save-file") && i + 1 < argc) save_file=argv[++i];
        else if (!strcmp(argv[i], "--align") && i + 1 < argc) align = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ram-init") && i + 1 < argc) {
            const char *m = argv[++i];
            if (!strcmp(m, "zeros")) cyc_ram_init = CYC_RAM_ZEROS;
            else if (!strcmp(m, "ones")) cyc_ram_init = CYC_RAM_ONES;
            else if (!strcmp(m, "pattern")) cyc_ram_init = CYC_RAM_PATTERN;
            else { fprintf(stderr, "--ram-init: zeros, ones or pattern\n"); return 2; }
        }
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--headless")) headless = true;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atol(argv[++i]), frames_given = headless = true;
#ifndef CYC_ORACLE
        else if (!strcmp(argv[i], "--zapper-port") && i + 1 < argc) {
            const char *port = argv[++i];
            if (strlen(port) != 1 || port[0] < '0' || port[0] > '2') {
                fprintf(stderr, "--zapper-port: 0, 1 or 2\n"); return 2;
            }
            zapper_port = port[0] - '0';
        }
        else if (!strcmp(argv[i], "--zapper-input") && i + 1 < argc) zapper_input = argv[++i], headless = true;
        else if (!strcmp(argv[i], "--region") && i + 1 < argc) {
            const char *choice = argv[++i];
            if (!strcmp(choice, "ntsc")) region = CYC_REGION_NTSC;
            else if (!strcmp(choice, "pal")) region = CYC_REGION_PAL;
            else { fprintf(stderr, "--region: ntsc or pal\n"); return 2; }
        }
        else if (!strcmp(argv[i], "--extra-scanlines") && i + 1 < argc) {
            char *end;
            long value = strtol(argv[++i], &end, 10);
            if (!argv[i][0] || *end || value < 0 || value > 262) {
                fprintf(stderr, "--extra-scanlines: 0..262\n"); return 2;
            }
            extra_scanlines = (int)value;
        }
#endif
        else if (!strcmp(argv[i], "--acccoin")) acccoin = headless = true;
        else if (!strcmp(argv[i], "--hash-out") && i + 1 < argc) hash_out = argv[++i], headless = true;
        else if (!strcmp(argv[i], "--trace-frame") && i + 1 < argc) trace_frame = atol(argv[++i]), headless = true;
        else if (!strcmp(argv[i], "--trace-out") && i + 1 < argc) trace_out = argv[++i], headless = true;
        else if (!strcmp(argv[i], "--screenshot") && i + 1 < argc) screenshot = argv[++i], headless = true;
        else if (!strcmp(argv[i], "--shot-every") && i + 1 < argc) shot_every = atol(argv[++i]), headless = true;
        else if (!strcmp(argv[i], "--state-frame") && i + 1 < argc) state_frame = atol(argv[++i]), headless = true;
        else if (!strcmp(argv[i], "--state-out") && i + 1 < argc) state_out = argv[++i], headless = true;
        else if (!strcmp(argv[i], "--wav-out") && i + 1 < argc) wav_out = argv[++i], headless = true;
        else if (!strcmp(argv[i], "--console") && i + 1 < argc) {
            const char *v = argv[++i];
            if (!strcmp(v, "nes")) console = CYC_CONSOLE_NES;
            else if (!strcmp(v, "famicom")) console = CYC_CONSOLE_FAMICOM;
            else if (!strcmp(v, "default")) console = CYC_CONSOLE_DEFAULT;
            else { fprintf(stderr, "--console: nes, famicom or default\n"); return 2; }
            console_given = true;
        }
        else if (!strcmp(argv[i], "--mem-frame") && i + 1 < argc) mem_frame = atol(argv[++i]), headless = true;
        else if (!strcmp(argv[i], "--mem-out") && i + 1 < argc) mem_out = argv[++i], headless = true;
#ifndef CYC_ORACLE
        else if (!strcmp(argv[i], "--interp-only")) cyc_run_native = false;
        else if (!strcmp(argv[i], "--ring-out") && i + 1 < argc) {
#if NESRECOMP_DEBUG_RINGS
            ring_out = argv[++i], headless = true;
#else
            fprintf(stderr, "--ring-out: this is a player build without the event ring; use a development build\n");
            return 2;
#endif
        }
        else if (!strcmp(argv[i], "--frame-log") && i + 1 < argc) frame_log = argv[++i], headless = true;
        else if (!strcmp(argv[i], "--frame-log-at") && i + 1 < argc) {
            const char *v = argv[++i];
            if (!strcmp(v, "mesen")) frame_log_mesen = true;
            else if (strcmp(v, "vblank")) { fprintf(stderr, "--frame-log-at: vblank or mesen\n"); return 2; }
        }
        else if ((!strcmp(argv[i], "--ring-frames") || !strcmp(argv[i], "--frame-log-frames")) && i + 1 < argc) {
            bool ring = argv[i][2] == 'r';
            if (!parse_range(argv[++i], ring ? &ring_first : &log_first, ring ? &ring_last : &log_last)) {
                fprintf(stderr, "%s: expected FIRST:LAST\n", argv[i - 1]);
                return 2;
            }
        }
        else if (!strcmp(argv[i], "--fds-bios") && i + 1 < argc) fds_bios = argv[++i];
        else if (!strcmp(argv[i], "--fds-boot-disk") && i + 1 < argc) {
            const char *v = argv[++i];
            fds_opt.boot_side = !strcmp(v, "none") ? -1 : parse_side(v);
            if (fds_opt.boot_side < 0 && strcmp(v, "none")) { fprintf(stderr, "--fds-boot-disk: none or a side\n"); return 2; }
        }
        else if (!strcmp(argv[i], "--fds-event") && i + 1 < argc) {
            if (!parse_disk_event_arg(argv[++i])) {
                fprintf(stderr, "--fds-event: FRAME:eject, FRAME:insert[=SIDE] or FRAME:select=SIDE\n");
                return 2;
            }
        }
        else if (!strcmp(argv[i], "--fds-profile") && i + 1 < argc) {
            const char *v = argv[++i];
            if (!strcmp(v, "mesen")) fds_opt.profile = CYC_FDS_PROFILE_MESEN;
            else if (!strcmp(v, "mesen2")) fds_opt.profile = CYC_FDS_PROFILE_MESEN2;
            else if (!strcmp(v, "hardware")) fds_opt.profile = CYC_FDS_PROFILE_HARDWARE;
            else { fprintf(stderr, "--fds-profile: mesen, mesen2 or hardware\n"); return 2; }
        }
        else if (!strcmp(argv[i], "--fds-crc") && i + 1 < argc) {
            const char *v = argv[++i];
            if (!strcmp(v, "computed")) fds_opt.stream_crc = CYC_FDS_CRC_COMPUTED;
            else if (!strcmp(v, "mesen")) fds_opt.stream_crc = CYC_FDS_CRC_MESEN;
            else { fprintf(stderr, "--fds-crc: computed or mesen\n"); return 2; }
        }
        else if (!strcmp(argv[i], "--fds-crc-check")) fds_opt.crc_check = true;
        else if (!strcmp(argv[i], "--fds-write-protect")) fds_opt.write_protect = true;
        else if (!strcmp(argv[i], "--fds-write-at") && i + 1 < argc) {
            const char *v = argv[++i];
            if (!strcmp(v, "head")) fds_opt.write_at = CYC_FDS_WRITE_HEAD;
            else if (!strcmp(v, "mesen")) fds_opt.write_at = CYC_FDS_WRITE_MESEN;
            else { fprintf(stderr, "--fds-write-at: head or mesen\n"); return 2; }
        }
        else if (!strcmp(argv[i], "--fds-import-ips") && i + 1 < argc) fds_import_ips = argv[++i];
        else if (!strcmp(argv[i], "--fds-export-ips") && i + 1 < argc) fds_export_ips = argv[++i];
        else if (!strcmp(argv[i], "--no-save")) no_save = true;
        else if (!strcmp(argv[i], "--fds-hle") && i + 1 < argc) fds_hle_arg = argv[++i];
        else if (!strcmp(argv[i], "--realtime")) realtime = headless = true;
        else if (!strcmp(argv[i], "--present-out") && i + 1 < argc) present_out = argv[++i];
        else if (!strcmp(argv[i], "--present-every") && i + 1 < argc) present_every = atol(argv[++i]);
        else if (!strcmp(argv[i], "--present-size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &present_w, &present_h) != 2 || present_w <= 0 || present_h <= 0) {
                fprintf(stderr, "--present-size: WxH\n");
                return 2;
            }
        }
        else if (!strcmp(argv[i], "--replay-video") && i + 1 < argc) {
            char tail;
            if (sscanf(argv[++i], "%d,%d,%d,%d%c", &replay_video[0], &replay_video[1],
                       &replay_video[2], &replay_video[3], &tail) != 4 || replay_video[0] < 0) {
                fprintf(stderr, "--replay-video: MODE,WIDTH,DRAWABLE_W,DRAWABLE_H\n"); return 2;
            }
        }
        else if (!strcmp(argv[i], "--replay-view") && i + 1 < argc) {
            char tail;
            if (sscanf(argv[++i], "%d%c", &replay_view, &tail) != 1 || replay_view < 0) {
                fprintf(stderr, "--replay-view: nonnegative view mode\n"); return 2;
            }
        }
        else if (!strcmp(argv[i], "--save-state") && i + 1 < argc) {
            if (!add_state_save(argv[++i])) { fprintf(stderr, "--save-state: FRAME:FILE\n"); return 2; }
            headless = true;
        }
        else if (!strcmp(argv[i], "--load-state") && i + 1 < argc) load_state = argv[++i], headless = true;
        else if (!strcmp(argv[i], "--replay-exact")) replay_exact = true, headless = true;
        else if (!strcmp(argv[i], "--mods-root") && i + 1 < argc) {
            mods_root = argv[++i];
#if defined(CYC_WITH_SDL)
            cyc_sdl_option("--mods-root",mods_root);
#endif
        }
        else if (!strcmp(argv[i], "--tcp") && i + 1 < argc) {
#if NESRECOMP_DEBUG_TCP && defined(CYC_WITH_SDL)
            cyc_sdl_option(argv[i], argv[i + 1]);
            ++i;
#else
            fprintf(stderr, "--tcp: this build has no TCP debug server; use a development build\n");
            return 2;
#endif
        }
        else if ((!strcmp(argv[i], "--virtual-pad") || !strcmp(argv[i], "--exit-after") ||
                  !strcmp(argv[i], "--config")) && i + 1 < argc) {
#if defined(CYC_WITH_SDL)
            cyc_sdl_option(argv[i], argv[i + 1]);
#endif
            ++i;
        }
        else if (!strcmp(argv[i], "--hidden") || !strcmp(argv[i], "--uncapped") || !strcmp(argv[i], "--pause-unfocused") || !strcmp(argv[i], "--paused")) {
#if defined(CYC_WITH_SDL)
            cyc_sdl_option(argv[i], "");
#endif
        }
        else if (!strcmp(argv[i], "--miss-log") && i + 1 < argc) miss_log = argv[++i], headless = true;
        /* the same log from a played session in the window (written when the window closes) */
        else if (!strcmp(argv[i], "--play-miss-log") && i + 1 < argc) play_miss_log = argv[++i];
        else if (!strcmp(argv[i], "--capture-log") && i + 1 < argc) capture_log = argv[++i], headless = true;
        else if (!strcmp(argv[i], "--ram-view-list") && i + 1 < argc) view_list = argv[++i], headless = true;
#endif
        else if (argv[i][0] != '-' && !rom_path) rom_path = argv[i];
        /* The launcher's two utilities, reachable without the window so they
         * can be scripted and checked. <rom> selects the image they describe. */
        else if (!strcmp(argv[i], "--desktop-shortcut")) shortcut_action = 1;
        else if (!strcmp(argv[i], "--steam-shortcut")) shortcut_action = 2;
#ifndef CYC_ORACLE
        else if (cyc_session_take_option(argc, argv, &i, &bad_option)) {
            if (bad_option) { fprintf(stderr, "%s needs a value\n", argv[i]); return 2; }
        }
#endif
        else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
#ifndef CYC_ORACLE
    s_saves_enabled = !no_save;
    if (!rom_path) rom_path = cyc_native_fds_image_path;   /* game.toml [fds] image */
#if defined(CYC_LAUNCHER_SHORTCUTS)
    if (shortcut_action) {
        /* The launcher buttons, without the window: what <rom> describes. */
        const char *label = cyc_native_display_name ? cyc_native_display_name : "Legend Of Zelda NES";
        char args[1024], err[256];
        snprintf(args, sizeof args, "\"%s\"", rom_path ? rom_path : "");
        err[0] = 0;
        const int ok = shortcut_action == 2
            ? launcher_steam_shortcut(NULL, args, label, NULL, err, sizeof err)
            : launcher_desktop_shortcut(NULL, args, label, err, sizeof err);
        if (!ok) { fprintf(stderr, "%s\n", err[0] ? err : "failed"); return 2; }
        printf("%s\n", shortcut_action == 2 ? "steam shortcut added (restart Steam to see it)"
                                            : "desktop shortcut created");
        return 0;
    }
#else
    if (shortcut_action) {
        fprintf(stderr, "This launcher build does not provide shortcut creation.\n");
        return 2;
    }
#endif
    if (headless && mods_root) {
        char err[512];
        if (!cyc_session_mods_init(mods_root, err, sizeof(err))) {
            cyc_diagnostics_error("%s\n", err); return 2;
        }
    }
#ifdef NESRECOMP_NET
    const char *offline_save_file=save_file,*offline_datach_save=datach_save;
    bool online_from_lobby=false;
#ifdef NES_HOST_HAS_RECOMP_UI
    int lobby_round=1;
    bool lobby_offline=false;
    const char *lobby_window=getenv("NES_LOBBY_SELFTEST_WINDOW");
    bool lobby_selftest=nes_host_lobby_selftest_role()&&(headless||(lobby_window&&!strcmp(lobby_window,"1")));
#endif
    const bool run_native = cyc_run_native;      /* --interp-only */
session_restart:
    /* The previous image may have forced the interpreter. */
    cyc_run_native = run_native;
    save_file=offline_save_file;datach_save=offline_datach_save;
#endif
#if defined(CYC_WITH_SDL)
    /* The window: its settings, and recomp-ui's launcher where the build has it. */
    if (!headless) {
        int launch = cyc_sdl_prelaunch(&rom_path, fds_bios, &saved_hle, &saved_bios);
        if (launch) return launch == 1 ? 0 : 2;
    }
#endif
#endif
    if (!rom_path) {
        fprintf(stderr, "usage: %s <rom.nes | disk.fds> [--interp-only] [--align N] [--scale N]\n"
                        "       [--save-file FILE] (raw battery RAM/EEPROM, loaded and atomically saved)\n"
                        "       [--datach-save-file FILE] (shared internal EEPROM)\n"
                        "       [--barcode DIGITS --barcode-frame N --barcode-module-cycles N]\n"
                        "       headless: [--frames N] [--acccoin] [--hash-out FILE]\n"
                        "       [--spam PAGE ROW] [--spam-seed N] [--spam-no-dpad] [--input FILE]\n"
                        "       [--trace-frame N --trace-out FILE] [--state-frame N --state-out FILE]\n"
                        "       [--miss-log FILE] [--capture-log FILE] [--ram-view-list FILE]\n"
                        "       [--screenshot FILE [--shot-every N]] [--wav-out FILE]\n"
                        "       [--console nes|famicom|default]\n"
                        "       [--frame-log FILE [--frame-log-frames A:B]] [--ring-out FILE [--ring-frames A:B]]\n"
                        "       FDS: [--fds-bios FILE] [--fds-boot-disk none|SIDE] [--fds-event F:ACTION]\n"
                        "            [--fds-profile mesen|mesen2|hardware] [--fds-crc computed|mesen]\n"
                        "            [--fds-crc-check] [--fds-write-protect] [--fds-write-at head|mesen]\n"
                        "            [--save-file FILE | --no-save] [--fds-import-ips FILE] [--fds-export-ips FILE]\n"
                        "            [--fds-hle auto-swap,fast-load|all|off] [--realtime]\n"
                        "       [--save-state F:FILE] [--load-state FILE] [--mods-root DIR]\n"
                        "       [--region ntsc|pal] (game default, or NES 2.0 header)\n"
                        "       [--extra-scanlines N] MMC1/UxROM/MMC3 CPU budget enhancement, 0..262 (0: stock)\n"
                        "       [--zapper-port N] [--zapper-input FILE] FRAME X Y TRIGGER schedule\n"
                        "       window: [--pause-unfocused] [--config FILE]\n"
#if NESRECOMP_DEBUG_TCP && defined(CYC_WITH_SDL)
                        "               [--tcp PORT]\n"
#endif
                        "       [--present-out FILE [--present-every N] [--present-size WxH]]\n",
                argv[0]);
#ifndef CYC_ORACLE
        cyc_session_print_options(stderr);
#endif
        return 2;
    }
    size_t size;
#ifndef CYC_ORACLE
    cyc_diagnostics_note("reading selected ROM");
#endif
    uint8_t *image = read_file(rom_path, &size);
#ifdef CYC_EMBEDDED_ROM_PATCH
    image = embedded_rom_patch(image, &size);
#endif
    NesCartInfo cart_info;
    NesFdsImage fds_image;
    const char *ext = strrchr(rom_path, '.');
    bool qd = ext && (!strcmp(ext, ".qd") || !strcmp(ext, ".QD"));
    bool fds = image && !nes_cart_image(image, size, &cart_info) &&
               nes_fds_image(image, size, qd ? NES_FDS_QD : NES_FDS_NONE, &fds_image);
    if (fds) {
#ifdef CYC_ORACLE
        fprintf(stderr, "%s is a Famicom Disk System image; the TriCNES oracle has no RAM Adapter "
                        "(the FDS oracle is nesref)\n", rom_path);
        return 2;
#else
        if (acccoin || spam_page >= 0) { fprintf(stderr, "--acccoin/--spam need a cartridge\n"); return 2; }
        /* A window uses the player's pick (config.ini) or --fds-bios, never a
         * build-machine path; headless runs also take game.toml's. */
        CycFdsBiosLookup lookup = { fds_bios, saved_bios, headless ? cyc_native_fds_bios_path : NULL,
                                    cyc_native_fds_bios_crc32 };
        CycFdsBiosResult found;
        if (cyc_fds_bios_locate(&lookup, true, &found) != CYC_FDS_BIOS_OK) {
            char msg[1600];
            /* Where the player puts it right: the window's config.ini
             * [FDS] Bios (what the launcher's Select BIOS... saves). */
            const char *fix = headless
                ? "give --fds-bios FILE, or build with game.toml [fds] bios (the window reads "
                  "[FDS] Bios in its config.ini; headless runs do not)"
                : "choose it with Select BIOS... in the launcher, or set [FDS] Bios = <file> in "
                  "config.ini beside the program";
            if (fds_bios) fix = "give --fds-bios the RAM Adapter BIOS";
            if (found.status == CYC_FDS_BIOS_WRONG)
                snprintf(msg, sizeof(msg),
                         "%s (%s) is not the FDS BIOS: %zu bytes, CRC32 %08X; expected %u "
                         "bytes, CRC32 %08X.\nTo use the right file, %s.",
                         found.path, found.source, found.size, (unsigned)found.crc,
                         (unsigned)found.want_size, (unsigned)found.want_crc, fix);
            else if (found.source)
                snprintf(msg, sizeof(msg), "Cannot read the FDS BIOS %s (--fds-bios).", found.path);
            else
                snprintf(msg, sizeof(msg),
                         "%s needs the Famicom Disk System BIOS, and none is selected.\n"
                         "To provide it, %s.", rom_path, fix);
            fprintf(stderr, "%s\n", msg);
#if defined(CYC_WITH_SDL)
            if (!headless) cyc_sdl_error_box("FDS BIOS required", msg);
#endif
            return 2;
        }
        uint8_t *bios = found.data;
        size_t bios_size = found.size;
        const char *bios_path = found.path;
        uint32_t crc = found.crc;
        fds_opt.qd = qd;
        if (!cyc_load_fds(bios, bios_size, image, size, &fds_opt)) {
            fprintf(stderr, "cannot load disk image %s\n", rom_path);
            return 2;
        }
        free(bios);
        /* The disk save: explicit, or the windowed default; never the image. */
        const char *disk_save = save_file;
#if defined(CYC_WITH_SDL)
        if (!disk_save && !headless && !no_save) disk_save = fds_default_save_path(rom_path);
#endif
        if (no_save) disk_save = NULL;
        const char *mine[] = { disk_save, fds_export_ips, fds_import_ips };
        for (size_t k = 0; k < 3; ++k)
            if (mine[k] && !save_paths_distinct(mine[k], rom_path)) {
                fprintf(stderr, "%s is the disk image; saves never write the image\n", mine[k]);
                return 2;
            }
        if (disk_save && fds_export_ips && !save_paths_distinct(disk_save, fds_export_ips)) {
            fprintf(stderr, "the disk save and --fds-export-ips must be different files\n");
            return 2;
        }
        if (!fds_save_open(disk_save, fds_import_ips, fds_export_ips, image, size, &fds_opt)) return 2;
        save_file = NULL;              /* the FDS has no cartridge NVRAM */
        nes_fds_cart_info(&cart_info);
        /* The HLE plan: requests from game.toml, the environment and the
         * command line, capability facts from the BIOS and the disk. */
        const char *bad = NULL;
        if (!nes_fds_hle_parse(cyc_native_fds_hle, &hle_req.config, &bad)) {
            fprintf(stderr, "game.toml [fds] hle: unknown word at '%s'\n", bad);
            return 2;
        }
        if (!nes_fds_hle_parse(getenv("NESRECOMP_FDS_HLE"), &hle_req.env, &bad)) {
            fprintf(stderr, "NESRECOMP_FDS_HLE: unknown word at '%s' (auto-swap, fast-load, all, off)\n", bad);
            return 2;
        }
        if (!nes_fds_hle_parse(fds_hle_arg, &hle_req.cli, &bad)) {
            fprintf(stderr, "--fds-hle: unknown word at '%s' (auto-swap, fast-load, all, off)\n", bad);
            return 2;
        }
        hle_req.user = saved_hle;              /* the window's config.ini [FDS]; headless: none */
        hle_req.live = NES_FDS_HLE_ASK_NONE;
        NesFdsHleAnchor anchor = hle_anchor(bios_path, crc);
        hle_core.id_check = anchor.id_check;
        hle_core.id_pointer = anchor.id_pointer;
        /* The anchor's fetch and operand read must be compiled as observed
         * bus cycles for native intervals to run around them. */
        {
            unsigned seen = 0;
            for (unsigned i = 0; i < cyc_native_observed_read_count; ++i)
                seen += cyc_native_observed_reads[i] == anchor.id_check ||
                        cyc_native_observed_reads[i] == (uint16_t)(anchor.id_check + 1);
            hle_core.id_check_observed = anchor.id_check && seen == 2;
        }
        hle_req.is_fds = true;
        hle_req.have_anchor = anchor.id_check != 0;
        hle_req.sides = cyc_fds_side_count();
        for (unsigned s = 0; s < hle_req.sides; ++s) {
            uint32_t len;
            uint8_t block1[56];
            const uint8_t *stream = cyc_fds_side_stream(s, &len);
            hle_req.sides_with_id += stream && nes_fds_hle_block1(stream, len, block1);
        }
        hle_apply(true);
        printf("fds: %s, %u side%s, BIOS %s (CRC32 %08X), drive %s\n", rom_path, cyc_fds_side_count(),
               cyc_fds_side_count() == 1 ? "" : "s", bios_path, crc,
               cyc_fds_side() < 0 ? "empty" : "loaded");
#endif
    } else if (!image || !nes_cart_image(image, size, &cart_info) || !cyc_load_ines(image, size)) {
#ifndef CYC_ORACLE
        cyc_diagnostics_error("cannot load selected ROM (invalid or unsupported cartridge)\n");
#if defined(CYC_WITH_SDL)
        if (!headless) cyc_sdl_error_box("Cannot start game", "Cannot read the selected ROM, or its cartridge format is unsupported. Select the original ROM again in the launcher.");
#endif
#else
        fprintf(stderr, "cannot load %s (invalid or unsupported cartridge)\n", rom_path);
#endif
        return 2;
    }
#ifndef CYC_ORACLE
#ifdef CYC_MULTI_PROGRAM
    /* A multi-image build runs the program compiled from the loaded image,
     * with that image's region (cyc_recomp.h CycNativeProgram). */
    if (!fds && cyc_native_program_select(cyc_prg_hash()))
        cyc_diagnostics_note("image %s: running its own compiled program", cyc_native_program->image);
#endif
    int identity_region = region;
#if defined(CYC_MULTI_PROGRAM)
    if (identity_region < 0) identity_region = cyc_native_program->region;
#elif defined(CYC_GAME_REGION)
    if (identity_region < 0) identity_region = CYC_GAME_REGION;
#endif
    if (identity_region < 0) identity_region = cyc_cart_region();
    /* Keep the native cartridge metadata check for the compiled PRG.
     * The title can declare other PRG identities for interpreter execution. */
    const bool image_accepted = cyc_native_program_name &&
        cyc_prg_hash() != cyc_native_prg_hash &&
        cyc_game_image_accepted(cyc_prg_hash());
    if (!image_accepted && cyc_native_program_name && !nes_cart_identity_compatible_region(&cart_info, cyc_native_cart_hash,
                                                                     identity_region == CYC_REGION_PAL)) {
        cyc_diagnostics_error("Cartridge metadata differs from the compiled program; regenerate native code\n");
#if defined(CYC_WITH_SDL)
        if (!headless) cyc_sdl_error_box("Cannot start game", "The ROM cartridge metadata differs from this build. Select the matching original ROM in the launcher.");
#endif
        return 2;
    }
    if (!image_accepted && cyc_native_program_name && cyc_prg_hash() != cyc_native_prg_hash) {
#ifdef CYC_INTERP_ON_ROM_MISMATCH
        /* Opt-in (projects whose ROM changes between builds, e.g. a translation edited and rebuilt without
         * recompiling): same cartridge metadata, different program data. The native code was generated from one
         * exact PRG image and must not run, but the cycle-accurate interpreter can run any of them. */
        fprintf(stderr, "PRG ROM does not match the ROM '%s' was recompiled from (hash %08X, expected %08X): "
                        "running on the interpreter only\n",
                cyc_native_program_name, cyc_prg_hash(), cyc_native_prg_hash);
        cyc_run_native = false;   /* (F2 of the developer build can still turn it back on) */
        cyc_path_report_fallback("program data %08X (compiled %08X): the whole run is interpreted",
                                 cyc_prg_hash(), cyc_native_prg_hash);
#else
        cyc_diagnostics_error("PRG ROM does not match the ROM '%s' was recompiled from (hash %08X, expected %08X)\n",
                cyc_native_program_name, cyc_prg_hash(), cyc_native_prg_hash);
#if defined(CYC_WITH_SDL)
        if (!headless) cyc_sdl_error_box("Cannot start game", "The selected ROM's program data differs from this build. Select the matching original ROM in the launcher.");
#endif
        return 2;
#endif
    }
    /* An accepted image that is not the compiled one may not be reproduced by
     * the compiled blocks: the compiler bakes the ROM bytes it can prove (see
     * the "folds the ROM bytes at its address to constants" note in
     * cyc_recomp.h), so folded data reads differ even when the instruction
     * bytes agree - measured as a per-cycle trace divergence with identical
     * memory and registers. The cycle-accurate interpreter is exact for any
     * image, so such an image runs on it instead. */
    if (image_accepted && cyc_prg_hash() != cyc_native_prg_hash && cyc_run_native) {
        cyc_run_native = false;
        cyc_diagnostics_note("image %08X accepted; not the compiled image, running the cycle interpreter", cyc_prg_hash());
        fprintf(stderr, "accepted image %08X is not the image this build compiled; running on the cycle-accurate interpreter\n",
                cyc_prg_hash());
        cyc_path_report_fallback("alternate image %08X (compiled %08X): the whole run is interpreted",
                                 cyc_prg_hash(), cyc_native_prg_hash);
    }
#endif
    /* Windowed cartridges use the same save convention as disk games.
     * Headless runs persist only with an explicitly supplied file. */
#ifndef CYC_ORACLE
    char cartridge_save_path[1024];
    if (!fds && !headless && !no_save && !save_file && cyc_nvram_size(0)) {
        if (!default_save_path(rom_path, "sav", cartridge_save_path, sizeof(cartridge_save_path))) {
            fprintf(stderr, "cannot create cartridge save path\n");
            return 2;
        }
        save_file = cartridge_save_path;
    }
    if (no_save) save_file = datach_save = NULL;
#endif
#ifdef NESRECOMP_NET
    NesNetplayConfig netcfg;
#ifdef NES_HOST_HAS_RECOMP_UI
    if(lobby_selftest && !lobby_offline) {
        if(!nes_host_lobby_init(cyc_native_display_name,rom_path)||nes_host_lobby_selftest_room(lobby_round,&netcfg)!=0)return 2;
        nes_netplay_set_pending_config(&netcfg);
    }
#endif
    online_from_lobby=nes_netplay_pending()!=0;cyc_net_prepare(&netcfg);
    bool test_route=false;
#ifdef NESRECOMP_NET_TEST_BOOT
    /* Fixture builds may sample the existing SDL route as local input;
     * published rows still pass through the normal network admission path. */
    const char *test_fixture=getenv("NES_NET_TEST_BOOT");
    test_route=!headless&&test_fixture&&*test_fixture;
#endif
    if(netcfg.enabled&&(fds||acccoin||spam_page>=0||(input_file&&!test_route)||load_state||zapper_input||barcode||disk_event_count||zapper_port>0)) {
        fprintf(stderr,"[cycle netplay] input scripts, load states, disk games and light guns are unavailable online\n");return 2;
    }
    /* The guest never reads or writes its personal save. Cartridge storage
     * arrives from the host before any CPU instruction executes. */
    if(cyc_net_guest())save_file=datach_save=NULL;
#endif
    if (!save_paths_distinct(save_file,rom_path) || !save_paths_distinct(datach_save,rom_path)) {
        fprintf(stderr,"save files must be different from the ROM image\n"); return 2;
    }
    if (!save_paths_distinct(save_file,datach_save)) {
        fprintf(stderr,"cartridge and Datach saves must use different files\n"); return 2;
    }
    if (!save_load(save_file,0) || !save_load(datach_save,1)) return 2;
    if (barcode && (barcode_frame<0 || !cyc_scan_barcode(barcode,barcode_speed))) {
        fprintf(stderr,"barcode requires Datach, 8/12/13 digits with valid checksum, and a positive module duration\n"); return 2;
    }
#ifndef CYC_ORACLE
    /* Activate mods after the selected cartridge passes the host identity
     * checks. A headless run only initializes a catalog with --mods-root. */
    {
        char err[512];
        /* The match's configuration was taken from the lobby (or the
         * environment) by cyc_net_prepare above; nes_netplay_pending() is
         * already cleared here, so the prepared config is what says online. */
        bool net_online = false;
#ifdef NESRECOMP_NET
        net_online = netcfg.enabled != 0;
#endif
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
        bool (*committed)(char *, size_t) = insert_pack_cartridge;
#else
        bool (*committed)(char *, size_t) = NULL;
#endif
        if (!cyc_session_mods_start(rom_path, net_online, committed, err, sizeof(err))) {
            cyc_diagnostics_error("%s\n", err);
#if defined(CYC_WITH_SDL)
            if (!headless) cyc_sdl_error_box("Mods", err);
#endif
            return 2;
        }
    }
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
    if (s_pack_cartridge) {
        const NESModHdPack *pack = nes_mod_hd_pack();
        nes_cart_image(pack->patched_image, pack->image_size, &cart_info);
        /* A cartridge of its own keeps its battery save beside the original's. */
        bool own_save = !headless && !no_save && (!save_file || save_file == cartridge_save_path);
#ifdef NESRECOMP_NET
        if (cyc_net_guest()) own_save = false;
#endif
        if (own_save) {
            save_file = cyc_nvram_size(0) ? cartridge_save_path : NULL;
            if (save_file && !default_save_path(rom_path, "hd.sav", cartridge_save_path, sizeof(cartridge_save_path))) {
                fprintf(stderr, "cannot create cartridge save path\n");
                return 2;
            }
        }
        if (!save_paths_distinct(save_file, rom_path)) {
            fprintf(stderr, "save files must be different from the ROM image\n"); return 2;
        }
        if (!save_load(save_file, 0)) return 2;
    }
#endif
    if (!console_given) console = (CycConsole)cyc_native_console;   /* game.toml [game] console */
#else
    (void)console_given;
#endif
    cyc_set_console(console);
#ifndef CYC_ORACLE
#if defined(CYC_MULTI_PROGRAM)
    if (region < 0) region = cyc_native_program->region;
#elif defined(CYC_GAME_REGION)
    if (region < 0) region = CYC_GAME_REGION;
#endif
    if (region < 0) region = cyc_cart_region();
    if (!cyc_set_region((CycRegion)region)) {
        fprintf(stderr, "PAL timing is not supported for FDS\n"); return 2;
    }
    if (align < 0 || align > (region == CYC_REGION_PAL ? 4 : 3)) {
        fprintf(stderr, "--align: 0..%d for this region\n", region == CYC_REGION_PAL ? 4 : 3); return 2;
    }
#endif
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
    if (!cyc_hdpack_mod_prepare()) return 2;
#endif
#ifndef CYC_ORACLE
    printf("ppu: implementation=%s (build-fixed)\n", cyc_ppu_implementation());
#endif
    cyc_power_on((uint8_t)align);
#ifdef CYC_GAME_ZAPPER_PORT
    cyc_zapper_attach(CYC_GAME_ZAPPER_PORT);
#endif
#ifndef CYC_ORACLE
    if (zapper_port >= 0) cyc_zapper_attach((unsigned)zapper_port);
    cyc_diagnostics_note("machine powered on mapper=%u native_prg_hash=%08X actual_prg_hash=%08X", cart_info.mapper, cyc_native_prg_hash, cyc_prg_hash());
    cyc_run_power_on();
    fds_save_powered_on();
    cyc_state_set_host(&HOST_STATE);
    if (present_w > 0) cyc_video_window_resized(present_w, present_h);
#ifdef CYC_SLOWDOWN_LINES
    cyc_session_override_budget(extra_scanlines);
#endif
    if (!cyc_session_start()) return 2;
    if (extra_scanlines >= 0 && !cyc_set_extra_scanlines((unsigned)extra_scanlines)) {
        fprintf(stderr, "--extra-scanlines requires an MMC1, UxROM or MMC3 cartridge\n"); return 2;
    }
#ifdef NESRECOMP_NET
    if(cyc_net_start(&netcfg,rom_path)!=0) {
        char why[96];snprintf(why,sizeof why,"%s",nes_netplay_last_error());
        fprintf(stderr,"[cycle netplay] start refused: %s\n",why);cyc_net_shutdown();
#ifdef NES_HOST_HAS_RECOMP_UI
        if(lobby_selftest&&!lobby_offline) {
            nes_host_lobby_returned(NULL,why);nes_host_lobby_selftest_report(lobby_round);
            nes_host_lobby_shutdown();return 2;
        }
        if(online_from_lobby&&!headless) {
            extern bool cyc_sdl_force_launcher;void cyc_ui_net_returned(const char *reason);
            cyc_ui_net_returned(why);cyc_sdl_force_launcher=true;free(image);goto session_restart;
        }
#endif
        return 2;
    }
#endif
    cyc_diagnostics_note("initializing game presentation");
    if (replay_view >= 0) {
        const CycHostExtras *x = cyc_session_extras();
        if (!replay_exact || !x || !x->set_view_mode || !x->set_view_mode(x->ctx, replay_view)) {
            fprintf(stderr, "--replay-view: unavailable view mode\n"); return 2;
        }
    }
    if (replay_video[0] >= 0 && (!replay_exact ||
        !cyc_video_restore(replay_video[0], replay_video[1], replay_video[2], replay_video[3]))) {
        fprintf(stderr, "--replay-video: invalid geometry\n"); return 2;
    }
    cyc_diagnostics_note("game presentation ready");
    /* Providers are settled (netplay chose its profile above): report them
     * before frame 0, in the session log of every build. */
    cyc_path_report_print(stdout, "startup");

#endif

#if defined(CYC_WITH_SDL) && !defined(CYC_ORACLE)
    if (!headless) {
        if (input_file) {
            if (!load_input(input_file)) return 2;
            window_scripted_input = true;
        }
        cyc_sdl_present_out(present_out, present_every);
        cyc_sdl_image_path(rom_path);
        if (play_miss_log) {
            cyc_run_miss = (uint32_t *)calloc(cyc_run_miss_slots(), sizeof(uint32_t));
            cyc_run_ram_miss = (uint32_t *)calloc(0x10000, sizeof(uint32_t));
            cyc_run_ram_opcodes = (uint8_t *)calloc((size_t)0x10000 * 32, 1);
        }
        int result=cyc_sdl_main(cyc_native_display_name ? cyc_native_display_name
                                : cyc_native_program_name ? cyc_native_program_name : rom_path, scale);
        if (play_miss_log && cyc_run_miss) write_miss_log(play_miss_log);
        bool disk_ok=fds_save_flush(CYC_FDS_SAVE_EXIT);
        bool saves_ok=save_write(save_file,0)&&save_write(datach_save,1)&&disk_ok;
#ifdef NESRECOMP_NET
        char net_error[96];snprintf(net_error,sizeof net_error,"%s",nes_netplay_last_error());
        cyc_net_shutdown();
#ifdef NES_HOST_HAS_RECOMP_UI
        if(saves_ok&&result==3&&online_from_lobby&&lobby_selftest&&!lobby_offline) {
            nes_host_lobby_returned(NULL,net_error);nes_host_lobby_selftest_report(lobby_round);
            if(net_error[0]){nes_host_lobby_shutdown();return 2;}
            const char *rounds=getenv("NES_LOBBY_SELFTEST_ROUNDS");int count=rounds?atoi(rounds):1;
            if(lobby_round++<count){free(image);goto session_restart;}
            nes_host_lobby_shutdown();
            const char *offline=getenv("NES_LOBBY_SELFTEST_THEN_OFFLINE");
            if(offline&&*offline&&*offline!='0') {
                lobby_offline=true;free(image);goto session_restart;
            }
            return 0;
        }
        if(saves_ok&&result==3&&online_from_lobby) {
            extern bool cyc_sdl_force_launcher;void cyc_ui_net_returned(const char *why);
            cyc_ui_net_returned(net_error);cyc_sdl_force_launcher=true;free(image);goto session_restart;
        }
#endif
        if(result==3)result=net_error[0]?2:0;
#endif
        return saves_ok?result:2;
    }
#else
    (void)scale;
    (void)headless;
#endif

    FILE *hash_f = NULL, *trace_f = NULL;
    if (hash_out) {
        hash_f = fopen(hash_out, "w");
        cyc_trace_enabled = true;
    }
    if (trace_out && trace_frame >= 0) {
        trace_f = fopen(trace_out, "w");
        cyc_trace_enabled = true;
    }
#ifndef CYC_ORACLE
    if (capture_log) cyc_ramview_capture_start();
    if (miss_log) {
        cyc_run_miss = (uint32_t *)calloc(cyc_run_miss_slots(), sizeof(uint32_t));
        cyc_run_ram_miss = (uint32_t *)calloc(0x10000, sizeof(uint32_t));
        cyc_run_ram_opcodes = (uint8_t *)calloc((size_t)0x10000 * 32, 1);
    }
    FILE *frame_log_f = NULL;
    if (frame_log) {
        if (!(frame_log_f = fopen(frame_log, "wb"))) { fprintf(stderr, "cannot write %s\n", frame_log); return 2; }
        uint32_t version = 2;
        fwrite("CYCFRAME", 1, 8, frame_log_f);
        fwrite(&version, 4, 1, frame_log_f);
        if (frame_log_mesen) {
            observe_log = frame_log_f;
            observe_first = log_first;
            observe_last = log_last;
            hw_observe_line = 240;
            cyc_run_observer = observe_frame_log;
        }
    }
#endif
    unsigned WAV_RATE = 48000;
#ifndef CYC_ORACLE
    WAV_RATE = cyc_session_audio_rate(WAV_RATE);
#endif
#ifdef NESRECOMP_NET
    if(cyc_net_boot()!=0){
#ifdef NES_HOST_HAS_RECOMP_UI
        char why[96];snprintf(why,sizeof why,"%s",nes_netplay_last_error());
#endif
        cyc_net_shutdown();
#ifdef NES_HOST_HAS_RECOMP_UI
        if(lobby_selftest&&!lobby_offline) {
            nes_host_lobby_returned(NULL,why);nes_host_lobby_selftest_report(lobby_round);
            nes_host_lobby_shutdown();
        }
#endif
        return 2;
    }
#endif
    FILE *wav_f = NULL;
    uint32_t wav_samples = 0;
    if (wav_out) {
        if (!cyc_audio_enable(WAV_RATE)) {
            fprintf(stderr, "%s has no audio output\n", cyc_hw_name());
        } else if ((wav_f = fopen(wav_out, "wb")) != NULL) {
            wav_header(wav_f, WAV_RATE, 0);
            printf("audio: %d Hz, %s output stage%s\n", WAV_RATE, cyc_console_name(cyc_console()),
                   console == CYC_CONSOLE_DEFAULT ? " (the board's default)" : "");
        }
    }

    AccCoinDriver drv;
    acccoin_driver_init(&drv);
    SpamDriver spam;
    if (spam_page >= 0) {
        const uint8_t *prg = image + cart_info.data_offset;
        acccoin_spam_init(&spam, prg, (size_t)cart_info.prg_size, spam_page, spam_row, spam_seed, spam_dpad);
    }
    if (input_file && !load_input(input_file)) return 2;
    long frame = 0;
#ifndef CYC_ORACLE
    if (load_state) {
        char err[256];
        if (!cyc_state_load_file(load_state, err, sizeof(err))) {
            fprintf(stderr, "--load-state %s: %s\n", load_state, err);
            return 2;
        }
        cyc_session_state_loaded();
        frame = s_loaded_frame;
        /* what happened before the state is already in it */
        while (disk_event_next < disk_event_count && disk_events[disk_event_next].frame < frame) disk_event_next++;
        cyc_cheat_seek(frame);
        /* a swap the checkpoint had in flight is in the input file as eject/insert lines */
        if (replay_exact && cyc_is_fds()) cyc_disk_action_cancel(cyc_host_disk_action());
        printf("state: loaded %s, continuing at frame %ld\n", load_state, frame);
    }
    if (zapper_input) {
        CycZapperState gun;
        cyc_zapper_state(&gun);
        if (!gun.port) { fprintf(stderr, "--zapper-input needs a Zapper port\n"); return 2; }
        if (!load_zapper_input(zapper_input)) return 2;
        while (zapper_next < zapper_count && zapper_steps[zapper_next].frame < frame) zapper_next++;
    }
    /* An explicit command-line choice overrides a loaded state's selection. */
    if (extra_scanlines >= 0
#ifdef NESRECOMP_NET
        && !nes_netplay_active()
#endif
        && !cyc_set_extra_scanlines((unsigned)extra_scanlines)) {
        fprintf(stderr, "--extra-scanlines requires an MMC1, UxROM or MMC3 cartridge\n"); return 2;
    }
#endif
#ifndef CYC_ORACLE
    double run_start = wall_seconds(), next_frame = run_start, load_wall = 0;
    long load_frames = 0;
#endif
    for (;;) {
        bool online=false,replay=false;
#ifdef NESRECOMP_NET
        online=nes_netplay_active();
        if(online) {
            if(frame>=frames)nes_netplay_request_quiesce();
            if(cyc_net_leaving())break;
            int admit=cyc_net_admit(0);
            if(!admit){SDL_Delay(1);continue;}
            frame=(long)cyc_ring_frame;replay=cyc_net_replaying();uint8_t buttons[2];cyc_net_input(buttons);
        }
#endif
        if (acccoin && drv.done) break;
        if (!online && (!acccoin || frames_given) && frame >= frames) break;
        if (barcode && frame==barcode_frame) cyc_scan_barcode(barcode,barcode_speed);
        if (spam_page >= 0) cyc_set_controller(0, acccoin_spam_tick(&spam, cyc_cpu_ram(), stdout));
        else if (acccoin) cyc_set_controller(0, acccoin_driver_tick(&drv, cyc_cpu_ram()));
        else if(!online)input_tick(frame);
        cyc_trace_file = (trace_f && frame == trace_frame) ? trace_f : NULL;
#ifdef CYC_ORACLE
        cyc_oracle_run_frame();
#else
        zapper_tick(frame);
        if (disk_event_count) disk_tick(frame);
        if (!replay_exact) cyc_host_disk_frame(emulated_ms(frame), frame);
        observe_frame = frame;
        double frame_start = wall_seconds();
        uint64_t host_wait_ns = 0;
        cyc_ring_host_frame_begin((uint64_t)(cyc_host_frame_seconds() * 1e9));
        if (!online && cheat_count) cyc_cheat_frame(frame);
        cyc_session_frame_begin();
        cyc_run_frame();
        cyc_ring_host_machine_done();
        cyc_session_frame_end();
        fds_save_frame(frame + 1);
        if (cyc_is_fds() && cyc_fds_hle_loading()) {
            load_frames++;
            if (!realtime || cyc_host_frame_unpaced()) load_wall += wall_seconds() - frame_start;
        }
        if (realtime && !replay) {
            /* The window's pacing: a frame is shown every 1/60.0988 s, except
             * that fast load runs load frames back to back. */
            if (cyc_host_frame_unpaced()) next_frame = wall_seconds();
            else {
                next_frame += cyc_host_frame_seconds();
                uint64_t wait_start_ns = cyc_ring_host_clock_ns();
                wait_until(next_frame);
                host_wait_ns += cyc_ring_host_clock_ns() - wait_start_ns;
                if (cyc_is_fds() && cyc_fds_hle_loading()) load_wall += wall_seconds() - frame_start;
            }
        }
        if (frame_log_f && !frame_log_mesen && frame >= log_first && (log_last < 0 || frame <= log_last))
            write_frame_log(frame_log_f, frame);
#endif
        if (hash_f && !replay) write_hash_line(hash_f, frame);
        if (wav_f || online) {
            int16_t pcm[4096];
            size_t n;
            while ((n = cyc_audio_read(pcm, 4096)) > 0) {
#ifndef CYC_ORACLE
                cyc_session_audio_mix(pcm,n,1,WAV_RATE);
#endif
                if(wav_f&&!replay){fwrite(pcm, sizeof(int16_t), n, wav_f);wav_samples += (uint32_t)n;}
            }
        }
#ifdef NESRECOMP_NET
        /* Audio extras may retain synthesizer state (for example donor
         * effects). Finish it before publishing this tick's snapshot, so
         * historical and fresh live-tip baselines share one boundary. */
        if(online)cyc_net_finish();
#endif
#ifndef CYC_ORACLE
        if(replay){cyc_ring_host_frame_end(host_wait_ns,true,cyc_frame_index());frame=(long)cyc_ring_frame;next_frame=wall_seconds();continue;}
#endif
        if (state_out && frame == state_frame) {
            FILE *sf = fopen(state_out, "w");
            if (sf) {
                cyc_hw_state_dump(sf);
                fclose(sf);
            }
        }
#ifndef CYC_ORACLE
        if (present_out && present_every > 0 && frame % present_every == 0)
            write_presentation(present_out, frame, emulated_ms(frame + 1), true);
#endif
        if (screenshot && shot_every > 0 && frame % shot_every == 0) {
            char path[1024];
            numbered_path(path, sizeof path, screenshot, frame);
            if (rp_png_write_argb(path, cyc_frame_argb(), 256, 240, 256) != 0) fprintf(stderr, "cannot write %s\n", path);
        }
        if (mem_out && frame == mem_frame) {
            FILE *mf = fopen(mem_out, "w");
            if (mf) {
                cyc_mem_state_dump(mf);
                fclose(mf);
            }
        }
#ifndef CYC_ORACLE
        for (int k = 0; k < s_state_save_count; ++k) {
            if (s_state_saves[k].frame != frame) continue;
            char err[256];
            if (!cyc_state_save_file(s_state_saves[k].path, err, sizeof(err))) {
                fprintf(stderr, "--save-state %s: %s\n", s_state_saves[k].path, err);
                return 2;
            }
            printf("state: saved %s after frame %ld\n", s_state_saves[k].path, frame);
        }
#endif
#ifndef CYC_ORACLE
        cyc_ring_host_frame_end(host_wait_ns,false,cyc_frame_index());
#endif
        frame++;
    }
    cyc_trace_file = NULL;
    if (spam_page >= 0)
        printf("spam: %d results, %d passed, %d failed\n", spam.runs, spam.passes, spam.runs - spam.passes);

#ifdef CYC_ORACLE
    printf("mode=oracle frames=%ld cycles=%llu%s\n", frame, (unsigned long long)cyc_cycle_count(),
           acccoin && drv.timed_out ? " TIMEOUT" : "");
    if (getenv("CYC_ORACLE_ADDRESS_REPORT")) cyc_oracle_address_report(stdout);
#else
    uint64_t cycles = cyc_cycle_count();
    printf("mode=%s frames=%ld cycles=%llu native_cycles=%llu (%.1f%%)%s\n",
           cyc_run_native ? "native" : "interp-only", frame, (unsigned long long)cycles,
           (unsigned long long)cyc_run_native_cycles, cycles ? 100.0 * (double)cyc_run_native_cycles / (double)cycles : 0.0,
           acccoin && drv.timed_out ? " TIMEOUT" : "");
    printf("native_intervals: cycles=%llu spans=%llu\n",
           (unsigned long long)hw_native_interval_cycles,
           (unsigned long long)hw_native_interval_spans);
#if NESRECOMP_ISOLATED_NATIVE
    printf("isolated_native_intervals: cycles=%llu spans=%llu\n",
           (unsigned long long)hw_native_isolated_cycles,
           (unsigned long long)hw_native_isolated_spans);
#endif
    printf("sprite_output_spans: spans=%llu dots=%llu\n",
           (unsigned long long)ppu_native_sprite_spans,
           (unsigned long long)ppu_native_sprite_dots);
    printf("raster_output_tiles: tiles=%llu\n", (unsigned long long)ppu_native_raster_tiles);
    printf("apu_event_spans: spans=%llu cycles=%llu\n",
           (unsigned long long)apu_native_event_spans,
           (unsigned long long)apu_native_event_cycles);
    /* Where the cycles went, so a coverage gap can be acted on: ROM cycles
     * become native by seeding them (cycle_seed_file), RAM code by capturing
     * it (cycle_capture_file) when no compiled view of it exists yet. */
    const CycRamViewStats *rv = &cyc_ramview_stats;
    if (cycles && (cyc_ramview_count() || rv->native_cycles)) {
        double pct = 100.0 / (double)cycles;
        uint64_t rom = cyc_run_native_cycles - rv->native_cycles;
        printf("  native: ROM %llu (%.1f%%)  RAM views %llu (%.1f%%)\n", (unsigned long long)rom, (double)rom * pct,
               (unsigned long long)rv->native_cycles, (double)rv->native_cycles * pct);
    }
    if (cyc_run_native && cycles && cyc_run_native_cycles != cycles) {
        double pct = 100.0 / (double)cycles;
        printf("  interpreted: ROM %llu (%.1f%%, add to cycle_seed_file)"
               "  RAM %llu (%.1f%%, CPU RAM code no view covers: --capture-log)",
               (unsigned long long)cyc_run_interp_rom_cycles, (double)cyc_run_interp_rom_cycles * pct,
               (unsigned long long)cyc_run_interp_ram_cycles, (double)cyc_run_interp_ram_cycles * pct);
        if (cyc_run_interp_prg_ram_cycles)
            printf(cyc_is_fds() ? "  PRG RAM %llu (%.1f%%, disk code no view covers: --capture-log)"
                                : "  $6000+ %llu (%.1f%%, cartridge RAM, or ROM below $8000)",
                   (unsigned long long)cyc_run_interp_prg_ram_cycles, (double)cyc_run_interp_prg_ram_cycles * pct);
        if (cyc_run_interp_other_cycles)
            printf("  $2000-$5FFF %llu (%.1f%%)", (unsigned long long)cyc_run_interp_other_cycles,
                   (double)cyc_run_interp_other_cycles * pct);
        printf("\n");
    }
    if (cyc_run_overlay_interp_instructions)
        printf("  overlay fallback: %llu instructions (%llu cycles) of the modified cartridge image ran on the "
               "interpreter (no validated native view)\n",
               (unsigned long long)cyc_run_overlay_interp_instructions,
               (unsigned long long)cyc_run_overlay_interp_cycles);
    if (cyc_native_ram_view_count)
        printf("  ram views: %u compiled (%u usable here), %llu entries, %llu validated, %llu rejected, "
               "%llu invalidated by stores, %llu block exits after code stores, %llu RAM instructions interpreted\n",
               cyc_native_ram_view_count, cyc_ramview_count(), (unsigned long long)rv->entries,
               (unsigned long long)rv->validated, (unsigned long long)rv->rejected, (unsigned long long)rv->invalidated,
               (unsigned long long)rv->code_write_exits, (unsigned long long)rv->interp_insns);
    if (cyc_native_hook_site_count) {
        CycHookStats hs;
        cyc_hooks_stats(-1, &hs);
        CycModStats ms;
        cyc_mod_stats(&ms);
        printf("mod hooks: %u sites, %llu callbacks run, %llu handled, %llu content mismatches; isolated calls: %llu "
               "in %llu scopes, %llu cycles, %llu failed\n", cyc_native_hook_site_count, (unsigned long long)hs.fired,
               (unsigned long long)hs.handled, (unsigned long long)hs.mismatched, (unsigned long long)ms.calls,
               (unsigned long long)ms.scopes, (unsigned long long)ms.cycles, (unsigned long long)ms.failures);
    }
    if (present_out) {
        CycRenderStats rs;
        cyc_render_stats(&rs);
        printf("present: width %d (%s), %llu composed, %llu pillarboxed, %llu native\n", cyc_video_width(),
               nes_video_geometry_name(cyc_video_mode()), (unsigned long long)rs.composed,
               (unsigned long long)rs.pillarboxed, (unsigned long long)rs.native);
    }
    bool disk_ok = fds_save_flush(CYC_FDS_SAVE_EXIT);
    if (cyc_is_fds()) {
        char ring_note[64] = "";
#if NESRECOMP_DEBUG_RINGS
        snprintf(ring_note, sizeof(ring_note), ", %llu FDS events recorded", (unsigned long long)cyc_ring_total());
#endif
        printf("fds: side %d in the drive at exit, %u disk bytes written, %u disk save%s written%s%s%s\n",
               cyc_fds_side(), cyc_fds_disk_writes(), fds_save.saves,
               fds_save.saves == 1 ? "" : "s", fds_save.path ? " to " : " (no --save-file: in memory only)",
               fds_save.path ? fds_save.path : "", ring_note);
    }
    if (cyc_is_fds()) {
        CycFdsHleStatus st;
        cyc_fds_hle_status(&st);
        printf("fds hle: %s; %u disk-ID request%s seen, %u auto swap%s, %u disk bump%s, %u load span%s, %ld load "
               "frames (%.2f s at 60 fps) took %.2f s%s; run %.2f s\n", hle_text, st.requests,
               st.requests == 1 ? "" : "s", st.swaps, st.swaps == 1 ? "" : "s", st.bumps, st.bumps == 1 ? "" : "s",
               st.spans, st.spans == 1 ? "" : "s", load_frames,
               (double)load_frames * cyc_host_frame_seconds(), load_wall, realtime ? " (paced)" : " (unpaced)",
               wall_seconds() - run_start);
    }
#if NESRECOMP_DEBUG_RINGS
    if (ring_out) {
        FILE *rf = fopen(ring_out, "w");
        if (!rf) { fprintf(stderr, "cannot write %s\n", ring_out); return 2; }
        cyc_ring_dump(rf, (uint32_t)ring_first, ring_last < 0 ? UINT32_MAX : (uint32_t)ring_last);
        fclose(rf);
    }
#else
    (void)ring_out; (void)ring_first; (void)ring_last;
#endif
    if (frame_log_f) fclose(frame_log_f);
    if (cyc_run_miss) write_miss_log(miss_log);
    if (capture_log) {
        long n = cyc_ramview_capture_write(capture_log, cyc_native_program_name);
        if (n < 0) { fprintf(stderr, "cannot write %s\n", capture_log); return 2; }
        printf("capture-log: %llu RAM instructions ran with no view this run; %ld instruction variants -> %s\n",
               (unsigned long long)rv->interp_insns, n, capture_log);
    }
    if (view_list) {
        FILE *vf = fopen(view_list, "w");
        if (!vf) { fprintf(stderr, "cannot write %s\n", view_list); return 2; }
        cyc_ramview_list(vf);
        fclose(vf);
    }
#endif

    if (wav_f) {
        wav_header(wav_f, WAV_RATE, wav_samples);
        fclose(wav_f);
    }
    if (hash_f) fclose(hash_f);
    if (trace_f) fclose(trace_f);
    if (screenshot && rp_png_write_argb(screenshot, cyc_frame_argb(), 256, 240, 256) != 0)
        fprintf(stderr, "cannot write %s\n", screenshot);
#ifndef CYC_ORACLE
    if (present_out) write_presentation(present_out, frame - 1, emulated_ms(frame), false);
#endif

#ifndef CYC_ORACLE
    free(zapper_steps);
    if (!disk_ok) return 2;
#endif
    if (!save_write(save_file,0) || !save_write(datach_save,1)) return 2;
#ifdef NESRECOMP_NET
    char net_failure[96];snprintf(net_failure,sizeof net_failure,"%s",nes_netplay_last_error());
    cyc_net_shutdown();
    if(net_failure[0]) {
#ifdef NES_HOST_HAS_RECOMP_UI
        if(lobby_selftest&&!lobby_offline) {
            nes_host_lobby_returned(NULL,net_failure);nes_host_lobby_selftest_report(lobby_round);
            nes_host_lobby_shutdown();
        }
#endif
        return 2;
    }
#ifdef NES_HOST_HAS_RECOMP_UI
    if(lobby_selftest && !lobby_offline) {
        const char *rounds=getenv("NES_LOBBY_SELFTEST_ROUNDS");int count=rounds?atoi(rounds):1;
        nes_host_lobby_returned(NULL,NULL);nes_host_lobby_selftest_report(lobby_round);
        if(lobby_round++<count){free(image);goto session_restart;}
        nes_host_lobby_shutdown();
        const char *offline=getenv("NES_LOBBY_SELFTEST_THEN_OFFLINE");
        if(offline&&*offline&&*offline!='0') {
            lobby_offline=true;
            fprintf(stderr,"[lobby-selftest] starting fresh offline in the same process\n");
            free(image);goto session_restart;
        }
    }
#endif
#endif
    if (acccoin) {
        const uint8_t *prg = image + cart_info.data_offset;
        size_t prg_len = (size_t)cart_info.prg_size;
        AccCoinSummary s = acccoin_report(prg, prg_len, cyc_cpu_ram(), stdout, false);
        return s.fail == 0 && s.not_run == 0 ? 0 : 1;
    }
    return 0;
}

#ifndef CYC_ORACLE
int main(int argc, char **argv)
{
#ifdef CYC_STARTUP_DIAGNOSTICS
    /* Capture even failures in argument parsing, settings or launcher setup. */
    cyc_diagnostics_startup();
#endif
    int result = host_main(argc, argv);
    cyc_path_report_print(stdout, "exit");
    cyc_diagnostics_exit(result);
    return result;
}
#endif
