# Shared Mega Man family content

Code that several Mega Man titles use and that is not engine mechanism. It is
kept out of `runner/cyc` (the engine core): no engine target compiles it, and a
title gets it only by asking (`megaman.cmake`, `nesrecomp_megaman_content`).

| Piece | Files | Used by |
|---|---|---|
| `PROTOMAN_ATLAS` | `cyc_protoman_atlas.[ch]`: Proto Man poses cut from the title's own credited package art (no art here) | Mega Man, Mega Man 3, 4, 5, 6 |
| `MM4_BACKPORTS` | `cyc_mm4_donor.[ch]` (the player's Mega Man 4 (USA) image, verified, kept in memory, never stored), `cyc_mm4_charge_data.[ch]` (charge-shot tiles and constants read from it), `cyc_mm4_audio.[ch]` (its sound-effect driver as an audio overlay) | Mega Man, Mega Man 3 |

Mega Man 2 carries the original implementation of the backports in its own
repository (`src/mm2_bp_*`); this copy is the version later made independent of
any one game's RAM for the other titles.

`tests/` holds two fixture programs that need a Mega Man 4 (USA) image to run
(`test_mm4_audio.c`, `test_mm4_charge_data.c`); they are not built by default.
