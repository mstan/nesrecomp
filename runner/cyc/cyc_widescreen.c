/* cyc_widescreen.c - see cyc_widescreen.h. */
#include "cyc_widescreen.h"
#include "cyc_video.h"

#include <stdio.h>
#include <string.h>

#ifndef NESRECOMP_ENABLE_MODS
#define NESRECOMP_ENABLE_MODS 0
#endif
/* Set by nesrecomp_add_cycle_game(... WIDESCREEN): this title has widescreen. */
#ifndef CYC_ENGINE_WIDESCREEN
#define CYC_ENGINE_WIDESCREEN 0
#endif
#if NESRECOMP_ENABLE_MODS && CYC_ENGINE_WIDESCREEN
#include "../include/mod_runtime.h"
#endif

static CycWidescreen s_ws;

bool cyc_widescreen_register(const CycWidescreen *ws)
{
    if (!ws || !ws->apply) return false;
    s_ws = *ws;
    return true;
}

int cyc_widescreen_mode(const char *aspect)
{
    if (aspect && !strcmp(aspect, "16-9")) return NES_VIDEO_16_9;
    if (aspect && !strcmp(aspect, "21-9")) return NES_VIDEO_21_9;
    if (aspect && !strcmp(aspect, "32-9")) return NES_VIDEO_32_9;
    return NES_VIDEO_FIT;
}

#if NESRECOMP_ENABLE_MODS && CYC_ENGINE_WIDESCREEN
/* Every activation pass starts from the 4:3 picture; the mod, when selected,
 * then widens it. */
static void widescreen_reset(void)
{
    cyc_video_set_mode(NES_VIDEO_STOCK);
    if (s_ws.apply) s_ws.apply(s_ws.ctx, false, NULL);
}

static void widescreen_activate(void)
{
    char aspect[16] = "fit";
    nes_mod_option_value(CYC_WIDESCREEN_PACKAGE, CYC_WIDESCREEN_FEATURE, "aspect", aspect, sizeof aspect);
    cyc_video_set_mode(cyc_widescreen_mode(aspect));
    if (s_ws.apply) s_ws.apply(s_ws.ctx, true, aspect);
    else fprintf(stderr, "[Mods] Widescreen is on but this program registered no widescreen hook\n");
}

NES_MOD_CONSTRUCTOR(register_engine_widescreen)
{
    if (!nes_mod_register_reset_callback(widescreen_reset) ||
        !nes_mod_register_activation_plugin(CYC_WIDESCREEN_PLUGIN, widescreen_activate))
        fprintf(stderr, "[Mods] Failed to register the engine Widescreen plugin\n");
}
#endif
