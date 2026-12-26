# HD Texture Packs (Mesen HD Pack format)

Shared support for **Mesen HD Packs**: tile/sprite and background replacement
driven by `hires.txt` and PNG assets. Cycle titles adopt the modern Mods package
path in [MOD_PACKAGES.md](../docs/MOD_PACKAGES.md#mesen-hd-pack-features).
Source of truth for the format is Mesen2 `Core/NES/HdPacks/`.

## Architecture

Cycle games opt in with `HD_PACKS` in `nesrecomp_add_cycle_game`.
The common host resolves a committed `[[hd_pack]]` descriptor, applies an
optional verified IPS in memory before power-on, and loads its package assets.
The older explicit `runner/cyc/hdpack.cmake` folder/config adapter remains
available. The cycle adapter
(`cyc_hdpack.c`) observes the actual hardware PPU's pattern fetches, shifters,
pixel selection and color-output pipeline. Its content keys own their bytes,
so later CHR RAM writes cannot change a previously recorded tile. It preserves
mapped CHR ROM indices, fine scrolling, 8x16 sprite halves, flips, grayscale,
emphasis and every sprite whose cell covers a pixel (Mesen's limit of four),
including where the native sprite pixel is transparent, with its priority. It does not
read the PPU bus or advance CPU, PPU or APU clocks. It feeds the same
`hdpack_upscale` sampler used by the legacy renderer. Five pointer-free save
records preserve its picture and fetch pipeline; validated loads require the
same HD enablement, scale and package asset/patch fingerprint. Rendering is
cached while paused and invalidated on state load; background layers scroll
per line, from the PPU's scroll register (`t` and fine X) as each line starts,
so a split screen scrolls each part on its own.
Greyscale and color emphasis act on the composed picture, art and layers included,
with Mesen's arithmetic. While the background is off,
the tile conditions of a CHR RAM pack see the tile last drawn at a pixel.
`tools/cyc/test_cyc_hdpack.py` checks CHR RAM and banked CHR ROM, scrolling,
sprite flips and priority, native fallback pixels and fresh-process
continuation on all four NTSC alignments.

The remaining renderer description below refers to the legacy backend.

### Qualified layered render service

The cycle Zelda target defines `NESRECOMP_HDPACK_LAYER_PLANS=1` after its
enabled Remastered gameplay qualification. This includes `hdpack_layered.inc`:
immutable tile-key groups, render-local frame-condition plans and clipped
layer-row composition. Pixel-dependent conditions and per-pixel layer order
remain exact; derived plans are rebuilt rather than serialized. Packs without
background layers keep the direct compositor.

Other targets keep the original `hdpack.c` implementation by default. Broad
versions slowed the simple SMB1 LyonHrt pack, so their aggregate gains were
rejected. The qualified module leaves the default preprocessed program and
SMB1's compiled/runtime sections identical to its control. See the
[per-game results](../docs/validation/2026-10-28-hd-plan-results.md) for the
selected package, negative receipts and source/binary identities. New title
adopters must measure their real enabled packs before selecting this build
definition; it is not a user-facing setting.

`cyc_hdpack_plans` compares192 complete pictures against the retained direct
lookup/compositor, including both CHR dialects, scales1/2/3/10, conditional
priority/negation, aliases, nearby/origin/mirror tests, layer blends, clipping,
same-frame invalidation and fallback. Whole-machine HD tests retain the fetch,
bank, flip, native-output and current-build continuation checks above.

The native PPU renderer (`ppu_renderer.c`) is **unchanged in behavior** — it
still produces the authentic 256×240 (or widescreen) ARGB framebuffer. When a
pack is active it *additionally* records, per visible pixel, the tile identity
Mesen uses for matching (Mesen's `HdPpuPixelInfo`/`ScreenTiles` model):

```
HdPixel  { bg tile_index, tile16*, p0..p3 (palette), off_x, off_y, opaque;
           sp_first, sp_count }
HdSprite { tile_index, tile16*, p1..p3, off_x, off_y, hmirror, vmirror,
           behind-background, opaque }      (front to back, up to 4 per pixel)
```

A picture is composed like Mesen's `HdNesPack::GetPixels`: backdrop, background
layers of priority 0-9, behind-background sprites, layers 10-19, the background
tile, layers 20-29, front sprites, layers 30-39. An opaque behind-background
sprite masks the front sprites after it. A matched rule replaces the original
pixel even when its art is transparent; only unmatched, opaque native pixels
show their own color. After the native pass, `hdpack_upscale`
consumes the side channel + native framebuffer and produces a `W·scale ×
240·scale` HD framebuffer: matched tiles blit the HD PNG block, unmatched
pixels nearest-upscale. main_runner presents this via an HD-sized SDL texture.

All HD logic is isolated in `hdpack.c`; the renderer change is a thin
record-on-write gated by `hdpack_recording()`.

## Tile matching (byte-exact with Mesen2 `HdData.h`)

Key = `HdTileKey { PaletteColors (u32), TileData[16], TileIndex, IsChrRamTile }`.

- **CHR-ROM games (SMB):** key = `(TileIndex, PaletteColors)`, where
  `TileIndex = absoluteCHRaddr/16`. For unbanked mapper-0 that is
  `chr_base/16 + tile_id` (256 + tile_id for the $1000 table). Hash =
  `TileIndex ^ PaletteColors`.
- **CHR-RAM games (Zelda):** key = the 16 raw CHR bytes + 4 palette bytes
  (20-byte memcmp). Hash = Mesen's rotate-add over those 20 bytes.

`PaletteColors` byte layout (color `c` → `(PaletteColors >> ((3-c)*8)) & 0x3F`):

| dialect | BG tile | sprite tile |
|---|---|---|
| modern `<ver>` 100–109 | `(pal[0]<<24)|(pal[tp+1]<<16)|(pal[tp+2]<<8)|pal[tp+3]` | `0xFF000000|(pal[so+1]<<16)|(pal[so+2]<<8)|pal[so+3]` |
| legacy `<ver>` 2–3 | `(pal[tp+1]<<16)|(pal[tp+2]<<8)|pal[tp+3]` (MSB 0) | same as BG (no 0xFF marker) |

`tp = pal_base*4` (BG sub-palette), `so = 0x10 + sprite_pal*4`. Sprite color 0
is transparent. `defaultTile=Y` registers the tile under a wildcard palette key
`0xFFFFFFFF`; lookup uses the exact palette's rules if there are any, else the
wildcard's. Within a key the first rule in manifest order whose conditions all
pass wins.

## hires.txt grammar (subset implemented)

`<ver>`, `<scale>`, `<img>` (implicit 0,1,2… index), `<tile>`, `<overscan>`
(parsed, clipping TODO). Both dialects of `<tile>`:

- modern: `<tile>img,tileData,palData,X,Y,brightness,default[,chrBank,tileIdx]`
  — `tileData` ≥32 hex chars ⇒ CHR-RAM (16 bytes); else CHR-ROM index
  (decimal if ver ≤102, hex if ver ≥103). `palData` = hex `PaletteColors`.
- legacy (`<ver>`<100): `<tile>tileIdx,img,palR,palG,palB,X,Y,brightness,default[,16 dec CHR bytes]`
  — palette = 3 decimal NES indices → `(palR<<16)|(palG<<8)|palB`.

`X,Y` are absolute pixel coordinates of the HD tile's top-left in the sheet;
block size is `8·scale`. PNGs decoded RGBA → premultiplied ARGB8888.

## Scope & restrictions (READ THIS)

This is **tile-replacement** HD-pack support. It is **opt-in and fully
optional**: with no pack configured (no `NESRECOMP_HDPACK`, no
`[Display] HdPackEnabled`, no `<exe>/hdpack/`), `hdpack_active()` is false, no HD
texture/buffer is allocated, the per-pixel recorder is gated off, and the native
render path is **byte-identical to stock**. Safe to ship on by default off.

**Supported:**
- `<tile>` replacement — both dialects: legacy `<ver>` 2–3 and modern `<ver>`
  100–109.
- Both match modes — CHR-ROM `(tileIndex, palette)` and CHR-RAM 16-byte content
  (20-byte key memcmp), selected from the ROM's CHR type.
- `defaultTile` wildcard-palette keys, per-tile `brightness`, sprite H/V mirror,
  per-pixel transparency, premultiplied-alpha PNG sheets.
- **Layered compositing** in Mesen's order, so original art never bleeds through
  transparent HD pixels and sprite art may be larger than the original shape.
- Arbitrary `<scale>`, HD SDL texture sizing, HD-aware screenshots.
- Toggles (env): `NESRECOMP_HDPACK_DEBUG` (unmatched BG→magenta, sprite→cyan),
  `NESRECOMP_HDPACK_HIDE_ORIGINALS` (`disableOriginalTiles`-style),
  `NESRECOMP_CHR_DUMP` (8 KB CHR snapshot for authoring CHR-RAM packs).

The existing sampler also supports conditional tiles and full-screen
background layers, including CPU and PPU memory comparisons, scroll checks,
tile presence checks, `bgpriority`/`sppalette0-3` and condition groups. As in
Mesen, a condition name the manifest never defines is counted in the log and
ignored; the rule keeps its other conditions. A missing image is reported and
leaves native pixels available. `cyc_hdpack_rules` pins these rules with
literal expected pictures.

In packs added through Mods:
- `<fallback>` and `automaticFallbackTiles`: a tile without rules of its own
  uses those of another. Its own rules come first, even if none applies.
- `<addition>`: a tile drawn beside each appearance of another. The additions
  join the sprites of the frame before it is composed, and an added tile may
  start further ones. Per pixel the PPU's own sprites keep their places.
- `disableSpriteLimit`: sprites past the eighth of a line are recorded for the
  picture only. The PPU's evaluation, overflow flag and timing stay as they are.
- `<bgm>` / `<sfx>` at the machine's output clock, in stereo when the pack has
  stereo tracks (`--wav-out` stays mono). A pack that brings its
  own cartridge drives them through Mesen's registers (`$4100-$4106`, or
  `$3002-$3062` with `alternateRegisterRange`; status at `$4018/$4019`). Other
  titles call `hdpack_audio_write` from their own hooks.
- `<patch>`: see [MOD_PACKAGES.md](../docs/MOD_PACKAGES.md#mesen-hd-pack-features).

**NOT supported yet:**
- `<options>` other than the above and `disableOriginalTiles`;
  brightness > 1.0.

### Memory and start-up

PNGs are decoded in parallel before the rules are read (serially where the
toolchain has no threads). A picture is kept as 128x128 pages; equal pages are
stored once and an empty page takes no space, so sparse full-map layers cost
what they show. Tiles cut from the sheets are stored once each, and the sheets
are freed when the rules are read. Background rules are filed under their
rarest condition: a frame evaluates each such condition once, and only the
alternatives under those that hold.

A title that shows an artwork pack over its original cartridge can map original
background and sprite tiles to the tiles the pack's own game patch puts in their place
(`NESModHdArtworkProvider.art_pattern`), so their art is found, and move the places
the pack's `tileAtPosition` conditions look at (`tile_position`) where the original
game's picture is laid out differently. `held_background` holds the background tiles
while the pack holds its layers still over a picture that moves. `room_change` tells
which room each part of a scrolling picture shows, and which tiles are still to come:
the pack's tile rules then see every background tile in its own room, also where a
`tileNearby` place lies behind a status bar or past the edge of the screen.

Zelda Remastered's cycle preview uses its locally IPS-patched ROM and the
existing texture/background sampler. The tested pack contains one missing
image and a few rules naming conditions it never defines; both
remain visible in its loader log. Its audio patch still runs on the NES APU;
replacement music and sound files are not played by this sampler.

## Wiring (mirrors MSU-1)

| MSU-1 (SNES) | HD packs (NES) |
|---|---|
| `Config.msu1_enabled` / `msu1_dir` | `NesConfig.hdpack_enabled` / `hdpack_dir` |
| INI `[Sound] Msu1Enabled/Msu1Dir` | INI `[Display] HdPackEnabled/HdPackDir` |
| launcher exports `SNESRECOMP_MSU1` | launcher exports `NESRECOMP_HDPACK` |
| `gi.msu1_supported` / note | `game_hdpack_supported()` hook |

Per-game packs live in `<game>/hdpack/` (folder with `hires.txt`).

## Test packs

- Synthetic (deterministic bring-up): `tools/hdpack_gen.py` builds a modern
  `<ver>101` pack from a game's own CHR ROM — every tile replaced by its 4×
  upscaled+tinted self, `defaultTile=Y` (palette-independent). Proves the whole
  pipeline with zero third-party ambiguity.
- Real: lyonhrt SMB pack (`<ver>2` legacy) — `_ws-hdpack/_hdpacks/`.
