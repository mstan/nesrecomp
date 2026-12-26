/* Shared immutable presentation jobs. Included after the ordinary matcher and
 * layered lookup plan; neither producer nor consumer advances the machine. */
#include <limits.h>

typedef struct HdJobPack {
    unsigned refs;
    uint64_t generation;
    uint32_t count;
    HdJobImage *images;
    HdImage **pictures;            /* those of the images kept in pages */
    uint32_t picture_count;
} HdJobPack;

typedef struct HdOwnedJobFrame {
    HdJobFrame frame;              /* public const view, first member */
    unsigned refs;
    HdJobPack *pack;
    HdJobPixel *pixels;
    HdJobBackground *backgrounds;
    HdJobOffset *offsets;          /* 240 for each possible background */
    HdJobSprite *sprites;
    size_t pixel_capacity, background_capacity, sprite_capacity;
    struct HdOwnedJobFrame *next;
} HdOwnedJobFrame;

static HdJobPack *s_job_pack;
static HdOwnedJobFrame *s_job_free;
static unsigned s_job_free_count;
static uint64_t s_job_generation, s_job_serial;

static uint32_t job_brightness(int value)
{
    /* Beyond 255*255, every nonzero 8-bit channel already saturates. */
    return value < 0 ? 0u : value > 65025 ? 65025u : (uint32_t)value;
}

static void job_pack_release(HdJobPack *pack)
{
    if (!pack || --pack->refs) return;
    for (uint32_t i = 0; i < pack->count; ++i)
        free((void *)pack->images[i].pixels);
    for (uint32_t i = 0; i < pack->picture_count; ++i) hdpack_image_free(pack->pictures[i]);
    free(pack->pictures);
    free(pack->images);
    free(pack);
}

static int hd_jobs_owns_assets(void) { return s_job_pack != NULL; }

static void hd_jobs_unload(void)
{
    HdJobPack *old = s_job_pack;
    s_job_pack = NULL;
    job_pack_release(old);
    while (s_job_free) {
        HdOwnedJobFrame *next = s_job_free->next;
        free(s_job_free->pixels);
        free(s_job_free->backgrounds);
        free(s_job_free->offsets);
        free(s_job_free->sprites);
        free(s_job_free);
        s_job_free = next;
    }
    s_job_free_count = 0;
}

static HdJobPack *job_pack_get(void)
{
    if (s_job_pack) return s_job_pack;
    const uint32_t count = (uint32_t)s_art_count + (uint32_t)s_bgimg_count;
    HdJobPack *pack = (HdJobPack *)calloc(1, sizeof(*pack));
    if (!pack) return NULL;
    pack->images = (HdJobImage *)calloc(count ? count : 1, sizeof(*pack->images));
    pack->pictures = (HdImage **)calloc(s_bgimg_count ? (size_t)s_bgimg_count : 1, sizeof(*pack->pictures));
    if (!pack->images || !pack->pictures) { free(pack->images); free(pack->pictures); free(pack); return NULL; }
    /* From here the pack owns the pixels; the loader's records only refer to them. */
    for (int i = 0; i < s_art_count; ++i) {
        const HdArt *a = &s_arts[i];
        HdJobImage *im = &pack->images[i];
        im->pixels = a->data; im->width = (uint32_t)a->w; im->height = (uint32_t)a->h;
        im->brightness = job_brightness(a->brightness);
    }
    for (int i = 0; i < s_bgimg_count; ++i) {
        HdBgImg *b = s_bgimgs[i];
        b->job_image = (uint32_t)(s_art_count + i);
        HdJobImage *im = &pack->images[b->job_image];
        im->pages = &b->image->pages; im->width = b->image->width; im->height = b->image->height;
        im->brightness = 255;
        pack->pictures[pack->picture_count++] = b->image;
    }
    pack->refs = 1;
    if (!++s_job_generation) ++s_job_generation;
    pack->generation = s_job_generation;
    pack->count = count;
    s_job_pack = pack;
    return pack;
}

void hdpack_jobs_retain(const HdJobFrame *frame)
{
    if (frame) ++((HdOwnedJobFrame *)frame)->refs;
}

void hdpack_jobs_release(const HdJobFrame *frame)
{
    if (!frame) return;
    HdOwnedJobFrame *owned = (HdOwnedJobFrame *)frame;
    if (--owned->refs) return;
    job_pack_release(owned->pack);
    owned->pack = NULL;
    /* Reuse only reclaimed frames: a retained publication never changes.
     * Two scratch allocations bound paused/queued-frame recycling overhead. */
    if (s_job_free_count < 2) {
        owned->next = s_job_free; s_job_free = owned; ++s_job_free_count;
    } else {
        free(owned->pixels); free(owned->backgrounds); free(owned->offsets); free(owned->sprites); free(owned);
    }
}

static HdOwnedJobFrame *job_frame_allocate(size_t pixels, size_t backgrounds)
{
    HdOwnedJobFrame *owned = s_job_free;
    if (owned) { s_job_free = owned->next; --s_job_free_count; }
    else owned = (HdOwnedJobFrame *)calloc(1, sizeof(*owned));
    if (!owned) return NULL;
    owned->refs = 1; owned->next = NULL; owned->pack = NULL;
    if (pixels > owned->pixel_capacity) {
        HdJobPixel *next = (HdJobPixel *)realloc(owned->pixels, pixels * sizeof(*next));
        if (!next) goto fail;
        owned->pixels = next; owned->pixel_capacity = pixels;
    }
    if (backgrounds > owned->background_capacity) {
        HdJobBackground *next = (HdJobBackground *)realloc(owned->backgrounds,
                                                         backgrounds * sizeof(*next));
        if (!next) goto fail;
        owned->backgrounds = next;
        HdJobOffset *offsets = (HdJobOffset *)realloc(owned->offsets,
                                                    backgrounds * 240 * sizeof(*offsets));
        if (!offsets) goto fail;
        owned->offsets = offsets; owned->background_capacity = backgrounds;
    }
    memset(&owned->frame, 0, sizeof(owned->frame));
    return owned;
fail:
    hdpack_jobs_release(&owned->frame); return NULL;
}

static HdTile *job_match_bg(const HdPixel *p, int x, int y)
{
#if defined(NESRECOMP_HDPACK_LAYER_PLANS) && NESRECOMP_HDPACK_LAYER_PLANS
    if (s_use_render_plan) return match_bg_planned(p, x, y);
#endif
    return match_bg(p, x, y);
}

static HdTile *job_match_sprite(const HdSprite *sp, int x, int y)
{
#if defined(NESRECOMP_HDPACK_LAYER_PLANS) && NESRECOMP_HDPACK_LAYER_PLANS
    if (s_use_render_plan) return match_sprite_planned(sp, x, y);
#endif
    return match_sprite(sp, x, y);
}

/* Resolve one sprite. Returns 0 when it draws nothing, 1 when something under
 * it may show, 2 when it covers the whole pixel. */
static int job_sprite(HdJobSprite *out, const HdSprite *sp, int x, int y)
{
    HdTile *t = job_match_sprite(sp, x, y);
    if (t) {
        if (t->fully_transparent) return 0;
        out->image = t->job_image; out->color = 0;
        out->uv = sp->ox | ((uint32_t)sp->oy << 8);
        out->flags = HD_JOB_IMAGE | (sp->hm ? HD_JOB_HMIRROR : 0) | (sp->vm ? HD_JOB_VMIRROR : 0);
        return t->has_transparent ? 1 : 2;
    }
    if (!sp->opaque || (!s_opt_debug && s_opt_hide_orig)) return 0;
    out->image = HD_JOB_NO_IMAGE; out->uv = 0; out->flags = HD_JOB_SOLID;
    out->color = s_opt_debug ? 0xff00ffffu : sp->argb;
    return 2;
}

static int job_sprites_reserve(HdOwnedJobFrame *owned, size_t count)
{
    if (count <= owned->sprite_capacity) return 1;
    size_t capacity = owned->sprite_capacity ? owned->sprite_capacity * 2 : 4096;
    while (capacity < count) capacity *= 2;
    HdJobSprite *next = (HdJobSprite *)realloc(owned->sprites, capacity * sizeof(*next));
    if (!next) return 0;
    owned->sprites = next; owned->sprite_capacity = capacity;
    return 1;
}

static int native_area_valid(HdNativeArea area, unsigned w, unsigned h)
{
    return area.x0 <= area.x1 && area.x1 <= w && area.y0 <= area.y1 && area.y1 <= h;
}

const HdJobFrame *hdpack_prepare_jobs_with_native_area(const uint32_t *native, int native_w,
                                                       HdNativeArea area)
{
    if (!hdpack_loaded || !native || !s_pixels || !s_sprites || native_w <= 0 ||
        native_w != s_native_w || s_scale <= 0 || s_scale > 64 ||
        (size_t)native_w > SIZE_MAX / 240 / sizeof(HdJobPixel) ||
        !native_area_valid(area, (unsigned)native_w, 240)) return NULL;
    if (s_opt_debug < 0) s_opt_debug = getenv("NESRECOMP_HDPACK_DEBUG") ? 1 : 0;
    if (s_opt_hide_orig < 0)
        s_opt_hide_orig = getenv("NESRECOMP_HDPACK_HIDE_ORIGINALS") ? 1 : 0;
    HdJobPack *pack = job_pack_get();
    if (!pack) return NULL;
    HdOwnedJobFrame *owned = job_frame_allocate((size_t)native_w * 240,
        (size_t)(s_bg_count < HD_PRIORITIES ? s_bg_count : HD_PRIORITIES));
    if (!owned) return NULL;
    owned->pack = pack; ++pack->refs;
    HdJobFrame *f = &owned->frame;
    f->width = (uint32_t)native_w; f->height = 240; f->source_scale = (uint32_t)s_scale;
    f->native_area = area;
    f->pack_generation = pack->generation; f->images = pack->images;
    f->image_count = pack->count; f->pixels = owned->pixels;
    f->backgrounds = owned->backgrounds;
    if (!hd_additions_apply()) goto fail;
    eval_backgrounds_for_frame();
    f->hud_rows = (uint32_t)s_hud_rows;
    for (int i = 0; i < s_nact; ++i) {
        HdBg *b = s_actbg[i];
        /* Omit layers no row of which shows anything. */
        int visible = 0;
        for (int y = i < s_band_mid ? s_hud_rows : 0; y < 240 && !visible; ++y) {
            const int64_t ox = b->rows[y].x, oy = b->rows[y].y;
            visible = ox * s_scale < b->img->w && ox + native_w > 0 &&
                      (oy + y) * s_scale < b->img->h && oy + y >= 0;
        }
        if (!visible) continue;
        HdJobOffset *rows = owned->offsets + (size_t)f->background_count * 240;
        memcpy(rows, b->rows, 240 * sizeof(*rows));
        HdJobBackground *out = &owned->backgrounds[f->background_count++];
        out->image = b->img->job_image; out->row_offsets = rows;
        out->brightness = job_brightness(b->brightness); out->blend = (uint32_t)b->blend;
        if (i < s_band_behind) ++f->behind_end;
        if (i < s_band_mid) ++f->under_end;
        if (i < s_band_fg) ++f->mid_end;
    }
#if defined(NESRECOMP_HDPACK_LAYER_PLANS) && NESRECOMP_HDPACK_LAYER_PLANS
    if (s_use_render_plan && ++s_plan_epoch == 0) {
        ++s_plan_epoch;
        for (int i = 0; i < HD_NBUCKETS; ++i)
            for (HdKeyGroup *g = s_key_groups[i]; g; g = g->next) g->epoch = 0;
    }
#endif
    int hide_bg = s_disable_orig || s_opt_hide_orig;
    for (int y = 0; y < 240; ++y) for (int x = 0; x < native_w; ++x) {
        size_t at = (size_t)y * (unsigned)native_w + (unsigned)x;
        const HdPixel *p = &s_pixels[at]; HdJobPixel *j = &owned->pixels[at];
        j->base = base_color(p, native[at]);
        j->bg_image = HD_JOB_NO_IMAGE;
        j->bg_uv = j->bg_color = j->flags = 0;
        j->sp_first = f->sprite_count; j->sp_behind = j->sp_front = 0;
        if (p->bg_has && (p->bg_ox >= 8 || p->bg_oy >= 8)) goto fail;
        /* Resolve front to back: an opaque replacement/solid sprite makes
         * everything under it unobservable at every subpixel. */
        const HdSprite *sprites = s_sprites + p->sp_first;
        HdJobSprite front[HD_PIXEL_SPRITES], behind[HD_PIXEL_SPRITES];
        int hidden = 0;
        if (p->sp_count) {
            if (p->sp_count > HD_PIXEL_SPRITES) goto fail;
            for (int k = 0; k < p->sp_count; ++k)
                if (sprites[k].ox >= 8 || sprites[k].oy >= 8) goto fail;
            int end = front_sprite_end(p, sprites);
            for (int k = 0; k < end && !hidden; ++k) {
                if (sprites[k].behind) continue;
                int result = job_sprite(&front[j->sp_front], &sprites[k], x, y);
                j->sp_front += result != 0; hidden = result == 2;
            }
        }
        if (p->bg_has && !hidden) {
            HdTile *bg = job_match_bg(p, x, y);
            if (bg) {
                if (!bg->fully_transparent) {
                    j->bg_image = bg->job_image;
                    j->bg_uv = p->bg_ox | ((uint32_t)p->bg_oy << 8);
                    j->flags = HD_JOB_IMAGE;
                    hidden = !bg->has_transparent;
                }
            } else if (s_opt_debug || (!hide_bg && p->bg_opaque)) {
                j->bg_color = s_opt_debug ? 0xffff00ffu : p->bg_argb;
                j->flags = HD_JOB_SOLID;
                hidden = 1;
            }
        }
        j->flags |= (uint32_t)(p->tint & HD_TINT_MASK) << HD_JOB_TINT_SHIFT;
        f->tinted |= p->tint & HD_TINT_MASK;
        for (int k = 0; k < p->sp_count && !hidden; ++k) {
            if (!sprites[k].behind) continue;
            int result = job_sprite(&behind[j->sp_behind], &sprites[k], x, y);
            j->sp_behind += result != 0; hidden = result == 2;
        }
        uint32_t count = j->sp_behind + j->sp_front;
        if (count) {
            if (!job_sprites_reserve(owned, (size_t)f->sprite_count + count)) goto fail;
            HdJobSprite *out = owned->sprites + f->sprite_count;
            for (uint32_t k = j->sp_behind; k; --k) *out++ = behind[k - 1];
            for (uint32_t k = j->sp_front; k; --k) *out++ = front[k - 1];
            f->sprite_count += count;
        }
    }
    hd_additions_undo();
    f->sprites = owned->sprites;
    for (unsigned y = area.y0; y < area.y1; ++y) for (unsigned x = area.x0; x < area.x1; ++x) {
        const size_t at = (size_t)y * (unsigned)native_w + x;
        HdJobPixel *j = &owned->pixels[at];
        j->base = native[at];
        j->flags = HD_JOB_NATIVE;
        j->sp_behind = j->sp_front = 0;
    }
    if (!++s_job_serial) ++s_job_serial;
    f->serial = s_job_serial;
    return f;
fail:
    hd_additions_undo();
    hdpack_jobs_release(f); return NULL;
}

const HdJobFrame *hdpack_prepare_jobs(const uint32_t *native, int native_w)
{
    return hdpack_prepare_jobs_with_native_area(native, native_w, (HdNativeArea){0});
}

static uint32_t job_color_over(uint32_t under, uint32_t source, uint32_t brightness,
                               uint32_t blend)
{
    if (brightness != 255) source = adjust_brightness(source, (int)brightness);
    unsigned alpha = source >> 24;
    if (!alpha) return under;
    if (blend == 1) return sat_add(under, source);
    if (blend == 2) return sat_sub(under, source);
    return alpha == 255 ? source : blend_over(under, source);
}

static int job_background_rows(const HdJobFrame *f, const HdJobBackground *b,
                               unsigned first_y, unsigned scale,
                               uint32_t *out, size_t pitch)
{
    if (b->image >= f->image_count) return -1;
    const HdJobImage *im = &f->images[b->image];
    if ((!im->pixels && !im->pages) || !im->width || !im->height || b->brightness > 65025 || b->blend > 2 ||
        !b->row_offsets) return -1;
    const int64_t width = (int64_t)f->width * scale, height = (int64_t)f->height * scale;
    const int64_t image_w = ((int64_t)im->width * scale + f->source_scale - 1) / f->source_scale;
    const int64_t image_h = ((int64_t)im->height * scale + f->source_scale - 1) / f->source_scale;
    for (int64_t y = (int64_t)first_y * scale; y < height; ++y) {
        const HdJobOffset at = b->row_offsets[y / scale];
        const int64_t ox = (int64_t)at.x * scale, oy = (int64_t)at.y * scale;
        const int64_t left = ox < 0 ? -ox : 0, right = image_w - ox < width ? image_w - ox : width;
        if (left >= right || y + oy < 0 || y + oy >= image_h) continue;
        const uint32_t sy = (uint32_t)((y + oy) * f->source_scale / scale);
        uint32_t *row = out + (size_t)y * pitch;
        for (int64_t x = left; x < right;) {
            const uint32_t sx = (uint32_t)((x + ox) * f->source_scale / scale);
            uint32_t run;
            const uint32_t *src = hdpack_image_run(im, sx, sy, &run);
            /* The output pixels that sample inside this run. */
            int64_t end = (((int64_t)sx + run) * scale + f->source_scale - 1) / f->source_scale - ox;
            if (end > right) end = right;
            if (!src) { x = end; continue; }
            if (scale == f->source_scale) {
                for (; x < end; ++x, ++src)
                    row[x] = job_color_over(row[x], *src, b->brightness, b->blend);
            } else {
                for (; x < end; ++x)
                    row[x] = job_color_over(row[x], src[(uint32_t)((x + ox) * f->source_scale / scale) - sx],
                                            b->brightness, b->blend);
            }
        }
    }
    return 0;
}

static int job_tile_block(const HdJobFrame *f, unsigned scale, uint32_t *dst,
                          size_t pitch, unsigned mode, uint32_t id, uint32_t uv,
                          uint32_t color, unsigned mirrors)
{
    if (mode == HD_JOB_SKIP) return 0;
    if (mode == HD_JOB_SOLID) {
        for (unsigned y = 0; y < scale; ++y)
            for (unsigned x = 0; x < scale; ++x) dst[(size_t)y * pitch + x] = color;
        return 0;
    }
    if (mode != HD_JOB_IMAGE || id >= f->image_count) return -1;
    const HdJobImage *im = &f->images[id];
    unsigned ox = uv & 255, oy = uv >> 8;
    if (ox >= 8 || oy >= 8 || !im->pixels || im->width < 8 * f->source_scale ||
        im->height < 8 * f->source_scale || im->brightness > 65025) return -1;
    int hm = (mirrors & HD_JOB_HMIRROR) != 0, vm = (mirrors & HD_JOB_VMIRROR) != 0;
    for (unsigned y = 0; y < scale; ++y) {
        unsigned sy = y * f->source_scale / scale;
        if (vm) sy = f->source_scale - 1 - sy;
        sy += oy * f->source_scale;
        for (unsigned x = 0; x < scale; ++x) {
            unsigned sx = x * f->source_scale / scale;
            if (hm) sx = f->source_scale - 1 - sx;
            sx += (hm ? 7 - ox : ox) * f->source_scale;
            uint32_t *pixel = dst + (size_t)y * pitch + x;
            *pixel = job_color_over(*pixel, im->pixels[(size_t)sy * im->width + sx],
                                    im->brightness, 0);
        }
    }
    return 0;
}

static int job_sprite_blocks(const HdJobFrame *f, unsigned scale, uint32_t *out, size_t pitch,
                             int front)
{
    for (uint32_t y = 0; y < f->height; ++y) for (uint32_t x = 0; x < f->width; ++x) {
        const HdJobPixel *j = &f->pixels[(size_t)y * f->width + x];
        uint32_t count = front ? j->sp_front : j->sp_behind;
        if (!count) continue;
        if (j->sp_behind > HD_JOB_PIXEL_SPRITES || j->sp_front > HD_JOB_PIXEL_SPRITES - j->sp_behind ||
            j->sp_first > f->sprite_count ||
            j->sp_behind + j->sp_front > f->sprite_count - j->sp_first) return -1;
        const HdJobSprite *sp = f->sprites + j->sp_first + (front ? j->sp_behind : 0);
        for (; count; --count, ++sp)
            if (job_tile_block(f, scale, out + (size_t)y * scale * pitch + (size_t)x * scale,
                               pitch, sp->flags & HD_JOB_MODE_MASK, sp->image, sp->uv,
                               sp->color, sp->flags)) return -1;
    }
    return 0;
}

static void job_fill_base(const HdJobFrame *f, unsigned scale, uint32_t *out, size_t pitch,
                          HdNativeArea area)
{
    for (unsigned y = area.y0; y < area.y1; ++y) for (unsigned x = area.x0; x < area.x1; ++x) {
        uint32_t *dst = out + (size_t)y * scale * pitch + (size_t)x * scale;
        const uint32_t color = f->pixels[(size_t)y * f->width + x].base;
        for (unsigned dy = 0; dy < scale; ++dy)
            for (unsigned dx = 0; dx < scale; ++dx) dst[(size_t)dy * pitch + dx] = color;
    }
}

int hdpack_render_jobs(const HdJobFrame *f, unsigned scale, uint32_t *out, size_t pitch)
{
    if (!f || !out || !f->pixels || !f->width || !f->height || !f->source_scale ||
        f->source_scale > 64 || !scale || scale > 64 ||
        f->width > SIZE_MAX / scale || pitch < (size_t)f->width * scale ||
        (size_t)f->height > SIZE_MAX / sizeof(*out) / scale / pitch ||
        (f->image_count && !f->images) || (f->background_count && !f->backgrounds) ||
        (f->sprite_count && !f->sprites) ||
        f->behind_end > f->under_end || f->under_end > f->mid_end || f->mid_end > f->background_count ||
        f->hud_rows > f->height ||
        !native_area_valid(f->native_area, f->width, f->height)) return -1;
    job_fill_base(f, scale, out, pitch, (HdNativeArea){0, 0, f->width, f->height});
    for (uint32_t i = 0; i < f->behind_end; ++i)
        if (job_background_rows(f, &f->backgrounds[i], f->hud_rows, scale, out, pitch)) return -1;
    if (job_sprite_blocks(f, scale, out, pitch, 0)) return -1;
    for (uint32_t i = f->behind_end; i < f->under_end; ++i)
        if (job_background_rows(f, &f->backgrounds[i], f->hud_rows, scale, out, pitch)) return -1;
    for (uint32_t y = 0; y < f->height; ++y) for (uint32_t x = 0; x < f->width; ++x) {
        const HdJobPixel *j = &f->pixels[(size_t)y * f->width + x];
        if (job_tile_block(f, scale, out + (size_t)y * scale * pitch + (size_t)x * scale,
                           pitch, j->flags & HD_JOB_MODE_MASK,
                           j->bg_image, j->bg_uv, j->bg_color, 0)) return -1;
    }
    for (uint32_t i = f->under_end; i < f->mid_end; ++i)
        if (job_background_rows(f, &f->backgrounds[i], 0, scale, out, pitch)) return -1;
    if (job_sprite_blocks(f, scale, out, pitch, 1)) return -1;
    for (uint32_t i = f->mid_end; i < f->background_count; ++i)
        if (job_background_rows(f, &f->backgrounds[i], 0, scale, out, pitch)) return -1;
    if (f->tinted) for (uint32_t y = 0; y < f->height; ++y) for (uint32_t x = 0; x < f->width; ++x) {
        const uint32_t tint = f->pixels[(size_t)y * f->width + x].flags >> HD_JOB_TINT_SHIFT & HD_TINT_MASK;
        if (tint) tint_block(out + (size_t)y * scale * pitch + (size_t)x * scale, pitch, tint, scale);
    }
    job_fill_base(f, scale, out, pitch, f->native_area);
    return 0;
}
