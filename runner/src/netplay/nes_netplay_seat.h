/* The co-op seat point's online half (docs/NETPLAY.md, "Co-op seats").
 *
 * Opt-in: a title whose co-op is a mod feature calls these from its own
 * session key's apply / restore, so every co-op title seats players online
 * the same way instead of each carrying its own copy.
 *
 *   enter: every peer plays `players` seats (one player per instance online),
 *          the occupied-seat capability exchange is required, and this
 *          peer's local binding row follows the feature's "online-input"
 *          choice: "seat" (default: the binding row of this peer's room
 *          seat) or "device1".."device4" (that binding row). The environment
 *          variable NES_NET_INPUT_PLAYER, when set, still decides.
 *   leave: the offline defaults come back (no required capabilities or
 *          player count, the configured binding row).
 *
 * Returns 1 from enter; 0 when the feature is not part of the committed mod
 * plan (the title refuses the room: co-op is what makes the game two-player). */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
int  nes_netplay_seat_point_enter(const char *package, const char *feature, int players);
void nes_netplay_seat_point_leave(void);
#ifdef __cplusplus
}
#endif
