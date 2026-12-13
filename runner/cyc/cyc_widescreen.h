/*
 * cyc_widescreen.h - the engine's Widescreen mod.
 *
 * A title that has widescreen passes WIDESCREEN to nesrecomp_add_cycle_game
 * (and, for its own extra choices, WIDESCREEN_OPTIONS <file> with [[option]]
 * blocks for feature "widescreen"). The engine then stages the package
 * "nesrecomp.widescreen" on the Mods page: feature "Widescreen", on by
 * default, option Aspect = Fit to screen (default), 16:9, 21:9, 32:9; turning
 * the mod off is 4:3. The engine owns the package, its options, their
 * persistence (the mod runtime) and the presented width (cyc_video.h); the
 * title supplies its projection / camera code through one hook:
 *
 *   static void apply(void *ctx, bool on, const char *aspect) { ... }
 *   static const CycWidescreen ws = { apply, NULL };
 *   NES_MOD_CONSTRUCTOR(register_ws) { cyc_widescreen_register(&ws); }
 *
 * apply runs at every activation pass (PLAY, a change in the runtime menu)
 * after the engine has set the video mode: on with the aspect value ("fit",
 * "16-9", "21-9", "32-9"), or off (aspect NULL) to restore the stock picture.
 * The title reads its own extra options with nes_mod_option_value(
 * CYC_WIDESCREEN_PACKAGE, CYC_WIDESCREEN_FEATURE, <id>, ...).
 */
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CYC_WIDESCREEN_PACKAGE "nesrecomp.widescreen"
#define CYC_WIDESCREEN_FEATURE "widescreen"
#define CYC_WIDESCREEN_PLUGIN  "nesrecomp.widescreen"

typedef struct CycWidescreen {
    void (*apply)(void *ctx, bool on, const char *aspect);
    void *ctx;
} CycWidescreen;

/* One title hook; a second registration replaces the first. */
bool cyc_widescreen_register(const CycWidescreen *ws);
/* The NES_VIDEO_* mode for an aspect value; NES_VIDEO_FIT when unknown. */
int  cyc_widescreen_mode(const char *aspect);

#ifdef __cplusplus
}
#endif
