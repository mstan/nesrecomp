/*
 * hdpack.h — Mesen HD Pack support (high-res tile/sprite replacement).
 *
 * A pack is a folder containing `hires.txt` (manifest) + PNG sheets. The
 * runner loads it, indexes the replacement tiles by Mesen's HdTileKey, and
 * renders matched tiles at the pack's scale factor.
 *
 * Integration model (see runner/HDPACK.md):
 *   - ppu_renderer.c records the visible tile per pixel into the side channel
 *     (hdpack_pixels()) while doing the normal native render, gated by
 *     hdpack_recording().
 *   - hosts publish immutable presentation jobs with hdpack_prepare_jobs().
 *     GPU consumers keep their authored source pixels resident and render at
 *     output density. The shared portable consumer is hdpack_render_jobs();
 *     hdpack_upscale() remains the pack-scale CPU compatibility entry point.
 *
 * All matching/parsing/rendering lives in hdpack.c; the renderer change is a
 * thin record-on-write. Byte-compatible with Mesen2 Core/NES/HdPacks.
 */
#pragma once
#include <stdint.h>
#include "hdpack_jobs.h"

/* One sprite covering a pixel, in OAM priority order (front first). A sprite is
 * recorded where its 8x8 cell covers the pixel, including where its own native
 * pixel is transparent: replacement art may be larger than the original shape
 * inside that cell (outlines, shadows, feet). */
typedef struct {
    int32_t        index;           /* CHR-ROM absolute tile index; <0 none */
    const uint8_t *t16;             /* -> 16 CHR bytes (CHR-RAM matching) */
    uint32_t       argb;            /* original color (fallback when unmatched) */
    uint8_t        p1, p2, p3;
    uint8_t        ox, oy, hm, vm;
    uint8_t        palette;         /* sprite palette number 0-3 */
    uint8_t        behind;          /* OAM priority bit: drawn behind the BG tile */
    uint8_t        opaque;          /* the native sprite pixel is not color 0 */
    uint8_t        p0_inverted;     /* the key's high palette byte, inverted: 0 for a guest
                                     * sprite's 0xFF; an <addition> names its own */
} HdSprite;
#define HD_PIXEL_SPRITES 4          /* Mesen's per-pixel limit */

/* Per-pixel record of the BG tile + every sprite covering it, filled by the native
 * render pass. Separate layers so the upscaler can composite HD sprites over the
 * HD background (Mesen's model) instead of over the original art. */
typedef struct {
    /* Background layer (recorded for every rendered BG pixel). */
    int32_t        bg_index;        /* CHR-ROM absolute tile index; <0 none */
    const uint8_t *bg_t16;          /* -> 16 CHR bytes (CHR-RAM matching) */
    uint8_t        bg_p0, bg_p1, bg_p2, bg_p3;  /* backdrop + colors 1..3 (6-bit) */
    uint8_t        bg_ox, bg_oy;    /* within-tile pixel offset */
    uint8_t        bg_has;          /* 0: background off; bg_t16 and bg_p0-3 are the tile last drawn */
    uint8_t        bg_opaque;       /* the native BG pixel is not color 0 */
    uint32_t       bg_argb;         /* original BG color (fallback when unmatched) */
    uint32_t       backdrop;        /* universal bg color (transparent HD BG -> this) */

    /* Sprites: sp_count entries (<= HD_PIXEL_SPRITES) of hdpack_sprites(). */
    uint8_t        sp_count;
    uint8_t        tint;            /* HD_TINT_*: applied to the finished picture, so the
                                     * colors above are the plain ones */
    uint32_t       sp_first;
} HdPixel;

/* Load the pack in `dir` (expects dir/hires.txt). native_w is the runner's
 * framebuffer width (g_render_width), used to size the per-pixel side channel.
 * is_chr_ram_game selects the CHR-RAM (content) vs CHR-ROM (index) match mode.
 * Returns 0 on success (pack active), <0 on error (pack stays inactive). */
int  hdpack_load(const char *dir, int is_chr_ram_game, int native_w);

/* Convenience: resolve the pack directory from the NESRECOMP_HDPACK env var or
 * g_nes_config (hdpack_enabled + hdpack_dir), then hdpack_load(). No-op if no
 * pack is configured. Returns 0 if a pack was loaded, <0 otherwise. */
int  hdpack_load_from_config(int is_chr_ram_game, int native_w);

void hdpack_unload(void);

/* The framebuffer width changed (live aspect resize): re-size the per-pixel
 * side channel to native_w x 240. Returns 0 on success, <0 if the pack had
 * to be unloaded because the allocation failed. No-op when inactive. */
int  hdpack_resize(int native_w);

/* A pack made for a patched game may check a tile where only that game shows it.
 * `map` moves the position of each tileAtPosition condition of the loaded pack. */
void hdpack_map_tile_positions(void (*map)(int *x, int *y));

/* Rules know one screen; while a game scrolls from one room to the next, two are
 * in view. For the background tiles of the next picture from line first_row
 * down, conditions on CPU `address` (where the game keeps its room) read room()
 * for the tile's own pixel, and a tileNearby place outside those lines, or past
 * a side of the screen, shows what outside() stores in *tile. outside() returns
 * 0 where it knows nothing: the place counts as without a room change. Layers
 * and sprites are unaffected. NULL ends it. */
typedef struct HdRoomChange {
    int first_row;
    uint32_t address;
    uint8_t (*room)(int x, int y);
    int (*outside)(int x, int y, int place_x, int place_y, HdPixel *tile);
} HdRoomChange;
void hdpack_room_change(const HdRoomChange *change);

int  hdpack_active(void);    /* 1 if a pack is loaded */
extern int hdpack_loaded;    /* the same; the recorder asks for every dot */
int  hdpack_scale(void);     /* upscale factor (1 when inactive) */

/* Side channel the renderer writes into (NULL when inactive). Indexed
 * [y*native_w + x]. */
HdPixel *hdpack_pixels(void);
static inline int hdpack_recording(void) { return hdpack_loaded; } /* renderer should fill hdpack_pixels() */
int      hdpack_unlimited_sprites(void); /* the pack shows sprites past the PPU's 8 a line */
/* The background scroll each visible line began with: 0-511 across and 0-479
 * down over the four nametables. The renderer fills the 240 entries for every
 * frame from the PPU's scroll register (t) as each line starts. */
HdJobOffset *hdpack_line_scroll(void);
/* Sprite records the frame's pixels point into: native_w * 240 *
 * HD_PIXEL_SPRITES entries, NULL when inactive. */
HdSprite *hdpack_sprites(void);

/* Clear the side channel's per-pixel `has` flags for a new frame. Called by the
 * renderer at the start of an actually-rendered frame. */
void hdpack_frame_begin(void);
/* Derived condition caches must be recomputed after restoring guest state. */
void hdpack_invalidate_conditions(void);

/* Produce the HD framebuffer from the native one + side channel.
 * native_fb is native_w x 240 ARGB8888; hd_buf is (native_w*scale) x
 * (240*scale) ARGB8888 and must be caller-allocated. */
void hdpack_upscale(const uint32_t *native_fb, int native_w, uint32_t *hd_buf);
