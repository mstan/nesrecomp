/* HD pack pictures as deduplicated pages.
 *
 * A pack's map layers can be a gigabyte each once expanded, yet mostly empty or
 * repeated. Pictures are kept as 128x128 pages of premultiplied ARGB; equal
 * pages of a picture share their pixels and an empty page has none. PNG files
 * are decoded row by row straight into pages, so the expanded picture never
 * exists in memory, and a pack's files are decoded side by side. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "hdpack_jobs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HdImage {
    uint32_t width, height;
    HdJobPages pages;
    uint32_t **blocks;          /* the distinct pages, owned */
    uint32_t block_count;
} HdImage;

/* Decodes each file. An entry stays NULL when the file cannot be read or is not
 * plain 8-bit, non-interlaced PNG: the caller has a general decoder for those. */
void hdpack_images_load(const char *const *paths, size_t count, HdImage **out);
/* From an expanded picture: 8-bit RGBA bytes with straight alpha. */
HdImage *hdpack_image_from_rgba(const uint8_t *rgba, uint32_t width, uint32_t height);
void hdpack_image_free(HdImage *image);

/* Transparent outside the picture's pages; the caller checks width and height. */
static inline uint32_t hdpack_page_pixel(const HdJobPages *pages, uint32_t x, uint32_t y)
{
    const uint32_t *page = pages->page[(size_t)(y / HD_IMAGE_PAGE) * pages->columns + x / HD_IMAGE_PAGE];
    return page ? page[(y % HD_IMAGE_PAGE) * HD_IMAGE_PAGE + x % HD_IMAGE_PAGE] : 0;
}

#ifdef __cplusplus
}
#endif
