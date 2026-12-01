/*
 * cyc_recomp.h - included by NESRecomp --cycle-accurate output
 * (<prefix>_cyc.c and its per-bank <prefix>_cyc_bNN.c files).
 *
 * Generated code performs each instruction's CPU cycles through cpu6502.h;
 * see recompiler/src/cyc_codegen.c.
 */
#pragma once
#include "cpu6502.h"
#include "cyc_hooks.h"

/* One compiled view of the cartridge: the instructions of one 4KB PRG bank as
 * mapped in one of the CPU's eight 4KB slots. A block folds the ROM bytes at
 * its address to constants, so it is only valid while that bank is the one
 * the mapper has there - which is what the generated dispatch checks, using
 * hw_prg_bank4(). NROM has one fixed bank per slot and never leaves it. */
typedef struct {
    const uint8_t *bits;            /* 0x2000 bits: which offsets start an instruction */
    void (*const *chunks)(void);    /* one function per 1KB, 0 where nothing is compiled */
} CycNativeView;

/* Provided by the generated umbrella file. */
extern const char    *cyc_native_program_name;
/* game.toml [game] name: the title players see, or NULL (then the program name). */
extern const char    *cyc_native_display_name;
extern const uint32_t cyc_native_prg_hash;
extern const uint32_t cyc_native_cart_hash;
/* FDS programs (mapper 20): the BIOS CRC32 the compiler verified against
 * bios/disksys.toml, and game.toml's [fds] bios and image, resolved to
 * absolute paths at compile time as the host's defaults. 0 / NULL for
 * cartridges. */
extern const uint32_t cyc_native_fds_bios_crc32;
/* ROM addresses compiled as full bus cycles for a board's address observation
 * (cpu6502.h cpu_fetch_rom_observed): the FDS BIOS's disk-ID anchor fetch and
 * operand read. The host admits native intervals on the RAM Adapter only when
 * the anchor it finds is listed (cyc_core.h CycFdsHle.id_check_observed). */
extern const uint16_t cyc_native_observed_reads[];
extern const unsigned cyc_native_observed_read_count;
extern const char    *cyc_native_fds_bios_path;
extern const char    *cyc_native_fds_image_path;
/* game.toml [fds] hle: the HLE axes the program asks for by default (a list
 * common/nes_fds_hle.h parses), or NULL. */
extern const char    *cyc_native_fds_hle;
/* game.toml [game] console: the host's default output stage, a CycConsole
 * (0 = the board's default, 1 = nes, 2 = famicom); --console overrides it. */
extern const uint8_t  cyc_native_console;
bool cyc_native_has(uint16_t addr);
#if NESRECOMP_NATIVE_PRG_GUARDS
bool cyc_native_prg_guard_available(void);
#endif
/* Union of opcode and operand bytes over every compiled ROM bank/slot view. */
bool cyc_native_prg_code_byte(uint32_t offset);
void cyc_native_run(void);

/* One compiled view of code in RAM: instructions compiled from one known
 * image of RAM (a disk file at its load address, or a snapshot a run
 * captured), grouped by static control flow within one 1KB chunk. The block
 * folds its instructions' own bytes to constants and nothing else, so it is
 * valid exactly while RAM holds those bytes: the dependency runs below. The
 * scheduler (cyc_ramview.c) enters it only while that holds, keeping the
 * answer current by watching writes to every byte a view folds; a block that
 * stores to a byte some validated view folds returns (cyc_ram_code_dirty).
 * Addresses are CPU RAM $0000-$07FF (not the stack page) and, on the FDS,
 * PRG RAM $6000-$DFFF. */
typedef struct {
    void (*fn)(void);               /* runs from cpu.pc, one of entries */
    const uint16_t *entries;        /* instruction starts, ascending */
    const uint16_t *runs;           /* dependency: (address, length) pairs */
    const uint8_t  *bytes;          /* what the runs must hold, concatenated */
    uint16_t entry_count, run_count;
    uint32_t hash;                  /* FNV-1a of addresses and bytes: the view's identity */
    uint32_t image;                 /* FNV-1a of the image it was compiled from (base, bytes) */
} CycRamView;

/* Provided by the generated umbrella file (cyc_native_ram_view_count may be 0). */
extern const CycRamView *const cyc_native_ram_views[];
extern const uint32_t cyc_native_ram_view_count;
/* Set by the write watch when a store changes a byte that a validated RAM
 * view folds; cleared by the scheduler before it enters a view. Compiled RAM
 * code tests it after every store that can reach such a byte. */
extern uint8_t cyc_ram_code_dirty;

/* A game.toml [[mod_function_hook]] site (cyc_hooks.h): the plugin id (NULL:
 * plugins register by address), the address, and the content key memory must
 * hold there for the site to fire: the CRC-32 of the len bytes from the
 * address (len 0: none, a fixed ROM slot). */
typedef struct {
    const char *id;
    uint16_t    addr;
    uint8_t     len;
    uint32_t    crc32;
} CycHookSite;

/* Provided by the generated umbrella file (the count may be 0). */
extern const CycHookSite cyc_native_hook_sites[];
extern const uint32_t    cyc_native_hook_site_count;

/* Multi-image builds (runner/cyc/project.cmake nesrecomp_add_cycle_image): one
 * executable carries the compiled program of every regional dump of a game.
 * Each program is compiled under its own symbol prefix (CYC_PROGRAM_UNIT is
 * defined in its files, which keep the plain names above); the host reaches
 * the program the loaded image selects through cyc_native_program, so every
 * cyc_native_* name below refers to it. The region is the image's own. */
typedef struct {
    const char *image;              /* the image's name in the build (e.g. "usa", "eu") */
    int region;                     /* CycRegion of the image, or -1: the cartridge decides */
    const char *const *program_name, *const *display_name;
    const uint32_t *prg_hash, *cart_hash, *fds_bios_crc32;
    const uint16_t *observed_reads;
    const unsigned *observed_read_count;
    const char *const *fds_bios_path, *const *fds_image_path, *const *fds_hle;
    const uint8_t *console;
    bool (*has)(uint16_t addr);
    bool (*prg_guard_available)(void);
    bool (*prg_code_byte)(uint32_t offset);
    void (*run)(void);
    const CycRamView *const *ram_views;
    const uint32_t *ram_view_count;
    const CycHookSite *hook_sites;
    const uint32_t *hook_site_count;
} CycNativeProgram;
#if defined(CYC_MULTI_PROGRAM) && !defined(CYC_PROGRAM_UNIT)
/* The build's programs (generated by project.cmake); the first is the
 * primary image, selected until an image is loaded. */
extern const CycNativeProgram *const cyc_native_programs[];
extern const unsigned cyc_native_program_count;
extern const CycNativeProgram *cyc_native_program;
/* Select the program compiled from the PRG with this FNV-1a; false (and the
 * selection unchanged) when no program was. */
bool cyc_native_program_select(uint32_t prg_hash);
#define cyc_native_program_name        (*cyc_native_program->program_name)
#define cyc_native_display_name        (*cyc_native_program->display_name)
#define cyc_native_prg_hash            (*cyc_native_program->prg_hash)
#define cyc_native_cart_hash           (*cyc_native_program->cart_hash)
#define cyc_native_fds_bios_crc32      (*cyc_native_program->fds_bios_crc32)
#define cyc_native_observed_reads      (cyc_native_program->observed_reads)
#define cyc_native_observed_read_count (*cyc_native_program->observed_read_count)
#define cyc_native_fds_bios_path       (*cyc_native_program->fds_bios_path)
#define cyc_native_fds_image_path      (*cyc_native_program->fds_image_path)
#define cyc_native_fds_hle             (*cyc_native_program->fds_hle)
#define cyc_native_console             (*cyc_native_program->console)
#define cyc_native_has(addr)           (cyc_native_program->has(addr))
#define cyc_native_prg_guard_available() (cyc_native_program->prg_guard_available())
#define cyc_native_prg_code_byte(off)  (cyc_native_program->prg_code_byte(off))
#define cyc_native_run()               (cyc_native_program->run())
#define cyc_native_ram_views           (cyc_native_program->ram_views)
#define cyc_native_ram_view_count      (*cyc_native_program->ram_view_count)
#define cyc_native_hook_sites          (cyc_native_program->hook_sites)
#define cyc_native_hook_site_count     (*cyc_native_program->hook_site_count)
#endif
