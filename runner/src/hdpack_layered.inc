/* Layered-pack render service. Included only by qualified title builds.
 * The default/direct hdpack.c translation unit keeps its original tile
 * representation and operators. Derived records are never serialized. */
typedef struct HdTilePlan {
    HdTile *tile;
    struct HdTilePlan *key_next, *plan_next;
} HdTilePlan;

/* Immutable key ownership and a render-local condition plan. A key's tiles
 * keep definition priority; frame-only gates are resolved once for the whole
 * picture, while position/nearby/mirror gates still use each actual pixel. */
typedef struct HdKeyGroup {
    HdKey key;
    HdTilePlan *first, *last, *plan;
    uint64_t epoch;
    struct HdKeyGroup *next;
} HdKeyGroup;

static HdKeyGroup *s_key_groups[HD_NBUCKETS];
static int        s_groups_ready = 1;
static int        s_use_render_plan;
static uint64_t   s_plan_epoch;
typedef struct {
    HdKey key;
    HdKeyGroup *group;      /* the key's own rules, else the wildcard palette's */
    int valid;
} HdLookup;
#define HD_LOOKUP_SIZE 1024
static HdLookup s_lookup[HD_LOOKUP_SIZE];

static HdKeyGroup *key_group(const HdKey *key, uint32_t hash, int create) {
    unsigned bucket = hash & (HD_NBUCKETS - 1);
    for (HdKeyGroup *g = s_key_groups[bucket]; g; g = g->next)
        if (key_eq(&g->key, key)) return g;
    if (!create) return NULL;
    HdKeyGroup *g = (HdKeyGroup *)calloc(1, sizeof(*g));
    if (!g) { s_groups_ready = 0; return NULL; }
    g->key = *key; g->next = s_key_groups[bucket]; s_key_groups[bucket] = g;
    return g;
}

/* One value for every tile of the picture. */
static int cond_fixed(const HdCond *c) { return c->use_cache && !asks_room(c); }

static void prepare_tile_plan(HdKeyGroup *g) {
    g->epoch = s_plan_epoch; g->plan = NULL;
    HdTilePlan **tail = &g->plan;
    for (HdTilePlan *p = g->first; p; p = p->key_next) {
        HdTile *t = p->tile;
        int pass = 1, fixed = 1;
        for (int i = 0; i < t->ncond; ++i) {
            if (!cond_fixed(t->conds[i])) { fixed = 0; continue; }
            int v = cond_eval(t->conds[i], 0, 0, NULL);
            if (t->neg[i]) v = !v;
            if (!v) { pass = 0; break; }
        }
        if (!pass) continue;
        *tail = p; tail = &p->plan_next;
        /* No lower-priority candidate can beat this constant winner. Earlier
         * dynamic candidates may still win at their own pixels. */
        if (fixed) break;
    }
    *tail = NULL;
}

static HdTile *find_tile_planned(const HdKey *k, int x, int y, const HdMatch *cur) {
#if defined(NESRECOMP_HDPACK_PLAN_REFERENCE) && NESRECOMP_HDPACK_PLAN_REFERENCE
    return find_tile(k, x, y, cur);
#else
    if (!s_groups_ready) return find_tile(k, x, y, cur);
    uint32_t hash = key_hash(k);
    HdLookup *entry = &s_lookup[hash & (HD_LOOKUP_SIZE - 1)];
    if (!entry->valid || !key_eq(&entry->key, k)) {
        entry->key = *k; entry->valid = 1;
        entry->group = key_group(k, hash, 0);
        HdKey other = *k;
        if (!entry->group && !k->is_chr_ram && fallback_index(k->tile_index) >= 0) {
            other.tile_index = fallback_index(k->tile_index);
            entry->group = key_group(&other, key_hash(&other), 0);
            other.palette = 0xffffffffu;
            if (!entry->group) entry->group = key_group(&other, key_hash(&other), 0);
            other.tile_index = k->tile_index;
        }
        other.palette = 0xffffffffu;
        if (!entry->group) entry->group = key_group(&other, key_hash(&other), 0);
    }
    HdKeyGroup *g = entry->group;
    if (!g) return NULL;
    if (g->epoch != s_plan_epoch) prepare_tile_plan(g);
    for (HdTilePlan *p = g->plan; p; p = p->plan_next) {
        HdTile *t = p->tile;
        int pass = 1;
        for (int i = 0; i < t->ncond; ++i) {
            if (cond_fixed(t->conds[i])) continue;
            int v = cond_eval(t->conds[i], x, y, cur);
            if (t->neg[i]) v = !v;
            if (!v) { pass = 0; break; }
        }
        if (pass) return t;
    }
    return NULL;
#endif
}

static int group_add(const HdKey *key, HdTile *t) {
    HdKeyGroup *g = key_group(key, key_hash(key), 1);
    HdTilePlan *p = g ? (HdTilePlan *)calloc(1, sizeof(*p)) : NULL;
    if (!p) { s_groups_ready = 0; return 0; }
    p->tile = t;
    if (g->last) g->last->key_next = p; else g->first = p;
    g->last = p;
    return 1;
}
static void build_key_groups(void) {
    /* A rule keyed by the wildcard palette itself is in the alias table too. */
    for (int i = 0; i < s_all_count && s_groups_ready; ++i)
        if (s_all[i]->key.palette != 0xffffffffu) group_add(&s_all[i]->key, s_all[i]);
    for (int i = 0; i < HD_NBUCKETS && s_groups_ready; ++i)
        for (HdAlias *a = s_alias_buckets[i]; a && s_groups_ready; a = a->next)
            group_add(&a->key, a->tile);
}

static HdTile *match_bg_planned(const HdPixel *p, int x, int y) {
    HdMatch cur; HdKey k = bg_key(p, &cur);
    return find_tile_planned(&k, x, y, &cur);
}
static HdTile *match_sprite_planned(const HdSprite *sp, int x, int y) {
    HdMatch cur; HdKey k = sprite_key(sp, &cur);
    return find_tile_planned(&k, x, y, &cur);
}

static void blend_bg_rows(uint32_t *dst, int hd_w, const HdBg *b, int first_y, int s) {
    const HdBgImg *im = b->img;
    for (int y = first_y * s; y < 240 * s; ++y) {
        const int ox = b->rows[y / s].x * s, oy = b->rows[y / s].y * s;
        const int left = ox < 0 ? -ox : 0;
        const int right = im->w - ox < hd_w ? im->w - ox : hd_w;
        if (left >= right || y < -oy || y >= im->h - oy) continue;
        uint32_t *out = dst + (long)y * hd_w + left;
        for (int x = left; x < right; ++x) {
            uint32_t v = hdpack_page_pixel(&im->image->pages, (uint32_t)(x + ox), (uint32_t)(y + oy));
            if (b->brightness != 255) v = adjust_brightness(v, b->brightness);
            uint32_t a = v >> 24;
            if (a) {
                if (b->blend == 1) *out = sat_add(*out, v);
                else if (b->blend == 2) *out = sat_sub(*out, v);
                else if (a == 0xff) *out = v;
                else *out = blend_over(*out, v);
            }
            ++out;
        }
    }
}

static void upscale_planned(const uint32_t *native_fb, int native_w, uint32_t *hd_buf,
                            int s, int hd_w, int hide_orig) {
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < native_w; ++x) {
            int i = y * native_w + x;
            const HdPixel *p = &s_pixels[i];
            fill_block(hd_buf + (long)(y * s) * hd_w + (long)x * s, hd_w,
                       base_color(p, native_fb[i]), s);
        }
    for (int i = 0; i < s_band_behind; ++i)
        blend_bg_rows(hd_buf, hd_w, s_actbg[i], s_hud_rows, s);
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < native_w; ++x) {
            const HdPixel *p = &s_pixels[y * native_w + x];
            const HdSprite *sprites = s_sprites + p->sp_first;
            uint32_t *dst = hd_buf + (long)(y * s) * hd_w + (long)x * s;
            for (int k = p->sp_count - 1; k >= 0; --k)
                if (sprites[k].behind)
                    draw_sprite(dst, hd_w, &sprites[k], match_sprite_planned(&sprites[k], x, y), s);
        }
    for (int i = s_band_behind; i < s_band_mid; ++i)
        blend_bg_rows(hd_buf, hd_w, s_actbg[i], s_hud_rows, s);
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < native_w; ++x) {
            const HdPixel *p = &s_pixels[y * native_w + x];
            if (p->bg_has)
                draw_bg_tile(hd_buf + (long)(y * s) * hd_w + (long)x * s, hd_w, p,
                             match_bg_planned(p, x, y), hide_orig, s);
        }
    for (int i = s_band_mid; i < s_band_fg; ++i)
        blend_bg_rows(hd_buf, hd_w, s_actbg[i], 0, s);
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < native_w; ++x) {
            const HdPixel *p = &s_pixels[y * native_w + x];
            const HdSprite *sprites = s_sprites + p->sp_first;
            uint32_t *dst = hd_buf + (long)(y * s) * hd_w + (long)x * s;
            for (int k = front_sprite_end(p, sprites) - 1; k >= 0; --k)
                if (!sprites[k].behind)
                    draw_sprite(dst, hd_w, &sprites[k], match_sprite_planned(&sprites[k], x, y), s);
        }
    for (int i = s_band_fg; i < s_nact; ++i)
        blend_bg_rows(hd_buf, hd_w, s_actbg[i], 0, s);
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < native_w; ++x) {
            const uint32_t tint = s_pixels[y * native_w + x].tint;
            if (tint) tint_block(hd_buf + (long)(y * s) * hd_w + (long)x * s, (size_t)hd_w, tint, (unsigned)s);
        }
}

static void hd_layer_prepare(void) {
    s_use_render_plan = s_bg_count > 0;
    if (s_use_render_plan) build_key_groups();
    printf("[HDPack] render service: %s\n", s_use_render_plan ? "layer-row plan" : "direct pixels");
}
static void hd_layer_unload(void) {
    for (int i = 0; i < HD_NBUCKETS; ++i) {
        HdKeyGroup *g = s_key_groups[i];
        while (g) {
            HdKeyGroup *next = g->next;
            HdTilePlan *p = g->first;
            while (p) { HdTilePlan *pn = p->key_next; free(p); p = pn; }
            free(g); g = next;
        }
        s_key_groups[i] = NULL;
    }
    memset(s_lookup, 0, sizeof(s_lookup));
    s_groups_ready = 1; s_plan_epoch = 0; s_use_render_plan = 0;
}
static int hd_layer_upscale(const uint32_t *native, int width, uint32_t *out,
                            int scale, int hd_width, int hide_original) {
#if defined(NESRECOMP_HDPACK_PLAN_REFERENCE) && NESRECOMP_HDPACK_PLAN_REFERENCE
    (void)native;(void)width;(void)out;(void)scale;(void)hd_width;(void)hide_original;
    return 0;
#else
    if (!s_use_render_plan) return 0;
    if (++s_plan_epoch == 0) {
        ++s_plan_epoch;
        for (int i = 0; i < HD_NBUCKETS; ++i)
            for (HdKeyGroup *g = s_key_groups[i]; g; g = g->next) g->epoch = 0;
    }
    upscale_planned(native, width, out, scale, hd_width, hide_original);
    return 1;
#endif
}
