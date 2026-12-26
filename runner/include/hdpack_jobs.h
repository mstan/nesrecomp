#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    HD_JOB_SKIP = 0, HD_JOB_SOLID = 1, HD_JOB_IMAGE = 2,
    HD_JOB_MODE_MASK = 3, HD_JOB_HMIRROR = 16, HD_JOB_VMIRROR = 32,
    HD_JOB_NATIVE = 64,
    HD_JOB_TINT_SHIFT = 8           /* the pixel's HD_TINT_* bits */
};
/* The PPU's color mask. It acts on the composed picture, art included. */
enum { HD_TINT_GREY = 1, HD_TINT_RED = 2, HD_TINT_GREEN = 4, HD_TINT_BLUE = 8, HD_TINT_MASK = 15 };
#define HD_JOB_NO_IMAGE UINT32_MAX

/* A large picture as pages: columns*rows pointers, row-major, each to 128x128
 * premultiplied ARGB pixels, or NULL where the picture is empty. Equal pages
 * may share their pixels. */
#define HD_IMAGE_PAGE 128u
typedef struct {
    uint32_t columns, rows;
    const uint32_t *const *page;
} HdJobPages;

/* Immutable source pixels, flat or, with pixels NULL, in pages. Brightness is
 * normalized to [0,65025], which preserves saturated HDR channel results while
 * bounding shader products.
 * Tile images carry tile brightness; background images carry 255, and each
 * background draw supplies its own brightness. IDs index this pack's array. */
typedef struct {
    const uint32_t *pixels;
    uint32_t width, height, brightness;
    const HdJobPages *pages;
} HdJobImage;

/* The pixels from (x,y), inside the image, to the right: *run of them lie side
 * by side at the result, or are all transparent when it is NULL. */
static inline const uint32_t *hdpack_image_run(const HdJobImage *im, uint32_t x, uint32_t y,
                                               uint32_t *run)
{
    if (im->pixels) { *run = im->width - x; return im->pixels + (size_t)y * im->width + x; }
    const uint32_t left = HD_IMAGE_PAGE - x % HD_IMAGE_PAGE;
    *run = left < im->width - x ? left : im->width - x;
    const uint32_t *page = im->pages->page[(size_t)(y / HD_IMAGE_PAGE) * im->pages->columns + x / HD_IMAGE_PAGE];
    return page ? page + (y % HD_IMAGE_PAGE) * HD_IMAGE_PAGE + x % HD_IMAGE_PAGE : NULL;
}

/* Eight uint32 words, in this order, for two RGBA32UI job texels. flags holds
 * the background tile's mode (skip/solid/image) and the pixel's tint, or
 * HD_JOB_NATIVE. An image's
 * uv packs native tile offsets x|(y<<8). The pixel's sprites are the
 * sp_behind + sp_front consecutive HdJobSprites from sp_first, back to front:
 * first those under the background tile, then those over it. */
typedef struct {
    uint32_t base, bg_image, bg_uv, bg_color;
    uint32_t sp_first, sp_behind, sp_front, flags;
} HdJobPixel;
#define HD_JOB_PIXEL_SPRITES 4u

/* Four uint32 words for one RGBA32UI texel. flags holds the mode and mirrors:
 * H mirror reverses the source cell and subpixel; V mirror reverses only the
 * subpixel row because the native PPU already selected the flipped row. */
typedef struct {
    uint32_t image, uv, color, flags;
} HdJobSprite;

typedef struct { int32_t x, y; } HdJobOffset;

typedef struct {
    uint32_t image;
    uint32_t brightness, blend; /* premultiplied over=0, saturating add=1/sub=2 */
    /* One per native row: added to a pixel's native position before source
     * sampling. A split screen scrolls each part on its own. */
    const HdJobOffset *row_offsets;
} HdJobBackground;

typedef struct {
    unsigned x0, y0, x1, y1;
} HdNativeArea;

typedef struct HdJobFrame {
    uint64_t serial, pack_generation;
    uint32_t width, height, source_scale;
    uint32_t image_count, background_count, sprite_count, hud_rows;
    /* Backgrounds [0,behind_end) lie under the behind-BG sprites, then
     * [..,under_end) under the background tile, [..,mid_end) under the front
     * sprites and the rest on top. */
    uint32_t behind_end, under_end, mid_end;
    uint32_t tinted;                /* some pixel has a tint */
    HdNativeArea native_area;
    const HdJobImage *images;
    const HdJobPixel *pixels;
    const HdJobBackground *backgrounds;
    const HdJobSprite *sprites;
} HdJobFrame;

/* Resolves the native side channel and all conditions into a new caller-owned
 * reference. No output-scale work or enhanced framebuffer is produced here.
 * The frame contains no live HdPixel, guest-memory or condition pointers.
 * Retained frames and their immutable source pixels survive pack unload/load.
 * Retain/release run on the producer thread; other threads may read a const
 * frame while its owner keeps a reference. Allocation failure returns NULL. */
const HdJobFrame *hdpack_prepare_jobs(const uint32_t *native, int native_w);
const HdJobFrame *hdpack_prepare_jobs_with_native_area(const uint32_t *native, int native_w,
                                                       HdNativeArea area);
void hdpack_jobs_retain(const HdJobFrame *frame);
void hdpack_jobs_release(const HdJobFrame *frame);

/* Portable consumer of exactly the same published jobs. Output dimensions are
 * width*scale by height*scale, with scale in [1,64]. Source subpixels use
 * floor(output_subpixel*source_scale/scale), sampling authored pixels only.
 * Caller owns bounded output allocation/admission. Returns 0 on success. */
int hdpack_render_jobs(const HdJobFrame *frame, unsigned scale,
                       uint32_t *out, size_t pitch_pixels);

#ifdef __cplusplus
}
#endif
