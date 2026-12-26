# NESRecomp mod packages and trusted plugins

Every windowed cycle game (`nesrecomp_add_cycle_game`) has the package runtime
and the Mods screen with no option. Packages target its game id: `GAME_ID "my-game"`
when the call names one, else game.toml `[game] output_prefix`, else the
target's name (lower case, `-` for other characters); configure prints which.
`MODS` is still accepted, and gives a headless target the runtime. Add
`HD_PACKS` to that call to provide the framework's shared HD pack plugin.

## Mesen HD pack features

Content-free support packages should use the shared native import recipe:

```toml
[[hd_pack]]
feature = "hd-pack"
source = "mesen"
resource_id = "source-pack"
label = "Mesen HD pack download"
description = "Select your original downloaded ZIP."
```

The owning feature gets a normal Mods **Select file** control. The player
selects the original outer ZIP, a direct pack ZIP, or an extracted `hires.txt`.
The native runtime discovers one pack by `hires.txt`, reads nested ZIPs in
place, preserves creator notices, and imports the files the game loads
(`hires.txt`, PNG, OGG, IPS) of only the chosen pack into a private
`mods/imports` cache. Editor files in a pack are left out, whatever their size.
A `hires.txt` without its pictures is no pack. When a download holds several
packs, `rules_sha1` in the recipe names the wanted one: the SHA-1 of its
`hires.txt`, or several separated by commas in order of preference. The `.nesmod` contains the recipe alone, without creator
textures, audio, IPS or ROM bytes. `tools/package_recipe.py` packages such a
manifest without adding any files. No Python is needed by players.

At Play, the runtime checks any `<supportedRom>` declaration against the
selected original ROM. Pack identity includes all imported assets. Cycle saves
verify that identity and the running game keeps its selected pack until restart.
Downloads may declare an IPS patch for each original revision; the one naming
the selected ROM's SHA-1 applies. Its original-image identity, records and
expected result are validated in owned memory before any loaded cartridge
bytes change. A patch that keeps the cartridge's size and header is an overlay:
the game's own program runs with its bytes changed under a guard. A conflicting earlier cartridge write rejects
the transaction without overwriting that write. The original image stays
read-only and remains the recompilation input. Patched instructions still need
native execution coverage; an accepted overlay is not proof of that coverage.
A patch that gives the cartridge another size or board makes a cartridge of its
own (`NESModHdPack.patched_image`). The host inserts it before power-on, keeps
its battery RAM in a save file of its own (`<rom>.hd.sav`), and connects the
Mesen audio registers such patches drive. A title compiles it with
`nesrecomp_add_cycle_image(... OVERLAY)` from the builder's own pack; a build
without that program runs it on the interpreter and says so. Title hooks that
know the original's addresses must check `nes_mod_hd_pack()->patched_image`.
Native guards retain unchanged compiled chunks. If execution reaches modified
ROM without a validated native view, the runtime reports its PC and PRG bank
once and runs those instructions on the interpreter over the modified image,
counting them (`cyc_run_overlay_interp_*`); the game keeps running. Data-only
overlays and cheat read substitutions keep native clock intervals: native ROM
reads take the live byte. A native hook or provider can still supply faster
behavior without rejecting the underlying cartridge or RAM write.
The local cache reference persists independently of the download path, so the
original ZIP can be removed after import. An import is bounded to 256 MiB of
game files, 4096 entries in each archive and three ZIP levels, and staging is
removed on failure.

Other titles use this same recipe with their own target/feature metadata;
there are no title-specific archive filenames in the importer. Existing
self-contained local HD packages remain supported as described below.

HD packs use the same installation, feature selection and persisted state as
other Mods. They are disabled by default in archives made by the importer.
The common cycle host loads their assets and presents the real PPU's recorded
tiles; games do not need HD-specific frame or activation callbacks.

```toml
[[feature]]
id = "hd-pack"
name = "HD textures"
group = "Display"
default_enabled = false
exclusive_group = "display-mode"

[[hd_pack]]
feature = "hd-pack"
directory = "pack"
```

`directory` is relative to the installed package root and contains `hires.txt`
and the creator's assets. The runtime refuses parent or absolute paths, links,
missing files, multiple selected HD packs and unsupported executables.

Pack identity includes package, version, target and all pack files. Installed
folders can move with the executable while retaining the same identity.
Select a pack in the launcher before starting; the running game's menu makes
HD and conflicting display modes read-only until the next launch. HD packs
currently require local play. Game display plugins that cannot combine with
HD presentation must use the same `display-mode` exclusion group.

Create a local archive from an existing pack:

```sh
python tools/package_hdpack.py --pack "/path/to/pack" --rom "/path/to/stock.nes" --game-id "my-game" --id "my-game.hd" --name "HD textures" --author "Original creator" --license "Original pack terms" --notice "/path/to/original-readme.txt" --out "my-game-hd.nesmod"
```

The packaging tool validates the original ROM and bundles the local assets and
creator notices. It validates IPS overlays in memory and includes their records
and expected result identity, without writing a modified ROM. Install the
archive through **Mods**, then enable its feature.
The older folder/config adapter remains for explicit legacy integrations.
[HDPACK.md](../runner/HDPACK.md) lists what is supported. An installed
pack should be tested against its original and unmatched-pixel presentation,
state continuation and the game's other display features.

## Product and trust model

- A **package** is the installation, update, provenance, and trust boundary.
- A **feature** is independently enabled and may own boolean, choice, or
  bounded-integer options.
- A **trusted plugin** is game-owned native behavior already statically linked
  into the executable and registered under a stable ID.

`.nesmod` archives are ZIP files with a root `manifest.toml`. Archives contain
data only. They cannot provide native code, symbols, DLLs, or library paths.
The loader accepts stored and DEFLATE entries, verifies ZIP CRCs, rejects
encrypted or unsafe paths, caps archives at 4096 files and 256 MiB expanded,
stages extraction, validates the manifest, and publishes a version atomically.

The original on-disk game image stays read-only. Targets use the lowercase CRC32
of all bytes after the 16-byte iNES header, matching NESRecomp's existing ROM
verification and allowing equivalent header variants. A Famicom Disk System
image is identified by its side data: the bytes after a 16-byte fwNES
`FDS` header, or the whole of a headerless image (its first side begins
with the disk info block, `*NINTENDO-HVC*`). Games on the cycle backend
(`runner/cyc`) use the same packages and runtime; see
[runner/cyc/README.md, Game mods](../runner/cyc/README.md#game-mods).

## Package layout

A feature can require another installed feature with
`requires = ["package-id/feature-id"]` in its `[[feature]]` block. Enabling
it also selects its requirements, including in a saved/headless profile.
Required plugins activate first. Missing targets, cycles, incompatible games,
resource failures and conflicting selections are rejected. Disabling a
requirement also disables its dependents; running feature locks apply to the
whole change. Disabling a dependent leaves its supporting features selected.

When moving a former boolean option into its own feature,
`migrate_from_option = "old-package/old-feature/old-option"` performs a
one-time selection migration before defaults are populated. The old feature
must have been enabled. Matching declared option IDs are copied when valid;
explicit new selections, unrelated options and resource paths are preserved.

An option added to an existing feature can give profiles saved before it
existed a value that keeps their old behaviour. In its `[[option]]` block:

```toml
migrate_when_option = "player-one"   # another option of the same feature
migrate_when_value = "protoman"      # as that profile saved it
migrate_value = "megaman"            # what this option becomes
```

Profiles that do not match get the default. The result is stored once, so
later changes to the other option never trigger it.

Installed and preloaded packages use the same executable-relative catalog:

```text
mods/
  state.toml
  packages/
    example.display/
      1.0.0/
        manifest.toml
```

Built-in features should default to disabled. The one deliberate exception is
the framework's own **Replay capture** (below), which is on by default.

### Replay capture (framework package, default on)

Every cycle title built with `MODS` is given the package
`nesrecomp.developer.replay` automatically: `nesrecomp_add_cycle_game` writes
its manifest beside the executable (`mods/packages/nesrecomp.developer.replay/1.0.0`),
targeting that game's `GAME_ID` and image CRC32, and the trusted plugin it names
(`nesrecomp.replay-capture`) is linked from the shared host. A game provides
nothing. Its feature `replay-capture` ("Replay capture", group **Developer**)
controls the always-on diagnostic replay recorder (`runner/cyc/cyc_replay.h`)
and is `default_enabled = true`, because a bug report is only useful if the
recording already exists when something goes wrong. Players switch it off in
Mods (launcher or the running game's menu); it takes effect at once: the
current segment is closed whole and nothing more is written until it is
switched on again (a new segment with a fresh checkpoint). It changes no
simulation state, hash, save-state or netplay compatibility identity.

Precedence: `NESRECOMP_REPLAY_RECORD=0` always forces recording off. Otherwise
a catalog that carries the feature decides (the selection committed at PLAY
or applied in game); a catalog without the package, and programs built without
`MODS`, record. Online play pauses recording either way.
Do not copy this exception: other built-in features stay default-off.

A `[[feature]]` may set `experimental = true` to show recomp-ui's standard
Experimental badge in the Mods menu. This metadata does not enable the feature
or change its validation. Omitted or `false` keeps the stable channel.

## Required owner ROMs

A feature may require a second, user-owned source ROM without treating that
ROM as package content or as the game image being launched:

```toml
[[external_rom]]
feature = "smash64-player"
id = "smash-64-us-v1"
label = "Super Smash Bros. 64 ROM"
description = "Select a legally owned USA v1.0 dump."
format = "n64"
identity = "Super Smash Bros. (USA), NTSC-U v1.0 (NALE)"
size = 16777216
normalized_sha1 = "e2929e10fccc0aa84e5776227e798abc07cedabf"
```

Resource IDs are unique across their whole package because persisted paths
and provider callbacks address them at package scope. `format = "n64"` gives
the launcher `.z64`/`.v64`/`.n64` filters and tells the runtime to detect N64
byte order from the magic and normalize the bytes in memory. `format = "raw"`
hashes the selected file without a byte-order transform and uses a generic ROM
picker. `format = "nes"` accepts either a headerless cartridge payload or an
iNES 1.0/2.0 `.nes` image without a trainer. The 16-byte iNES header is removed
before verification, and `size` describes the normalized PRG+CHR payload; this
lets equivalent iNES 1.0 and 2.0 headers identify the same cartridge revision.
`normalized_sha1` may be one string or an array of explicitly supported
revision hashes. The runtime compares the normalized SHA-1 and exact size declared by
the package, then displays the manifest's `identity` as the verified revision.
SHA-1 is used as a ROM-revision identity, not as a security primitive. The
selected path is stored in `mods/state.toml`; the ROM is never copied into or
packaged with the mod.

A resource declared with `required = false` is optional: leaving it
unselected never blocks enabling or PLAY, and the plugin simply receives
`NULL` for it. Once a path is selected, it is verified exactly like a required
resource, and the launcher offers a Clear button to return to the unselected
state.

Required owner ROMs are fail-closed at every activation boundary. A missing,
changed, or unsupported file prevents both package-level and feature-level
enable operations, invalidates a hand-edited or legacy enabled state, and is
reopened and rehashed when PLAY commits the activation plan. UI status alone
is never activation authority.

An activated, trusted game plugin may obtain the selected owner-ROM *path*
after that successful PLAY commit:

```c
const char* source = nes_mod_external_rom_path(
    "com.example.smash64", "smash64-player", "smash-64-us-v1");
if (!source) return;  /* no committed, verified resource for this feature */
```

`nes_mod_external_rom_path` returns `NULL` before a successful commit, for an
inactive feature, and for any package/feature/resource outside the committed
activation plan. It returns a runtime-owned path snapshot, not a pending
launcher selection, so a later UI edit cannot change what an already committed
plugin reads. The pointer remains valid until the next initialize or commit.
It exposes no ROM bytes; trusted game code is responsible for opening the
user-owned file. Native plugins are intentionally trusted code, so this is an
activation-scope gate rather than a sandbox between plugins.

## Manifest format 1

```toml
format_version = 1
id = "example.display"
version = "1.0.0"
name = "Example Display Enhancements"
author = "Example Author"
description = "Game-specific presentation features."
license = "MIT"
resolver = "declarative"
save_compatibility = "shared"

[[target]]
game_id = "example-game-us"
rom_crc32 = "0123abcd"

[[feature]]
id = "widescreen"
name = "Widescreen"
description = "Enables the game's surveyed widescreen implementation."
group = "Display"
exclusive_group = "display-mode"
default_enabled = false

[[plugin]]
feature = "widescreen"
id = "example.widescreen"
```

Options are feature-owned:

```toml
[[option]]
feature = "widescreen"
id = "margin"
label = "Side margin"
type = "integer"
default = 64
min = 16
max = 128
step = 8
```

Supported types are `boolean`, `choice`, and bounded `integer`. Trusted plugins
may read integer values with `nes_mod_get_option_int`, and any option's
committed value as a string with `nes_mod_option_value`:

```c
char character[64];
if (!nes_mod_option_value(package, feature, "character",
                          character, sizeof character))
    snprintf(character, sizeof character, "captain-falcon");  /* own default */
```

It writes a NUL-terminated value and returns 1. On failure — plan not
committed, ids unresolved, or the value too long for the buffer — it returns 0
and sets `out[0] = '\0'`, so a caller applies its own default instead of
treating an empty string as a selection.

Features with the same non-empty `exclusive_group` are mutually exclusive.
Enabling one in the launcher automatically disables the other selected feature
in that group, even when the features come from different packages. Validation
also rejects a hand-edited state file that enables more than one, so the
runtime can never activate incompatible presentation modes together.

`exclusive_groups = ["display-mode", "player-controller"]` adds memberships
when one feature conflicts with several independent feature families. It can
be used with or without the older singular `exclusive_group`; both contribute
to the same set. Enabling a feature disables every overlapping selection, and
commit also rejects conflicts introduced by editing `state.toml` directly.

A trusted plugin that cannot run in an online session registers itself at
construction: `nes_mod_register_local_only_plugin("plugin.id", "why")`. Online
sessions leave out every feature that selects it (and any feature that requires
one) for that session only, the same on every peer, and log which ones; the
player's selection is kept and the session is never refused. A request made
during activation (`nes_mod_set_local_only`) comes after the session agreed its
set, so online it is only logged and the feature stays on.

## Conditional plugin activation

A `[[plugin]]` may be conditioned on one of its own feature's option values, so
one feature can offer several implementations instead of degenerating into one
pseudo-feature per value:

```toml
[[option]]
feature = "smash64-player"
id = "character"
label = "Character"
type = "choice"
default = "captain-falcon"

[[option.choice]]
value = "captain-falcon"
label = "Captain Falcon"

[[plugin]]
feature = "smash64-player"
id = "example.captain-falcon"
when_option = "character"
when_value = "captain-falcon"
```

`when_option` and `when_value` must both be present or both absent. The
referenced option must belong to the same feature, and the value must be one of
its declared choices — both are checked when the manifest loads, so a typo is a
package diagnostic rather than a feature that silently does nothing.

Unselected variants are skipped before the duplicate-plugin check, so sibling
implementations of one choice never collide with each other. A plugin without a
condition activates whenever its feature is enabled, which is the historical
behaviour and is unchanged.

Prefer conditions when the choice merely selects *which* implementation runs,
and `nes_mod_option_value` when a plugin must act on the value itself.

## Plugin registration

Game code registers trusted behavior before `main()`:

```c
#include "mod_runtime.h"

static void enable_widescreen(void) {
    GameDisplay_SetWidescreenEnabled(1);
}

static void reset_display_mods(void) {
    GameDisplay_SetWidescreenEnabled(0);
}

NES_MOD_CONSTRUCTOR(register_display_mods) {
    nes_mod_register_reset_callback(reset_display_mods);
    nes_mod_register_activation_plugin(
        "example.widescreen", enable_widescreen);
}
```

## Function-entry hooks

An activation plugin can flip a global switch, but some mods need to take over
a specific guest subroutine *while enabled* and leave it untouched otherwise.
`replace_func` in `game.toml` cannot express that — it is a compile-time
substitution that makes codegen drop the original body, so there is nothing to
fall back to.

A game opts specific entries in:

```toml
[[mod_function_hook]]
addr = 0xB0E9           # PlayerCtrlRoutine
# bank = 0              # optional; omitted means any bank
```

Codegen then emits, as the first statement of that entry:

```c
void func_B0E9_b0(void) { /* PlayerCtrlRoutine */
    if (nes_mod_function_entry(0xB0E9u)) return;  /* trusted opt-in game-mod hook */
    ...
```

Nonzero skips the original body; zero runs it unchanged. The check precedes
the stack-tracking push, so a handling mod owns the whole call including its
frame and needs no push/pop bookkeeping.

For routines also reached by a native branch or fallthrough within a shared C
body, add `include_internal = true`. This moves the gate to the original
instruction label, covering those paths and ordinary calls exactly once.
A nonzero callback handles the remainder of that native subroutine and returns
from the current body; codegen balances its debug stack tracking. Use this only
at verified subroutine boundaries, with CPU registers and guest scratch RAM
preserved as required by the original caller. The default remains entry-only.

Register the implementation like any other trusted plugin — archives still
select behavior only by stable id, never by supplying native code:

```c
#include "mod_function_hooks.h"

static int take_over_player(uint16_t addr) { (void)addr; ...; return 1; }

NES_MOD_CONSTRUCTOR(register_hooks) {
    nes_mod_register_function_entry_plugin(
        "example.player-control", 0xB0E9, take_over_player);
}
/* Hooks start disabled. Activation plugins enable, reset callbacks disable: */
nes_mod_set_function_hook_enabled("example.player-control", 1);
nes_mod_disable_all_function_hooks();
```

Empty by default: a title that declares no hooks emits no callback and its
generated code is byte-identical. A declared hook that matches no emitted
entry is reported by codegen (`[[mod_function_hook]] ... matched no emitted
function entry`) rather than silently never firing — worth heeding, since the
6502 address alone does not tell you which bank the entry landed in.

This is intentionally narrow. It is not a general per-instruction mod
dispatcher.

On the cycle backend (`runner/cyc`) a site is an instruction boundary rather
than a C function entry, and it names its plugin and its code:

```toml
[[mod_function_hook]]
id = "example.area-parser"   # the plugin registered for this site
addr = 0x6E39
length = 8                   # content key: CRC32 of the 8 bytes at addr
crc32 = 0x24933765           # (or bytes = "A5 0E 48 20 ...")
```

The key is what makes an address in RAM mean one routine: a disk program
loads different files at the same address, and the site fires only while its
bytes are there (compiled RAM views, ROM banks and the interpreter alike).
`length` + `crc32` keeps game bytes out of the repository. A callback runs
before the site's instruction with the machine as the program left it, and
can read, write and call the program's own routines in isolation (`cyc_mod.h`);
nonzero returns from the routine as its RTS would. A plugin registered for an
id the program does not declare refuses to start. See
[runner/cyc/README.md, Game mods](../runner/cyc/README.md#game-mods).

Games with additional local players can compile with `NESRECOMP_INPUT_SEATS=4`
and read one-based seats through `logical_input.h`. Seats 1/2 retain the NES
controller ports; seats 3/4 are host inputs. `HOLD` and `RELEASE` input-script
commands accept an optional final player number. Match the launcher's
`NESRECOMP_GAME_PLAYERS` capability, and save any additional architectural input
state in the game's mod record. Titles that omit the capability keep two seats.

Register a pure `nes_mod_register_savestate_validator` alongside a mod's save
hook when mode/configuration mismatches must be rejected before restoring core
state. It receives `NULL, 0` for an absent record. Plugins that cannot run online
register with `nes_mod_register_local_only_plugin` and are left out of online
sessions (see above); nothing refuses a session.

Mod-enabled game targets must define string literals for
`NESRECOMP_GAME_ID` and `NESRECOMP_GAME_ROM_CRC32`. On Play, the runtime
revalidates the selected stock ROM, resolves enabled features, rejects missing
or multiply claimed plugin IDs, persists state, runs every reset callback, and
then activates the resolved plugins. Netplay launches commit the same way
(the host's set when the lobby adopted it for the session) without
overwriting the user's offline selections; the session key `mods` refuses a
peer whose committed set differs.

Format 1 limits executable behavior to trusted activation plugins. HD assets
and their optional geometry-preserving IPS use the shared, pre-boot validated
HD adapter described above. Further guest writes and interpreter hooks must
retain that validation and the no-arbitrary-code archive boundary.
