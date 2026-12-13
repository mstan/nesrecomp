/*
 * main_nes.c — NESRecomp entry point
 * Usage: NESRecomp.exe <rom.nes> [--game <path/to/game.toml>]
 * Output: generated/<prefix>_cyc.c and compiled bank views for runner/cyc.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rom_parser.h"
#include "cpu6502_decoder.h"
#include "game_config.h"
#include "cyc_codegen.h"
#include "toml.h"
#include "../../common/nes_fds.h"
#include "../../common/nes_fds_hle.h"

static void print_usage(void) {
    fprintf(stderr,
        "NESRecomp — static NES recompiler (6502 → C)\n"
        "\n"
        "Usage:\n"
        "  NESRecomp <rom.nes>                        Recompile ROM to C\n"
        "  NESRecomp <rom.nes> --game <game.toml>     Recompile with game config\n"
        "\n"
        "Options:\n"
        "  --game <path>          Game-specific config (trampolines, dispatch tables, etc.)\n"
        "                         If omitted, auto-detects ./game.toml or uses defaults.\n"
        "  --output-prefix <name> Override game.toml output_prefix. Lets a multi-variant\n"
        "                         game regen one game.toml under distinct prefixes so the\n"
        "                         per-bank split files never collide (e.g. zelda_stock /\n"
        "                         zelda_hd).\n"
        "  --cycle-accurate       Accepted for older scripts; cycle code is the only output.\n"
        "  --cycle-seed-file <path> Override the cycle seed file from game.toml.\n"
        "  --cycle-capture-file <path> Override the cycle RAM capture file from game.toml\n"
        "                         (the cycle host's --capture-log).\n"
        "  --emit-cycle-interpreter <path>\n"
        "                         Write the cycle-accurate 6502 interpreter generated\n"
        "                         from the same templates (runner/cyc/cpu6502_interp.c)\n"
        "                         and exit. No ROM needed.\n"
        "  --cart-info            Read ROM paths (one per line) from stdin and print\n"
        "                         'CART <mapper> <submapper> <path>' for each, decoded as\n"
        "                         the cycle runtime does (known-dump corrections\n"
        "                         included), or 'CART ? ? <path>' if it does not load.\n"
#ifdef NESRECOMP_HAS_FDS
        "  --fds-info <image>     Print a Famicom Disk System image's format, sides, disk\n"
        "                         info and file table (every file, hidden ones too).\n"
        "                         Exit 0 if every side parses cleanly, 2 on defects.\n"
        "  --fds-stream <image> <side> <out>\n"
        "                         Write the side's drive byte stream (gaps, $80 marks,\n"
        "                         CRCs restored). --fds-profile mesen099|mesen2 picks\n"
        "                         the layout (default mesen099, the nesref core);\n"
        "                         --fds-crc computed|mesen picks real CRCs (default)\n"
        "                         or Mesen's constant $4D $62.\n"
        "  --fds-bios <path>      FDS: the RAM Adapter BIOS to compile (default game.toml\n"
        "                         [fds] bios, else bios/disksys.rom beside the image).\n"
        "                         Only the image its <name>.toml ([program] size, crc32;\n"
        "                         bios/disksys.toml) identifies, else CRC32 5E607DCF.\n"
        "                         An FDS image (.fds/.qd, or game.toml [fds] image) is\n"
        "                         compiled for the cycle backend only: the BIOS as a\n"
        "                         fixed ROM at $E000-$FFFF; disk code runs interpreted.\n"
#endif
        "  --help, -h             Show this help message.\n"
        "\n"
        "Output:\n"
        "  generated/<prefix>_cyc*.c       Cycle dispatch and bank views (runner/cyc)\n"
        "\n"
        "  The output prefix comes from --output-prefix, else game.toml\n"
        "  [game]/output_prefix, else the ROM filename if no config is provided.\n"
        "\n"
        "Examples:\n"
        "  NESRecomp \"Super Mario Bros.nes\"                    # quick start\n"
        "  NESRecomp \"Super Mario Bros.nes\" --game game.toml   # with config\n"
    );
}

/* --cart-info: board identity of each ROM, for catalogs of a ROM library. */
static int cart_info(void) {
    char path[4096];
    while (fgets(path, sizeof(path), stdin)) {
        path[strcspn(path, "\r\n")] = 0;
        if (!path[0]) continue;
        NESRom rom;
        memset(&rom, 0, sizeof(rom));
        if (rom_parse(path, &rom)) {
            printf("CART %u %u %s\n", (unsigned)rom.cart.mapper, (unsigned)rom.cart.submapper, path);
            rom_free(&rom);
        } else {
            printf("CART ? ? %s\n", path);
        }
    }
    return 0;
}

#ifdef NESRECOMP_HAS_FDS
#include <fds_frontend.inc>
#else
static bool fds_program(const char *image, const char *bios, const GameConfig *cfg, NESRom *rom, CycFdsProgram *prog) { return false; }
static int fds_info(const char *path) { fprintf(stderr, "Use FDSRecomp for disk images.\n"); return 1; }
static int fds_stream(const char *path, const char *side, const char *out, NesFdsProfile profile, NesFdsCrc crc) { return fds_info(path); }
#endif

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_usage();
        return 1;
    }

    const char *rom_path  = NULL;
    const char *game_path = NULL;
    const char *prefix_override = NULL;
    const char *cycle_seed_override = NULL, *cycle_capture_override = NULL;
    const char *fds_info_path = NULL;
    const char *fds_stream_args[3] = { NULL, NULL, NULL };
    NesFdsProfile fds_profile = NES_FDS_PROFILE_MESEN099;
    NesFdsCrc fds_crc = NES_FDS_CRC_COMPUTED;
    const char *fds_bios_arg = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage();
            return 0;
        } else if (strcmp(argv[i], "--cart-info") == 0) {
            return cart_info();
        } else if (strcmp(argv[i], "--fds-info") == 0 && i+1 < argc) {
            fds_info_path = argv[++i];
        } else if (strcmp(argv[i], "--fds-stream") == 0 && i+3 < argc) {
            fds_stream_args[0] = argv[++i];
            fds_stream_args[1] = argv[++i];
            fds_stream_args[2] = argv[++i];
        } else if (strcmp(argv[i], "--fds-profile") == 0 && i+1 < argc) {
            const char *v = argv[++i];
            if (strcmp(v, "mesen099") == 0) fds_profile = NES_FDS_PROFILE_MESEN099;
            else if (strcmp(v, "mesen2") == 0) fds_profile = NES_FDS_PROFILE_MESEN2;
            else { fprintf(stderr, "Error: --fds-profile '%s'\n", v); return 1; }
        } else if (strcmp(argv[i], "--fds-crc") == 0 && i+1 < argc) {
            const char *v = argv[++i];
            if (strcmp(v, "computed") == 0) fds_crc = NES_FDS_CRC_COMPUTED;
            else if (strcmp(v, "mesen") == 0) fds_crc = NES_FDS_CRC_MESEN;
            else { fprintf(stderr, "Error: --fds-crc '%s'\n", v); return 1; }
        } else if (strcmp(argv[i], "--fds-bios") == 0 && i+1 < argc) {
            fds_bios_arg = argv[++i];
        } else if (strcmp(argv[i], "--cycle-accurate") == 0) {
            /* The only backend; accepted so existing scripts keep working. */
        } else if (strcmp(argv[i], "--legacy") == 0) {
            fprintf(stderr, "Error: the legacy function/frame backend was removed; "
                            "titles build with runner/cyc (nesrecomp_add_cycle_game)\n");
            return 1;
        } else if (strcmp(argv[i], "--emit-cycle-interpreter") == 0 && i+1 < argc) {
            return cyc_codegen_emit_interpreter(argv[++i]) ? 0 : 1;
        } else if (strcmp(argv[i], "--game") == 0 && i+1 < argc) {
            game_path = argv[++i];
        } else if (strcmp(argv[i], "--output-prefix") == 0 && i+1 < argc) {
            prefix_override = argv[++i];
        } else if (strcmp(argv[i], "--cycle-seed-file") == 0 && i+1 < argc) {
            cycle_seed_override = argv[++i];
        } else if (strcmp(argv[i], "--cycle-capture-file") == 0 && i+1 < argc) {
            cycle_capture_override = argv[++i];
        } else if (!rom_path) {
            rom_path = argv[i];
        } else {
            fprintf(stderr, "Error: unexpected argument '%s'\n\n", argv[i]);
            print_usage();
            return 1;
        }
    }

    if (fds_info_path) return fds_info(fds_info_path);
    if (fds_stream_args[0])
        return fds_stream(fds_stream_args[0], fds_stream_args[1], fds_stream_args[2], fds_profile, fds_crc);

    /* Auto-detect game.toml in current directory if not specified */
    if (!game_path) {
        FILE *f = fopen("game.toml", "r");
        if (f) { fclose(f); game_path = "game.toml"; }
    }

    /* An FDS title may name its disk in game.toml ([fds] image) instead. */
    static GameConfig fds_probe_cfg;
    if (!rom_path && game_path && game_config_load(&fds_probe_cfg, game_path) && fds_probe_cfg.fds_image[0])
        rom_path = fds_probe_cfg.fds_image;

    if (!rom_path) {
        fprintf(stderr, "Error: no ROM file specified.\n\n");
        print_usage();
        return 1;
    }

    printf("[NESRecomp] Loading ROM: %s\n", rom_path);

    /* Parse ROM */
    NESRom rom = {0};
    bool fds_input = false;
#ifdef NESRECOMP_HAS_FDS
    {
        /* A disk image is not an iNES file: recognize it first. */
        size_t probe_size = 0;
        uint8_t *probe = read_whole_file(rom_path, &probe_size);
        NesFdsImage probe_img;
        size_t len = strlen(rom_path);
        bool qd = len > 3 && (!strcmp(rom_path + len - 3, ".qd") || !strcmp(rom_path + len - 3, ".QD"));
        fds_input = probe && (probe_size < 4 || memcmp(probe, "NES\x1a", 4)) &&
                    nes_fds_image(probe, probe_size, qd ? NES_FDS_QD : NES_FDS_NONE, &probe_img);
        free(probe);
    }
#endif
    if (!fds_input && !rom_parse(rom_path, &rom)) {
        fprintf(stderr, "[NESRecomp] Failed to parse ROM\n");
        return 1;
    } else if (!fds_input) {
        printf("[NESRecomp] ROM: %d PRG banks x 16KB, Mapper %d\n",
               rom.prg_banks, rom.mapper);
        printf("[NESRecomp] Vectors: NMI=$%04X  RESET=$%04X  IRQ=$%04X\n",
               rom.nmi_vector, rom.reset_vector, rom.irq_vector);
    }

    /* Load game config */
    GameConfig cfg = {0};
    if (game_path) {
        if (game_config_load(&cfg, game_path))
            printf("[NESRecomp] Game config: %s  (prefix='%s', %d trampolines, "
                   "%d known tables, %d split tables, %d extra funcs)\n",
                   game_path, cfg.output_prefix,
                   cfg.trampoline_count, cfg.known_table_count,
                   cfg.known_split_table_count, cfg.extra_func_count);
        else {
            fprintf(stderr, "[NESRecomp] Failed to load game config '%s'; no code generated\n", game_path);
            return 1;
        }
    } else {
        game_config_init_empty(&cfg);
        printf("[NESRecomp] No --game config; using empty dispatch tables\n");
    }

    /* Determine output prefix: --output-prefix wins (lets a multi-variant game
     * regen the same game.toml under distinct prefixes so per-bank split files
     * never collide — e.g. zelda_stock_* vs zelda_hd_*), then game.toml's
     * output_prefix, else the ROM basename. */
    char output_prefix[128];
    if (prefix_override && prefix_override[0]) {
        snprintf(output_prefix, sizeof(output_prefix), "%s", prefix_override);
    } else if (cfg.output_prefix[0]) {
        snprintf(output_prefix, sizeof(output_prefix), "%s", cfg.output_prefix);
    } else {
        /* Derive from ROM filename without path or extension */
        const char *base = rom_path;
        const char *s = rom_path;
        while (*s) { if (*s == '/' || *s == '\\') base = s+1; s++; }
        size_t len = strlen(base);
        const char *dot = strrchr(base, '.');
        if (dot) len = (size_t)(dot - base);
        if (len >= sizeof(output_prefix)) len = sizeof(output_prefix) - 1;
        memcpy(output_prefix, base, len);
        output_prefix[len] = '\0';
        /* Replace spaces with underscores */
        for (char *p = output_prefix; *p; p++) if (*p == ' ') *p = '_';
    }

    if (cycle_seed_override) {
        if (strlen(cycle_seed_override) >= sizeof(cfg.cycle_seed_file)) {
            fprintf(stderr, "Error: cycle seed path is too long\n");
            return 1;
        }
        strcpy(cfg.cycle_seed_file, cycle_seed_override);
    }
    if (cycle_capture_override) {
        if (strlen(cycle_capture_override) >= sizeof(cfg.cycle_capture_file)) {
            fprintf(stderr, "Error: cycle capture path is too long\n");
            return 1;
        }
        strcpy(cfg.cycle_capture_file, cycle_capture_override);
    }
    if (fds_input) {
        static CycFdsProgram fds_prog;
        if (!fds_program(rom_path, fds_bios_arg, &cfg, &rom, &fds_prog)) return 1;
        bool ok = cyc_codegen_emit(&rom, &cfg, output_prefix, &fds_prog);
        rom_free(&rom);
        return ok ? 0 : 1;
    }
    bool ok = cyc_codegen_emit(&rom, &cfg, output_prefix, NULL);
    rom_free(&rom);
    return ok ? 0 : 1;
}
