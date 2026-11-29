/*
 * main_nes.c — NESRecomp entry point
 * Usage: NESRecomp.exe <rom.nes> [--game <path/to/game.toml>]
 * Default output: generated/<prefix>_cyc.c and compiled bank views.
 * --legacy retains <prefix>_full.c + <prefix>_dispatch.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#  include <direct.h>
#  define make_dir(p) _mkdir(p)
#else
#  include <sys/stat.h>
#  define make_dir(p) mkdir((p), 0755)
#endif
#include "rom_parser.h"
#include "cpu6502_decoder.h"
#include "function_finder.h"
#include "code_generator.h"
#include "annotations.h"
#include "symbol_table.h"
#include "game_config.h"
#include "coverage.h"
#include "cyc_codegen.h"
#include "toml.h"
#include "../../common/nes_fds.h"
#include "../../common/nes_fds_hle.h"

static bool file_exists(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    fclose(f);
    return true;
}

static void delete_if_exists(const char *path) {
    if (file_exists(path)) remove(path);
}

static void ensure_output_dir_exists(void) {
    if (make_dir("generated") == 0) {
        printf("[NESRecomp] Created output directory: generated\n");
    }
}

static bool rom_addr_in_sram_map(const GameConfig *cfg, int bank, uint16_t addr) {
    for (int i = 0; i < cfg->sram_map_count; i++) {
        const SramMap *map = &cfg->sram_maps[i];
        if (map->bank != bank) continue;
        if (addr >= map->rom_start && addr < (uint16_t)(map->rom_start + map->size))
            return true;
    }
    return false;
}

static bool rom_addr_in_data_region(const GameConfig *cfg, int bank, uint16_t addr) {
    for (int i = 0; i < cfg->data_region_count; i++) {
        const DataRegion *dr = &cfg->data_regions[i];
        if (dr->bank != bank) continue;
        if (addr >= dr->start && addr < dr->end) return true;
    }
    return false;
}

static bool is_stop_mnemonic(OpMnemonic mn) {
    return mn == MN_JMP || mn == MN_RTS || mn == MN_RTI || mn == MN_BRK;
}

static bool proposal_emit_standalone_basic(const NESRom *rom, const GameConfig *cfg,
                                           const FunctionEntry *fe) {
    int fixed_bank = rom->prg_banks - 1;
    uint8_t curated_sources =
        FUNCTION_SOURCE_MANUAL |
        FUNCTION_SOURCE_KNOWN_TABLE |
        FUNCTION_SOURCE_SPLIT_TABLE;
    uint8_t fixed_bank_sources = curated_sources | FUNCTION_SOURCE_CONTROL;
    if (fe->kind != FUNCTION_KIND_STANDALONE) return false;
    if (rom_addr_in_data_region(cfg, fe->bank, fe->addr)) return false;
    if (fe->source_flags == FUNCTION_SOURCE_CONTROL && fe->evidence_count <= 1)
        return false;
    if (fe->bank == fixed_bank && fe->addr >= 0xFFEB)
        return false;
    if (fe->bank == fixed_bank &&
        fe->covering_addr != fe->addr &&
        fe->covering_bank == fe->bank &&
        fe->addr < 0xFE00 &&
        (fe->source_flags & curated_sources) == 0) {
        return false;
    }
    if (fe->bank == fixed_bank)
        return (fe->source_flags & fixed_bank_sources) != 0;
    return (fe->source_flags & curated_sources) != 0;
}

static const FunctionEntry *find_shadow_sibling(const NESRom *rom, const GameConfig *cfg,
                                                const FunctionList *funcs,
                                                const FunctionEntry *fe,
                                                bool want_next) {
    const FunctionEntry *best = NULL;
    for (int i = 0; i < funcs->count; i++) {
        const FunctionEntry *other = &funcs->entries[i];
        if (other == fe) continue;
        if (!proposal_emit_standalone_basic(rom, cfg, other)) continue;
        if (other->bank != fe->bank) continue;
        if (other->covering_bank != fe->covering_bank ||
            other->covering_addr != fe->covering_addr) {
            continue;
        }
        if (want_next) {
            if (other->addr <= fe->addr) continue;
            if (!best || other->addr < best->addr) best = other;
        } else {
            if (other->addr >= fe->addr) continue;
            if (!best || other->addr > best->addr) best = other;
        }
    }
    return best;
}

static bool shadowed_fixed_bank_internal_split(const NESRom *rom, const GameConfig *cfg,
                                               const FunctionList *funcs,
                                               const FunctionEntry *fe) {
    int fixed_bank = rom->prg_banks - 1;
    uint8_t curated_sources =
        FUNCTION_SOURCE_MANUAL |
        FUNCTION_SOURCE_KNOWN_TABLE |
        FUNCTION_SOURCE_SPLIT_TABLE;

    if (fe->bank != fixed_bank) return false;
    if (fe->covering_bank != fe->bank || fe->covering_addr == fe->addr) return false;
    if (fe->addr < 0xFE00 || fe->addr >= 0xFFEB) return false;
    if (fe->source_flags & curated_sources) return false;

    const FunctionEntry *prev = find_shadow_sibling(rom, cfg, funcs, fe, false);
    uint8_t opcode = rom_read(rom, fe->bank, fe->addr);
    const OpcodeEntry *entry = &g_opcode_table[opcode];

    {
        uint16_t later_siblings[8];
        int later_count = 0;
        for (int i = 0; i < funcs->count && later_count < 8; i++) {
            const FunctionEntry *other = &funcs->entries[i];
            if (other == fe) continue;
            if (!proposal_emit_standalone_basic(rom, cfg, other)) continue;
            if (other->bank != fe->bank) continue;
            if (other->covering_bank != fe->covering_bank ||
                other->covering_addr != fe->covering_addr) {
                continue;
            }
            if (other->addr <= fe->addr || other->addr - fe->addr > 0x10) continue;
            later_siblings[later_count++] = other->addr;
        }

        for (int off = 0; off < 8; ) {
            uint16_t pc = (uint16_t)(fe->addr + off);
            uint8_t op = rom_read(rom, fe->bank, pc);
            const OpcodeEntry *e = &g_opcode_table[op];
            int size = (e->size > 0) ? e->size : 1;
            if (e->mnemonic == MN_ILLEGAL) break;
            if (e->addr_mode == AM_REL) {
                int8_t rel = (int8_t)rom_read(rom, fe->bank, pc + 1);
                uint16_t tgt = (uint16_t)(pc + size + rel);
                for (int li = 0; li < later_count; li++) {
                    if (tgt == later_siblings[li]) return true;
                }
            }
            if (is_stop_mnemonic(e->mnemonic)) break;
            off += size;
        }
    }

    if (prev && fe->addr - prev->addr <= 0x10) {
        if (entry->mnemonic == MN_STA || entry->mnemonic == MN_STX || entry->mnemonic == MN_STY) {
            for (int off = 0; off < 8; ) {
                uint16_t pc = (uint16_t)(fe->addr + off);
                uint8_t op = rom_read(rom, fe->bank, pc);
                const OpcodeEntry *e = &g_opcode_table[op];
                int size = (e->size > 0) ? e->size : 1;
                if (e->mnemonic == MN_JMP) return true;
                if (e->mnemonic == MN_ILLEGAL || is_stop_mnemonic(e->mnemonic)) break;
                off += size;
            }
        }
    }

    return false;
}

static bool proposal_emit_standalone(const NESRom *rom, const GameConfig *cfg,
                                     const FunctionList *funcs,
                                     const FunctionEntry *fe) {
    if (!proposal_emit_standalone_basic(rom, cfg, fe)) return false;
    if (shadowed_fixed_bank_internal_split(rom, cfg, funcs, fe)) return false;
    return true;
}

static bool proposal_emit_extra_label(const NESRom *rom, const GameConfig *cfg,
                                      const FunctionEntry *fe, const FunctionList *funcs) {
    bool in_sram = rom_addr_in_sram_map(cfg, fe->bank, fe->addr);

    if (in_sram) {
        if (fe->kind == FUNCTION_KIND_STANDALONE &&
            (fe->source_flags & FUNCTION_SOURCE_CONTROL) &&
            (fe->covering_addr != fe->addr || fe->covering_bank != fe->bank)) {
            return true;
        }
    }

    if (fe->kind != FUNCTION_KIND_SECONDARY) return false;
    if ((fe->source_flags & (FUNCTION_SOURCE_MANUAL |
                             FUNCTION_SOURCE_KNOWN_TABLE |
                             FUNCTION_SOURCE_SPLIT_TABLE)) == 0)
        return false;

    for (int i = 0; i < funcs->count; i++) {
        if (funcs->entries[i].addr != fe->canonical_addr ||
            funcs->entries[i].bank != fe->canonical_bank) {
            continue;
        }
        return proposal_emit_standalone(rom, cfg, funcs, &funcs->entries[i]);
    }

    return false;
}

static void emit_game_toml_proposal(const char *path, const char *output_prefix,
                                    const NESRom *rom, const GameConfig *cfg,
                                    const FunctionList *funcs,
                                    bool overwrite_existing) {
    if (!overwrite_existing && file_exists(path)) {
        printf("[NESRecomp] Proposal config already exists, leaving it untouched: %s\n", path);
        return;
    }

    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "[NESRecomp] Warning: could not write proposal config '%s'\n", path);
        return;
    }

    int fixed_bank = rom->prg_banks - 1;
    int emitted_standalone = 0;

    fprintf(f,
        "# AUTO-GENERATED best-effort proposal.\n"
        "# Review before adopting as game.toml.\n"
        "# Generated only because no game.toml was supplied or found.\n\n"
        "[game]\n"
        "output_prefix = \"%s\"\n\n"
        "[functions]\n",
        output_prefix);

    fprintf(f, "fixed = [");
    int fixed_count = 0;
    for (int i = 0; i < funcs->count; i++) {
        const FunctionEntry *fe = &funcs->entries[i];
        if (!proposal_emit_standalone(rom, cfg, funcs, fe)) continue;
        if (fe->bank != fixed_bank) continue;
        emitted_standalone++;
        if (fixed_count++ > 0) fprintf(f, ",");
        if ((fixed_count % 8) == 1) fprintf(f, "\n    ");
        else fprintf(f, " ");
        fprintf(f, "0x%04X", fe->addr);
    }
    if (fixed_count > 0) fprintf(f, "\n");
    fprintf(f, "]\n");

    for (int bank = 0; bank < fixed_bank; bank++) {
        int count = 0;
        for (int i = 0; i < funcs->count; i++) {
            const FunctionEntry *fe = &funcs->entries[i];
            if (!proposal_emit_standalone(rom, cfg, funcs, fe)) continue;
            if (fe->bank != bank) continue;
            count++;
        }
        if (count == 0) continue;
        fprintf(f, "\nbank%d = [", bank);
        int emitted = 0;
        for (int i = 0; i < funcs->count; i++) {
            const FunctionEntry *fe = &funcs->entries[i];
            if (!proposal_emit_standalone(rom, cfg, funcs, fe)) continue;
            if (fe->bank != bank) continue;
            emitted_standalone++;
            if (emitted++ > 0) fprintf(f, ",");
            if ((emitted % 8) == 1) fprintf(f, "\n    ");
            else fprintf(f, " ");
            fprintf(f, "0x%04X", fe->addr);
        }
        fprintf(f, "\n]\n");
    }

    int emitted_labels = 0;
    for (int i = 0; i < funcs->count; i++) {
        const FunctionEntry *fe = &funcs->entries[i];
        if (!proposal_emit_extra_label(rom, cfg, fe, funcs)) continue;
        fprintf(f, "\n[[extra_label]]\n");
        fprintf(f, "addr = 0x%04X\n", fe->addr);
        fprintf(f, "bank = %d\n", fe->bank);
        emitted_labels++;
    }

    fclose(f);
    printf("[NESRecomp] Wrote proposal config: %s (%d standalone, %d extra_label)\n",
           path, emitted_standalone, emitted_labels);
}

static int count_proposal_entries(const NESRom *rom, const GameConfig *cfg,
                                  const FunctionList *funcs) {
    int count = 0;
    for (int i = 0; i < funcs->count; i++) {
        if (proposal_emit_standalone(rom, cfg, funcs, &funcs->entries[i])) count++;
        if (proposal_emit_extra_label(rom, cfg, &funcs->entries[i], funcs)) count++;
    }
    return count;
}

static void run_iterative_proposal(const NESRom *rom, const char *output_prefix,
                                   const GameConfig *base_cfg, FunctionList *funcs) {
    enum { MAX_PROPOSAL_PASSES = 4 };
    char proposal_path[256];
    snprintf(proposal_path, sizeof(proposal_path), "generated/__proposal_pass.toml");

    int last_score = -1;
    for (int pass = 0; pass < MAX_PROPOSAL_PASSES; pass++) {
        int current_score = count_proposal_entries(rom, base_cfg, funcs);
        if (current_score == last_score) break;
        last_score = current_score;

        delete_if_exists(proposal_path);
        emit_game_toml_proposal(proposal_path, output_prefix, rom, base_cfg, funcs, true);

        GameConfig iter_cfg = {0};
        if (!game_config_load(&iter_cfg, proposal_path)) break;

        static FunctionList iter_funcs = {0};
        memset(&iter_funcs, 0, sizeof(iter_funcs));
        function_finder_run(rom, &iter_funcs, &iter_cfg);

        int iter_score = count_proposal_entries(rom, base_cfg, &iter_funcs);
        printf("[NESRecomp] Proposal pass %d: %d -> %d emitted entries\n",
               pass + 1, current_score, iter_score);

        *funcs = iter_funcs;
        if (iter_score == current_score) break;
    }

    delete_if_exists(proposal_path);
}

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
        "  --proposal-out <path>  Write a proposed game.toml based on auto-discovery.\n"
        "  --cycle-accurate       Default: emit generated/<prefix>_cyc.c (per-CPU-cycle code for\n"
        "                         runner/cyc) instead of the function-level output. Also\n"
        "                         game.toml [game] cycle_accurate = true also selects it.\n"
        "  --legacy               Explicitly select the older function/frame backend;\n"
        "                         overrides game.toml. cycle_accurate = false also selects it.\n"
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
        "  generated/<prefix>_cyc*.c       Default cycle dispatch and bank views\n"
        "  generated/<prefix>_full*.c      Legacy functions (--legacy)\n"
        "  generated/<prefix>_dispatch.c  Legacy address dispatch (--legacy)\n"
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
    const char *proposal_out = NULL;
    const char *prefix_override = NULL;
    const char *cycle_seed_override = NULL, *cycle_capture_override = NULL;
    bool cycle_accurate = true, backend_selected = false;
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
            cycle_accurate = true; backend_selected = true;
        } else if (strcmp(argv[i], "--legacy") == 0) {
            cycle_accurate = false; backend_selected = true;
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
        } else if (strcmp(argv[i], "--proposal-out") == 0 && i+1 < argc) {
            proposal_out = argv[++i];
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
    if (!backend_selected) cycle_accurate = cfg.cycle_accurate;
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
        if (!cycle_accurate) {
            fprintf(stderr, "[NESRecomp] '%s' is a Famicom Disk System image: FDS titles build on the cycle "
                            "backend only (--cycle-accurate or [game] cycle_accurate = true)\n", rom_path);
            return 1;
        }
        static CycFdsProgram fds_prog;
        if (!fds_program(rom_path, fds_bios_arg, &cfg, &rom, &fds_prog)) return 1;
        bool ok = cyc_codegen_emit(&rom, &cfg, output_prefix, &fds_prog);
        rom_free(&rom);
        return ok ? 0 : 1;
    }
    if (cycle_accurate)
        return cyc_codegen_emit(&rom, &cfg, output_prefix, NULL) ? 0 : 1;

    /* Load annotations sidecar */
    AnnotationTable at = {0};
    {
        char ann_path[512];
        if (cfg.annotations_path[0]) {
            /* game config provided the annotations path */
            snprintf(ann_path, sizeof(ann_path), "%s", cfg.annotations_path);
        } else {
            /* Fall back to <rompath_without_extension>_annotations.csv */
            const char *dot = strrchr(rom_path, '.');
            if (dot) {
                size_t n = (size_t)(dot - rom_path);
                if (n >= sizeof(ann_path) - 20) n = sizeof(ann_path) - 20;
                memcpy(ann_path, rom_path, n);
                strcpy(ann_path + n, "_annotations.csv");
            } else {
                snprintf(ann_path, sizeof(ann_path), "%s_annotations.csv", rom_path);
            }
        }
        if (annotations_load(&at, ann_path))
            printf("[NESRecomp] Annotations: %d entries from %s\n", at.count, ann_path);
    }

    /* Set up coverage collection: discovery hooks see g_active_coverage and
     * deduplicate rejection sites by (bank, addr).  Cleared after the run. */
    static Coverage cov;
    coverage_init(&cov);
    g_active_coverage = &cov;

    /* Find all functions via JSR/RTS graph walk */
    static FunctionList funcs = {0};
    function_finder_run(&rom, &funcs, &cfg);
    printf("[NESRecomp] Found %d functions\n", funcs.count);

    if (!game_path) {
        ensure_output_dir_exists();
        run_iterative_proposal(&rom, output_prefix, &cfg, &funcs);
        emit_game_toml_proposal("game.toml", output_prefix, &rom, &cfg, &funcs, false);
    } else if (proposal_out) {
        emit_game_toml_proposal(proposal_out, output_prefix, &rom, &cfg, &funcs, true);
    }

    /* Remove clearly-bogus entries that would cause codegen to reference
     * undefined symbols.  Targets: CONTROL-only with evidence_count <= 1
     * that point to zero-fill (BRK opcode).  These pass function_list_contains
     * but never get emitted as C code by the full emission filter. */
    {
        int dst = 0;
        for (int i = 0; i < funcs.count; i++) {
            const FunctionEntry *fe = &funcs.entries[i];
            bool reject = false;
            if (fe->kind == FUNCTION_KIND_STANDALONE &&
                fe->source_flags == FUNCTION_SOURCE_CONTROL &&
                fe->evidence_count <= 1) {
                /* Check if the target is BRK ($00) — zero-fill */
                int rb = (fe->addr >= 0xC000) ? rom.prg_banks - 1 : fe->bank;
                if (rom_read(&rom, rb, fe->addr) == 0x00)
                    reject = true;
            }
            /* Warn about entries in data regions — may indicate game.toml
             * data_region overlaps with real code */
            if (rom_addr_in_data_region(&cfg, fe->bank, fe->addr))
                printf("[NESRecomp] Warning: function $%04X bank=%d is inside a data_region\n",
                       fe->addr, fe->bank);
            if (!reject)
                funcs.entries[dst++] = funcs.entries[i];
        }
        int removed = funcs.count - dst;
        funcs.count = dst;
        if (removed > 0)
            printf("[NESRecomp] Filtered %d bogus entries before codegen\n", removed);
    }

    /* Load symbol table (optional) */
    SymbolTable symtab = {0};
    if (cfg.symbol_file[0]) {
        /* Resolve symbol_file relative to game.toml directory */
        char sym_path[512];
        if (game_path) {
            const char *slash = NULL;
            const char *p = game_path;
            while (*p) { if (*p == '/' || *p == '\\') slash = p; p++; }
            if (slash) {
                size_t dir_len = (size_t)(slash - game_path) + 1;
                if (dir_len + strlen(cfg.symbol_file) < sizeof(sym_path)) {
                    memcpy(sym_path, game_path, dir_len);
                    strcpy(sym_path + dir_len, cfg.symbol_file);
                } else {
                    strncpy(sym_path, cfg.symbol_file, sizeof(sym_path) - 1);
                }
            } else {
                strncpy(sym_path, cfg.symbol_file, sizeof(sym_path) - 1);
            }
        } else {
            strncpy(sym_path, cfg.symbol_file, sizeof(sym_path) - 1);
        }
        sym_path[sizeof(sym_path) - 1] = '\0';
        if (symbol_table_load(&symtab, sym_path))
            printf("[NESRecomp] Symbols: %d entries from %s\n", symtab.count, sym_path);
        else
            fprintf(stderr, "[NESRecomp] Warning: could not load symbol file '%s'\n", sym_path);
    }

    /* Emit C */
    ensure_output_dir_exists();
    char out_full[256], out_dispatch[256];
    snprintf(out_full,     sizeof(out_full),     "generated/%s_full.c",     output_prefix);
    snprintf(out_dispatch, sizeof(out_dispatch), "generated/%s_dispatch.c", output_prefix);

    if (!codegen_emit(&rom, &funcs, out_full, out_dispatch, &at, &cfg, &symtab)) {
        fprintf(stderr, "[NESRecomp] Code generation failed\n");
        rom_free(&rom);
        function_list_free(&funcs);
        return 1;
    }

    printf("[NESRecomp] Done. Output:\n  %s\n  %s\n", out_full, out_dispatch);

    /* Coverage report: histogram + BRK/JMP-bug walk over emitted functions,
     * combined with discovery-time rejection sites already accumulated. */
    coverage_collect_from_funcs(&rom, &funcs, &cfg, &cov);
    char out_coverage[256];
    snprintf(out_coverage, sizeof(out_coverage), "generated/%s_coverage.txt", output_prefix);
    if (coverage_write_text_report(&cov, &rom, out_coverage)) {
        printf("[NESRecomp] Coverage: %s  (%d functions analyzed, %llu reachable insns,\n"
               "             %d BRK sites, %d JMP (\\$xxFF) sites,\n"
               "             %d illegal-rejected, %d BRK-rejected discovery targets)\n",
               out_coverage,
               cov.analyzed_function_count,
               (unsigned long long)cov.reachable_insn_total,
               cov.brk_site_unique_count,
               cov.jmp_indirect_xxff_site_unique_count,
               cov.rejected_illegal_site_unique_count,
               cov.rejected_brk_site_unique_count);
    } else {
        fprintf(stderr, "[NESRecomp] Warning: failed to write coverage report '%s'\n",
                out_coverage);
    }
    g_active_coverage = NULL;

    rom_free(&rom);
    function_list_free(&funcs);
    annotations_free(&at);
    symbol_table_free(&symtab);
    return 0;
}
