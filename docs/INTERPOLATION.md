# Optional high-refresh presentation

Titles with a qualified snapshot adapter pass `INTERPOLATION` to
`nesrecomp_add_cycle_game`. The engine supplies the optional High Refresh Rate
Mods entry, display matching and an integer target of 60–360 FPS. The existing
`CycHostExtras.present_rate/present_phase/present_from_snapshot` scheduler owns
the display clock; simulation, input and audio keep the original cadence.
High Refresh Rate is enabled by default and matches the display up to 360 FPS;
an existing saved on/off choice is preserved.
High-refresh output releases VSync without changing the saved VSync choice.
Display matching follows the game window's monitor.
When that monitor refreshes a whole number of times per machine frame (within
0.5%: NTSC at 60, 120 or 240 Hz, PAL at 50 or 100 Hz) and the saved VSync
choice is on, VSync instead paces the machine, whether or not High Refresh
Rate is on: each frame is shown for exactly that many refreshes and simulation
runs at the display's rate (NTSC 0.16% slower), so no picture is repeated or
dropped as the clocks drift. The audio bridge's rate control absorbs the
difference. Netplay, fast-forward and menus keep the timer, and so does a
driver whose presents do not wait for VSync. `NESRECOMP_DISPLAY_LOCK=0` turns
it off.

`cyc_interpolation.h` consumes two completed scenes and retains a third capture
slot. A title supplies camera positions, background pixels with a 64-pixel
horizontal guard band and coverage, stable actor identities/roots, completed
sprite pixels, and fixed overlays. The engine interpolates continuous roots
and cameras while retaining completed art, palette and priority. New, retired,
ambiguous or discontinuously moved actors retain completed positions. Changed
scene identity, viewport layout or large camera jumps invalidate the pair.
Ordinary gameplay includes one source frame of visual delay.

Attach the presenter to the merged host extras after registering the title's
callbacks. Start capture at frame begin, compose/capture at frame end, then
complete it with the ordinary picture as fallback. Reset history and capture
the loaded picture after every restore, including rewind and rollback. Only
owned snapshot data is read by the presenter; cartridge helpers, guest RAM,
live CHR and simulation callbacks are never read during fractional presents.
Actor identity metadata and interpolation buffers stay out of canonical state
and peer digests. A title supplies its generation rules and scene boundaries.

The existing TCP interface exposes `interpolation` for enabled state, target,
snapshot and fractional-present counts. It emits no per-frame logs. The first
adapter is Mega Man 2; its existing compositor supplies native and wide views,
co-op views, original pixel art, and fixed health/weapon meters.

Owner review uses `tools/native_review.py MANIFEST.json`, a native selector
for isolated profiles and current-build states. It uses the runtime's pause,
resume, state and capture APIs and records individual Pass, Bug found and
Deferred observations. It starts no game until the owner presses Play and
never decides acceptance itself.
