#pragma once

#include <stdint.h>

#ifdef __cplusplus
#include <filesystem>
#include <string>

#if defined(RECOMP_LAUNCHER)
#include "recomp_launcher.h"
#endif

namespace NESRecomp {

/*
 * Initialize the package catalog rooted at <exe>/mods for one verified game.
 * The ROM digest is the canonical lowercase CRC32 of the payload after the
 * 16-byte iNES header.
 */
bool mod_runtime_initialize(const std::filesystem::path& root,
                            const std::string& game_id,
                            const std::string& rom_crc32,
                            std::string* error = nullptr);

/*
 * Resolve staged feature selections, validate the selected stock ROM, persist
 * state, and prepare the trusted-plugin activation plan.
 */
bool mod_runtime_commit(const std::filesystem::path& rom_path = {},
                        std::string* error = nullptr);

/* Invoke the trusted, statically linked plugins selected by the committed plan. */
void mod_runtime_activate_plugins();

#if defined(RECOMP_LAUNCHER)
const ::RecompLauncherCModProvider* mod_runtime_launcher_provider();
#endif

}  // namespace NESRecomp
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*NESModActivationCallback)(void);

/*
 * Optional: let the game define what "the same ROM" means for package targets, in place of the default (the CRC32
 * of every byte after the iNES header). A game whose ROM legitimately varies byte for byte between builds it still
 * considers "the same" (e.g. a translation patch that only changes text/font banks) sets one: it receives the
 * selected file's path and must write an 8-digit lowercase hex identity into out (9 bytes incl. NUL) and return 1,
 * or return 0 if the file is not a supported image. Register from a NES_MOD_CONSTRUCTOR.
 */
typedef int (*NESModRomIdentityFn)(const char* rom_path, char out[9]);
void nes_mod_set_rom_identity(NESModRomIdentityFn fn);

struct RecompLauncherCModProvider;

int nes_mod_runtime_initialize_c(const char* root,
                                 const char* game_id,
                                 const char* rom_crc32);
int nes_mod_runtime_commit_c(const char* rom_path);
/* Multi-image builds: point the catalog's target identity at the image that is
 * actually loaded, so its [[target]] lists decide which images a package
 * serves. Call before commit; a no-op when the identity already matches. */
int nes_mod_runtime_retarget_c(const char* rom_path);
/* Netplay: commit the selection (the player's own, or the host's set adopted
 * for this session with nes_mod_runtime_adopt_set_c) exactly as PLAY does,
 * without writing it to the persisted offline selection. */
int nes_mod_runtime_commit_netplay_c(const char* rom_path);

/* ---- mods in netplay ------------------------------------------------------
 * Peers run the same build; what may differ is the mod selection. The
 * canonical "effective set" names it: one line per enabled feature,
 * "<package>@<version>/<feature> <option>=<value> ...\n" (packages and options
 * sorted), "(none)\n" when nothing is enabled. The lobby carries it so a guest
 * can adopt the host's set; the session configuration seal carries the
 * committed set's identity (nes_mod_runtime_committed_identity_c), so two
 * peers whose mods differ never start a match as if they matched. */
#define NES_MODSET_OK       0
#define NES_MODSET_MISSING  1   /* a package the set names is not installed */
#define NES_MODSET_VERSION  2   /* installed, but not at that version */
#define NES_MODSET_OPTION   3   /* everything exists; the selection differs */
#define NES_MODSET_TOO_BIG  4

/* The effective set of the current selection; returns its full length
 * (>= cap means truncated). */
int nes_mod_runtime_effective_set_c(char* out, uint32_t cap);
/* SHA-256 (64 hex) over the effective set committed by the last successful
 * commit and the content of every package it names; "" before a commit.
 * nes_mod_runtime_offer_identity_c: the same over the current selection. */
int nes_mod_runtime_committed_identity_c(char* out, uint32_t cap);
int nes_mod_runtime_offer_identity_c(char* out, uint32_t cap);
/* NES_MODSET_OK when the current selection's set equals `want`. */
int nes_mod_runtime_check_set_c(const char* want, char* reason, uint32_t cap);
/* Make `want` the selection for the coming netplay session (nothing is
 * written to the persisted offline selection). NES_MODSET_OK on success;
 * nothing changes on failure. nes_mod_runtime_end_temporary_c restores the
 * player's own selection; an offline commit does that too. */
int nes_mod_runtime_adopt_set_c(const char* want, char* reason, uint32_t cap);
void nes_mod_runtime_end_temporary_c(void);

/* Lobby rows: one per package that contributes enabled features (plan), or
 * one per installed (id, version) (installed). Ids and versions are never
 * truncated: a row that would not fit is left out. */
typedef struct NesModPkgRow {
    char id[96];
    char version[32];
    char name[64];
    char features[192];
} NesModPkgRow;
int nes_mod_runtime_plan_rows_c(NesModPkgRow* out, int max);
int nes_mod_runtime_installed_rows_c(NesModPkgRow* out, int max);
/* 1 installed at `version` (NULL/"" = any), 0 another version, -1 absent. */
int nes_mod_runtime_have_package_c(const char* package_id, const char* version,
                                   char* name, uint32_t name_cap);
/* Features of the selected `package_id` whose required owner file is not
 * provided, comma-separated; returns how many. */
int nes_mod_runtime_missing_files_c(const char* package_id, char* out, uint32_t cap);
/* Peer-to-peer transfer (recomp_net/lobby_client.h): pack an installed
 * package as a .nesmod archive with its SHA-256; install one after checking
 * the digest. Both return 1 on success. */
int nes_mod_runtime_export_package_c(const char* package_id, const char* version,
                                     uint8_t** out, uint32_t* out_len,
                                     char* sha256_hex, uint32_t sha_cap,
                                     char* err, uint32_t err_cap);
void nes_mod_runtime_free_blob_c(uint8_t* blob);
int nes_mod_runtime_install_blob_c(const uint8_t* data, uint32_t len,
                                   const char* expect_sha256,
                                   char* installed_id, uint32_t id_cap,
                                   char* installed_ver, uint32_t ver_cap,
                                   char* err, uint32_t err_cap);
/* 1 when a feature is enabled in the player's offline SELECTION. */
int nes_mod_feature_selected(const char* package_id, const char* feature_id);
/* 1 when the catalog carries this feature (installed and loaded), enabled or not. */
int nes_mod_feature_present(const char* package_id, const char* feature_id);
void nes_mod_runtime_activate_plugins_c(void);
const struct RecompLauncherCModProvider*
nes_mod_runtime_launcher_provider_c(void);
const char* nes_mod_runtime_last_error_c(void);

/*
 * Register a trusted implementation. A .nesmod archive may select only this
 * stable id; archives never provide native code, symbols, or library paths.
 */
int nes_mod_register_activation_plugin(const char* id,
                                       NESModActivationCallback callback);

/*
 * Register game-owned stock policy. Reset callbacks run before active plugins,
 * so disabling a feature reliably restores stock behavior every launch.
 */
int nes_mod_register_reset_callback(NESModActivationCallback callback);

/* A trusted plugin that cannot run in an online session (state outside the
 * rollback machine, local timing) registers itself, at construction, with why.
 * Online sessions then leave out every feature that selects it (and any that
 * requires such a feature) for that session only: the player's selection is
 * kept, every peer leaves out the same, the session is never refused, and
 * nes_mod_runtime_left_out_c() names what was left out (also logged). */
int nes_mod_register_local_only_plugin(const char* plugin_id, const char* why);
const char* nes_mod_runtime_left_out_c(void);
/* Older form: a request made while the plugin activates. It comes too late
 * to leave the feature out (the session has agreed its set by then), so an
 * online session only logs it and the feature stays on; register instead.
 * Requests are cleared before each activation pass. */
void nes_mod_set_local_only(const char* name, int required);
const char* nes_mod_local_only_reason(void);

/* Read a persisted option for an active trusted plugin. Returns fallback when
 * the package, feature, option, or integer value is unavailable. */
int nes_mod_get_option_int(const char* package_id,
                           const char* feature_id,
                           const char* option_id,
                           int fallback);

/*
 * Read the committed value of one of this package's declared options, as the
 * player left it in the launcher (or the manifest default when untouched).
 * Writes a NUL-terminated string into `out` and returns 1; returns 0 with
 * out[0] = '\0' when the plan is not committed, the ids do not resolve, or the
 * value does not fit — the caller then applies its own default rather than
 * treating an empty string as a selection.
 *
 * Why this exists: the manifest schema already carries typed, validated,
 * launcher-rendered, persisted options ([[option]] boolean/choice/integer),
 * and nes_mod_get_option_int can read the integer ones, but a choice value had
 * no accessor at all — so a parameterised feature had to be modelled as one
 * feature per value. This closes that gap: one feature, one option, the plugin
 * reads what was chosen. Mirrors psx_mod_option_value in psxrecomp.
 *
 * Prefer when_option/when_value on [[plugin]] when the choice merely selects
 * which implementation runs; use this when the plugin must act on the value.
 *
 * Ids are passed explicitly because registration is by plugin id alone and the
 * activation callback carries no package/feature context.
 */
int nes_mod_option_value(const char* package_id,
                         const char* feature_id,
                         const char* option_id,
                         char* out,
                         uint32_t out_size);

/*
 * Return the path selected for a required external ROM, but only when that
 * exact package/feature/resource is part of the successfully committed
 * trusted-plugin plan. The resource is revalidated at commit time; pending
 * launcher selections and resources belonging to inactive features are never
 * exposed. Returns NULL before a successful commit or when the ids do not
 * name a committed resource. The returned storage belongs to the runtime and
 * remains valid until the next runtime initialize/commit operation.
 *
 * This exposes a path only. Plugins open the owner-supplied file themselves;
 * the mod runtime never supplies ROM bytes.
 */
/* Trusted title adapters may inspect a manifest-verified local source during
 * netplay setup without activating a mod plan. This force-verifies the current
 * selection; adapters seal content hashes and retain their own immutable data
 * before admission. No paths or source bytes belong in the session wire image. */
const char* nes_mod_netplay_external_rom_path(const char* package_id,
                                              const char* feature_id,
                                              const char* resource_id);
const char* nes_mod_external_rom_path(const char* package_id,
                                      const char* feature_id,
                                      const char* resource_id);

/* Read a file its own package ships (a patch, a table) into memory, for a
 * trusted plugin of a package in the committed plan: `relative` is a path
 * under the installed package's folder (no parent, absolute or linked parts).
 * Game data never goes into the program; a plugin that needs a creator's file
 * reads it from its package here. Returns 1 and a buffer the caller frees
 * with nes_mod_runtime_free_blob_c, or 0 (nes_mod_runtime_last_error_c says
 * why when the file is missing or unreadable). */
int nes_mod_read_package_file(const char* package_id, const char* relative,
                              uint8_t** out, uint32_t* out_len);

typedef struct NESModHdNativeArea {
    unsigned x0, y0, x1, y1;  /* Half-open bounds at native resolution. */
} NESModHdNativeArea;

/* A title may present a specific revision of authored artwork over its
 * original cartridge. The descriptor and strings have static lifetime. */
/* Two rooms scroll through the picture. Places are name-table positions, x
 * 0-511 and y 0-479, as the picture shows them this frame. */
typedef struct NESModHdRoomChange {
    unsigned first_row;       /* the first line that scrolls, under a status bar */
    unsigned room_address;    /* CPU address where the pack's conditions read the room */
    uint8_t (*room)(unsigned x, unsigned y);  /* the room shown at a place */
    /* The background tile and palette number the game will bring to a place it
     * may not have drawn yet, or 0. */
    int (*coming_tile)(unsigned x, unsigned y, uint8_t *tile, uint8_t *palette);
} NESModHdRoomChange;

typedef struct NESModHdArtworkProvider {
    const char *id;
    const char *game_id;
    const char *rom_crc32;
    const char *rules_sha1;
    int (*native_area)(NESModHdNativeArea *area);
    /* Optional: artwork made for a patched cartridge names the patch's tiles.
     * Returns the 16 pattern bytes whose art a background or sprite tile of the
     * original cartridge uses (static lifetime), or NULL for the tile's own. */
    const uint8_t *(*art_pattern)(const uint8_t pattern[16]);
    /* Optional: the pack's tileAtPosition conditions name places in the patched
     * game's picture. Moves a place to where the original cartridge shows the
     * same thing. */
    void (*tile_position)(int *x, int *y);
    /* Optional: nonzero while the pack holds its background layers still
     * although the original game's picture moves. The background tiles from
     * line *first_row down then keep the picture the hold began with. */
    int (*held_background)(unsigned *first_row);
    /* Optional: nonzero from the start to the end of a room change, with
     * *change filled in. The pack's tile rules then see each background tile in
     * its own room: a condition on the room, and tileNearby places that are
     * still or already out of view. */
    int (*room_change)(NESModHdRoomChange *change);
} NESModHdArtworkProvider;
int nes_mod_register_hd_artwork_provider(const NESModHdArtworkProvider *provider);

/* One framework HD pack selected by the successfully committed Mods plan.
 * Storage remains valid until initialize/commit. NULL means stock graphics.
 * The fingerprint identifies the package, assets and presentation provider. */
typedef struct NESModHdPack {
    const char *directory;
    uint8_t fingerprint[20];
    const NESModHdArtworkProvider *artwork_provider;
    /* Validated, owned PRG + CHR bytes for the loaded cartridge only.
     * The original image is never rewritten or replaced as a build input. */
    const uint8_t *patched_payload;
    const uint8_t *original_payload;
    uint32_t payload_size;
    /* Instead of a payload, when the pack's patch gives the cartridge another
     * size or header: the complete patched iNES image, for this session only. */
    const uint8_t *patched_image;
    uint32_t image_size;
} NESModHdPack;
const NESModHdPack *nes_mod_hd_pack(void);
/* A running cartridge keeps its pack/patch until the next launch. */
void nes_mod_lock_hd_pack(void);
/* Trusted content plugins lock boot-time selections after loading their data.
 * The launcher remains editable next run; in-game controls are read-only. */
void nes_mod_lock_feature(const char *package_id, const char *feature_id);
int nes_mod_feature_requires_restart(const char *package_id, const char *feature_id);

#if defined(_MSC_VER)
#pragma section(".CRT$XCU", read)
#if defined(_M_IX86)
#define NES_MOD_LINKER_PREFIX "_"
#else
#define NES_MOD_LINKER_PREFIX ""
#endif
#define NES_MOD_CONSTRUCTOR(name)                                           \
    static void __cdecl name(void);                                         \
    __pragma(comment(linker, "/include:" NES_MOD_LINKER_PREFIX               \
                     #name "_constructor"))                                  \
    __declspec(allocate(".CRT$XCU"))                                        \
    void (__cdecl* name##_constructor)(void) = name;                        \
    static void __cdecl name(void)
#elif defined(__GNUC__) || defined(__clang__)
#define NES_MOD_CONSTRUCTOR(name)                                           \
    static void name(void) __attribute__((constructor));                    \
    static void name(void)
#else
#error "NES mod plugin registration needs a supported constructor mechanism"
#endif

#ifdef __cplusplus
}
#endif
