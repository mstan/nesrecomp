/*
 * cyc_session.h - what both cycle hosts (headless cyc_host.c, the window
 * cyc_sdl.c) do around the machine for a game's own additions:
 *
 *   - the game's extras (cyc_host_extras.h) and its developer command-line
 *     options, parsed with the host's and applied after mods activate;
 *   - the mod package runtime (runner/include/mod_runtime.h), in every
 *     windowed game (headless: nesrecomp_add_cycle_game MODS): the catalog under
 *     <exe>/mods in the window (the launcher's Mods screen edits it), and only
 *     with --mods-root DIR headless (runs stay reproducible without it); PLAY
 *     commits the selection against the chosen image and activates the
 *     selected trusted plugins;
 *   - binding the plugins that registered at hook sites (cyc_hooks.h), which
 *     refuses to start on a registration no site declares.
 *
 * Without mods and extras every call here does nothing.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "cyc_host_extras.h"

#ifdef __cplusplus
extern "C" {
#endif

const CycHostExtras *cyc_session_extras(void);

/* argv[*i] is one of the game's options: take it (and its value, advancing
 * *i) and return true; *bad when its value is missing. */
bool cyc_session_take_option(int argc, char **argv, int *i, bool *bad);
void cyc_session_print_options(FILE *f);
/* The game's options this run took, as "OPTION --name [value]" lines (the
 * diagnostic replay records them so playback runs the same game). */
size_t cyc_session_taken_options(char *out, size_t cap);
extern uint32_t cyc_session_mods_revision;

/* The mod catalog (root NULL: none this run). False only for a catalog that
 * cannot be read. */
bool cyc_session_mods_init(const char *root, char *err, size_t err_len);
bool cyc_session_mods_enabled(void);
/* recomp-ui's RecompLauncherCModProvider for the launcher, or NULL. */
const void *cyc_session_mods_provider(void);
/* Commit the selection for this image and activate its plugins (reset
 * callbacks first). `online`: this boot is a netplay match (the host's
 * prepared configuration), so the commit runs the selection the lobby
 * settled, a host's set adopted for the session included, and never
 * persists it; offline it is PLAY's commit of the player's own selection. */
/* `committed` runs once the selection is settled and before any plugin starts:
 * the host inserts the cartridge an HD pack brings. */
bool cyc_session_mods_start(const char *image_path, bool online, bool (*committed)(char *err, size_t err_len),
                            char *err, size_t err_len);
/* Activate the committed plugins again after the selection changed in the
 * running game (the runtime menu's Mods rows). */
void cyc_session_mods_reapply(void);

/* Prepare game options before offering a lobby configuration. Repeated calls
 * before the same boot are harmless; start also calls this for offline play. */
bool cyc_session_prepare_options(void);
/* After power-on, before the first frame: bind hook plugins and invoke the
 * game's power_on. False: do not run. */
bool cyc_session_start(void);
#ifdef CYC_SLOWDOWN_LINES
/* A developer command-line selection takes precedence across restores. */
void cyc_session_override_budget(int lines);
#endif
/* Before every frame: the game's frame_begin. */
void cyc_session_frame_begin(void);
void cyc_session_input(uint8_t buttons[2]);
/* Publish all logical seats before input/frame callbacks. Physical NES ports
 * still consume only the first two bytes. Other seats are for trusted mods. */
void cyc_session_logical_input(const uint8_t *buttons, unsigned seats);
void cyc_session_game_input(const uint32_t *buttons, unsigned seats);
unsigned cyc_session_audio_rate(unsigned fallback);
/* Channels worth playing: two when the HD pack has stereo tracks, else one. */
unsigned cyc_session_audio_channels(void);
/* rate is the actual producer/device rate, including negotiated SDL changes.
 * samples holds count mono ones and has room for count times channels, which it
 * holds interleaved on return. */
void cyc_session_audio_mix(int16_t *samples, size_t count, unsigned channels, unsigned rate);
/* True while a PCM overlay consumes every produced sample (see cyc_core.h
 * cyc_audio_output_unobserved). */
bool cyc_session_audio_consumers(void);
void cyc_session_event(const void *event, int player);
/* After every frame: a new picture to present, then the game's frame_end. */
void cyc_session_frame_end(void);
/* After a save state replaced the machine. */
void cyc_session_state_loaded(void);

#ifdef __cplusplus
}
#endif
