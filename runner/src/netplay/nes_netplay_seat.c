/* The co-op seat point's online half (nes_netplay_seat.h). */
#include "nes_netplay_seat.h"
#include "nes_netplay.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if NESRECOMP_ENABLE_MODS
#include "mod_runtime.h"
#endif

static int binding_row(const char *package, const char *feature)
{
    char input[16] = "seat";
#if NESRECOMP_ENABLE_MODS
    if (!nes_mod_option_value(package, feature, "online-input", input, sizeof input))
        snprintf(input, sizeof input, "seat");
#else
    (void)package; (void)feature;
#endif
    if (!strncmp(input, "device", 6) && input[6] >= '1' && input[6] <= '4' && !input[7])
        return input[6] - '1';
    return nes_netplay_local_slot();
}

int nes_netplay_seat_point_enter(const char *package, const char *feature, int players)
{
#if NESRECOMP_ENABLE_MODS
    if (!nes_mod_feature_selected(package, feature)) {
        fprintf(stderr, "[netplay] turn on %s / %s in Mods before opening or joining a room\n", package, feature);
        return 0;
    }
#endif
    if (!getenv("NES_NET_INPUT_PLAYER"))
        nes_netplay_set_input_player(binding_row(package, feature));
    nes_netplay_require_capabilities(1);
    nes_netplay_require_player_count(players);
    return 1;
}

void nes_netplay_seat_point_leave(void)
{
    nes_netplay_require_capabilities(0);
    nes_netplay_require_player_count(0);
    nes_netplay_set_input_player(-1);
}
