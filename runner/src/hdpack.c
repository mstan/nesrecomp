/*
 * hdpack.c — Mesen HD Pack loader, tile index, and HD upscaler.
 *
 * See runner/HDPACK.md for the format spec and integration model. Matching is
 * byte-compatible with Mesen2 Core/NES/HdPacks (HdData.h / HdPackLoader.cpp /
 * HdNesPack.cpp). Pictures decode in hdpack_image.cpp; a PNG it does not take
 * goes to stb_image (implemented in chr_codec.c).
 */
#include "hdpack.h"
#include "hdpack_audio.h"
#include "hdpack_image.h"
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "stb_image.h"   /* declarations only; impl lives in chr_codec.c */

/* Runtime state the <condition> engine reads (defined in runtime.c / ppu). */
#ifdef NESRECOMP_CYCLE_HDPACK
#ifndef NESRECOMP_CYCLE_HDPACK_MODS
#include "cyc_user_path.h"
#endif
#include "cyc_core.h"
#include "cyc_mod.h"
#include "cyc_ring.h"
#include "cyc_render.h"
#include "hw_internal.h"
#define g_ram hw.ram
#define g_frame_count cyc_ring_frame
#else
extern uint8_t  g_ram[0x0800];
extern uint64_t g_frame_count;
#endif

/* ── Tile key + entry ─────────────────────────────────────────────────────── */

typedef struct {
    uint32_t palette;       /* PaletteColors (Mesen layout) */
    uint8_t  tile16[16];    /* CHR-RAM tile bytes (content match) */
    int32_t  tile_index;    /* CHR-ROM absolute tile index (index match) */
    int      is_chr_ram;    /* match mode for this key */
} HdKey;

struct HdCond;  /* fwd (defined with the condition engine below) */

typedef struct HdTile {
    HdKey          key;
    const uint32_t *data;           /* w*h premultiplied ARGB8888, shared (s_arts) */
    int            w, h;            /* 8*scale each */
    int            brightness;      /* 0..255 (or >255 for HDR; rare) */
    int            has_transparent; /* any pixel with alpha != 0xFF */
    int            fully_transparent;
    uint32_t       job_image;      /* its entry in s_arts; also the published asset ID */
    struct HdCond **conds; int *neg; int ncond;  /* [cond] gate; 0 = unconditional */
    struct HdTile *next;            /* primary hash chain */
} HdTile;

/* Resolve a '&'-separated [cond] prefix into HdCond* + negation arrays (defined
 * with the condition engine below). An undefined name is counted and left
 * out, as in Mesen: the rule keeps its other conditions. Returns the number of
 * undefined names. */
static int resolve_cond_list(const char *cond_str, struct HdCond ***out_c,
                             int **out_n, int *out_count);

/* Wildcard-palette alias node: a `defaultTile=Y` entry is reachable both by its
 * exact palette key (primary table) and by a 0xFFFFFFFF wildcard key. */
typedef struct HdAlias {
    HdKey            key;           /* palette == 0xFFFFFFFF */
    HdTile          *tile;
    struct HdAlias  *next;
} HdAlias;

/* ── Pictures ─────────────────────────────────────────────────────────────── */

/* A PNG by its manifest name, decoded once. NULL image: it failed to load. */
typedef struct {
    char     name[256];
    HdImage *image;
    int      used;          /* a background draws it: it outlives the parsing */
} HdPicture;

/* ── Module state ─────────────────────────────────────────────────────────── */

#define HD_NBUCKETS 4096   /* power of two */

int               hdpack_loaded = 0;
static int        s_scale = 1;
static int        s_version = 0;
static int        s_is_chr_ram = 0;
static char       s_dir[512];

static HdPicture *s_pictures = NULL;
static int        s_picture_count = 0, s_picture_cap = 0;
static const HdImage **s_sheets = NULL; /* <img> lines, by index; parsing only */
static int        s_sheet_count = 0, s_sheet_cap = 0;

static HdTile    *s_buckets[HD_NBUCKETS], *s_bucket_tails[HD_NBUCKETS];
static HdAlias   *s_alias_buckets[HD_NBUCKETS], *s_alias_tails[HD_NBUCKETS];

static HdTile   **s_all = NULL;        /* every tile (for cleanup) */
static int        s_all_count = 0, s_all_cap = 0;

/* The distinct tile pictures. Packs repeat the same cell under many rules. */
typedef struct {
    uint32_t *data;
    int       w, h, brightness;
    uint32_t  hash;
    int       next;                     /* hash chain, -1 ends */
} HdArt;
static HdArt     *s_arts = NULL;
static int        s_art_count = 0, s_art_cap = 0;
static int       *s_art_buckets = NULL; /* s_art_cap entries, a power of two */

/* <fallback>: a CHR-ROM tile without rules uses another tile's. -1: none. */
static int32_t   *s_fallback = NULL;
static uint32_t   s_fallback_size = 0;
static int        s_auto_fallback = 0;  /* <options>automaticFallbackTiles */
static int        s_unlimited_sprites = 0; /* <options>disableSpriteLimit */

static HdPixel   *s_pixels = NULL;     /* side channel, native_w*240 */
static HdSprite  *s_sprites = NULL;    /* native_w*240*HD_PIXEL_SPRITES records, and
                                        * as many again for runs <addition> extends */
static int        s_native_w = 0;

static int        s_skipped_cond = 0;  /* tile rules naming an undefined condition */
static int        s_overscan[4] = {0,0,0,0}; /* top,right,bottom,left (parsed; clip TODO) */
static int        s_has_overscan = 0;
static int        s_disable_orig = 0;  /* <options>disableOriginalTiles */
static int        s_audio_invalid;

/* ── <condition> engine (mirrors Mesen HdPackConditions.h) ─────────────────── */

typedef enum {
    CT_MEM_CHECK, CT_MEM_CHECK_CONST,        /* operandA op operandB / const */
    CT_FRAME_RANGE,                          /* frame % A >= B */
    CT_TILE_AT_POS, CT_SPRITE_AT_POS,        /* fixed screen pos (per-frame) */
    CT_TILE_NEARBY, CT_SPRITE_NEARBY,        /* current pixel +- delta (per-pixel) */
    CT_POS_X, CT_POS_Y, CT_ORIGIN_X, CT_ORIGIN_Y,
    CT_HMIRROR, CT_VMIRROR,                  /* built-in: current tile's flip flags */
    CT_BG_PRIORITY, CT_SPRITE_PALETTE,       /* built-in: current sprite's attributes */
    CT_UNKNOWN,
} HdCondType;

typedef enum { OP_EQ, OP_NE, OP_GT, OP_LT, OP_LE, OP_GE } HdCondOp;

typedef struct HdCond {
    char        name[64];
    HdCondType  type;
    HdCondOp    op;
    uint32_t    operandA;      /* mem address (low 16) | 0x80000000 for PPU; or frame modulo; or pos operand */
    uint32_t    operandB;      /* mem address / constant / frame threshold */
    uint8_t     mask;          /* memory-check mask (default 0xFF) */
    int         is_ppu;        /* operandA targets PPU memory */
    /* tile/sprite at/nearby: */
    int         x, y;          /* pixel pos (at) or signed tile delta (nearby) */
    int32_t     tile_index;    /* CHR-ROM index, or -1 = CHR-RAM content match */
    uint8_t     tile16[16];
    uint32_t    palette;
    int         ignore_palette;
    int         use_cache;     /* 1 = constant per frame (cache result) */
    /* per-frame cache: */
    uint64_t    cached_frame;
    int         cached_val;
    struct HdCond *next;       /* name hash chain */
    int         index;         /* in s_cond_all, set by finalize_backgrounds */
} HdCond;

#define HDCOND_NBUCKETS 8192
static HdCond *s_cond_buckets[HDCOND_NBUCKETS];
static HdCond **s_cond_all = NULL; static int s_cond_count = 0, s_cond_cap = 0;
static int     s_missing_cond = 0; /* background referenced an undefined condition */

/* ── <background> layers ───────────────────────────────────────────────────── */

typedef struct {
    HdImage  *image;
    int       w, h;
    uint32_t  job_image;
} HdBgImg;

typedef struct HdBg {
    HdBgImg  *img;
    int       brightness;    /* 0..255 */
    float     hscroll, vscroll;
    int       priority;      /* 0..39 (default 10) */
    int       left, top;     /* pixel offset into the PNG (NES px) */
    int       blend;         /* 0 alpha, 1 add, 2 subtract */
    HdCond  **conds; int *neg; int ncond;  /* ANDed conditions; neg[i]=='!'  */
    int       active;        /* recomputed per frame */
    const HdJobOffset *rows; /* while active: left/top plus the scroll of each native row */
} HdBg;

static HdBg     *s_bgs = NULL; static int s_bg_count = 0, s_bg_cap = 0;
static HdBgImg **s_bgimgs = NULL; static int s_bgimg_count = 0, s_bgimg_cap = 0;
static HdBg    **s_bg_sorted = NULL;  /* by ascending priority */
static int       s_bg_unrenderable = 0; /* parsed but PNG missing */
static HdBg    **s_actbg = NULL;        /* active this frame (ascending priority) */
/* A pack may list thousands of alternatives a priority. Each layer is filed
 * under the one of its conditions the fewest others share, so a frame looks
 * only at the lists whose condition holds. The last list has no condition. */
typedef struct { HdCond *cond; int neg, first, count; } HdBgList;
static HdBgList *s_bg_lists = NULL; static int s_bg_list_count = 0;
static int      *s_bg_listed = NULL;    /* indices into s_bg_sorted, ascending in a list */
/* Active layers by priority: [0,behind) under everything (0-9), [behind,mid)
 * between the behind-BG sprites and the BG tile (10-19), [mid,fg) under the
 * front sprites (20-29), [fg,nact) on top (30-39). */
static int       s_nact = 0, s_band_behind = 0, s_band_mid = 0, s_band_fg = 0;
static int       s_hud_rows = 0;        /* top native rows masked by an opaque HUD overlay */
enum { HD_PRIORITIES = 40 };            /* one active layer each */
static HdJobOffset s_layer_rows[HD_PRIORITIES][240];
static HdJobOffset s_line_scroll[240];

static int hd_jobs_owns_assets(void);
static void hd_jobs_unload(void);

/* ── Small helpers ────────────────────────────────────────────────────────── */

#if defined(NESRECOMP_HDPACK_LAYER_PLANS) && NESRECOMP_HDPACK_LAYER_PLANS
static void hd_layer_prepare(void);
static void hd_layer_unload(void);
static int hd_layer_upscale(const uint32_t *, int, uint32_t *, int, int, int);
#endif

static int hd_additions_apply(void);
static void hd_additions_undo(void);
static void hd_additions_unload(void);

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int hex_nib(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
}
static uint32_t hex_u32(const char *s) {
    uint32_t v = 0;
    while (*s && isxdigit((unsigned char)*s)) v = (v << 4) | (uint32_t)hex_nib(*s++);
    return v;
}
static uint8_t hex_byte(const char *s) { return (uint8_t)((hex_nib(s[0]) << 4) | hex_nib(s[1])); }

/* Split `s` (modified in place) on ',' into up to max tokens. Returns count. */
static int split_commas(char *s, char **out, int max) {
    int n = 0;
    char *p = s;
    while (n < max) {
        out[n++] = p;
        char *c = strchr(p, ',');
        if (!c) break;
        *c = '\0';
        p = c + 1;
    }
    return n;
}

static char *rstrip(char *s) {
    int n = (int)strlen(s);
    while (n > 0 && (s[n-1] == '\n' || s[n-1] == '\r' || s[n-1] == ' ' || s[n-1] == '\t'))
        s[--n] = '\0';
    return s;
}

/* ── Key hashing / equality (mirrors HdTileKey) ───────────────────────────── */

static uint32_t key_hash(const HdKey *k) {
    if (k->is_chr_ram) {
        uint8_t buf[20];
        memcpy(buf, &k->palette, 4);
        memcpy(buf + 4, k->tile16, 16);
        uint32_t r = 0;
        for (int i = 0; i < 20; i += 4) {
            uint32_t c; memcpy(&c, buf + i, 4);
            r += c; r = (r << 2) | (r >> 30);
        }
        return r;
    }
    return (uint32_t)k->tile_index ^ k->palette;
}

static int key_eq(const HdKey *a, const HdKey *b) {
    if (a->is_chr_ram != b->is_chr_ram) return 0;
    if (a->is_chr_ram)
        return a->palette == b->palette && memcmp(a->tile16, b->tile16, 16) == 0;
    return a->tile_index == b->tile_index && a->palette == b->palette;
}

/* The tile a rule is being matched for. Background layers have none. */
typedef struct {
    uint8_t ox, oy, hm, vm, behind;
    int     sprite;                    /* 0, or 1 + the sprite palette number */
} HdMatch;

static HdRoomChange s_change;          /* two rooms in view, while s_in_change */
static int          s_in_change;

/* Evaluate a tile/background's [cond] gate at pixel (x,y) (impl below). */
static int cond_eval(struct HdCond *c, int x, int y, const HdMatch *cur);

static int tile_conds_pass(const HdTile *t, int x, int y, const HdMatch *cur) {
    for (int i = 0; i < t->ncond; i++) {
        int v = cond_eval(t->conds[i], x, y, cur);
        if (t->neg[i]) v = !v;
        if (!v) return 0;
    }
    return 1;
}

static int32_t fallback_index(int32_t index) {
    return index >= 0 && (uint32_t)index < s_fallback_size ? s_fallback[index] : -1;
}
static void set_fallback(uint32_t from, uint32_t to) {
    enum { MOST = 1 << 20 };            /* 16 MiB of CHR */
    if (from >= MOST || to >= MOST) return;
    if (from >= s_fallback_size) {
        uint32_t size = s_fallback_size ? s_fallback_size : 1024;
        while (size <= from) size *= 2;
        int32_t *grown = (int32_t *)realloc(s_fallback, size * sizeof(*grown));
        if (!grown) return;
        for (uint32_t i = s_fallback_size; i < size; i++) grown[i] = -1;
        s_fallback = grown; s_fallback_size = size;
    }
    s_fallback[from] = (int32_t)to;
}

/* The first rule in manifest order whose conditions all pass. *known: the key
 * has rules at all, and then no other key is consulted. */
static HdTile *find_rule(const HdKey *k, int x, int y, const HdMatch *cur, int *known) {
    for (HdTile *t = s_buckets[key_hash(k) & (HD_NBUCKETS - 1)]; t; t = t->next) {
        if (!key_eq(&t->key, k)) continue;
        *known = 1;
        if (tile_conds_pass(t, x, y, cur)) return t;
    }
    return NULL;
}
static HdTile *find_wildcard(const HdKey *k, int x, int y, const HdMatch *cur, int *known) {
    HdKey wk = *k;
    wk.palette = 0xFFFFFFFFu;
    for (HdAlias *a = s_alias_buckets[key_hash(&wk) & (HD_NBUCKETS - 1)]; a; a = a->next) {
        if (!key_eq(&a->key, &wk)) continue;
        *known = 1;
        if (tile_conds_pass(a->tile, x, y, cur)) return a->tile;
    }
    return NULL;
}
/* Lookup for key `k` at pixel (x,y), as Mesen's GetMatchingTile: the tile's own
 * rules, else its fallback tile's, else the fallback's and then its own rules
 * for the wildcard palette (0xFFFFFFFF, defaultTile=Y). */
static HdTile *find_tile(const HdKey *k, int x, int y, const HdMatch *cur) {
    int known = 0;
    HdTile *t = find_rule(k, x, y, cur, &known);
    if (known) return t;
    if (!k->is_chr_ram && fallback_index(k->tile_index) >= 0) {
        HdKey fk = *k;
        fk.tile_index = fallback_index(k->tile_index);
        t = find_rule(&fk, x, y, cur, &known);
        if (!known) t = find_wildcard(&fk, x, y, cur, &known);
        if (known) return t;
    }
    return find_wildcard(k, x, y, cur, &known);
}

static void track_tile(HdTile *t) {
    if (s_all_count == s_all_cap) {
        s_all_cap = s_all_cap ? s_all_cap * 2 : 256;
        s_all = (HdTile **)realloc(s_all, s_all_cap * sizeof(HdTile *));
    }
    s_all[s_all_count++] = t;
}

/* Takes over `data` and returns the art's index, an earlier one's if it looks
 * the same; -1 when out of memory. */
static int art_add(uint32_t *data, int w, int h, int brightness) {
    if (s_art_count == s_art_cap) {
        int cap = s_art_cap ? s_art_cap * 2 : 1024;
        HdArt *arts = (HdArt *)realloc(s_arts, (size_t)cap * sizeof(*arts));
        if (arts) s_arts = arts;
        int *buckets = arts ? (int *)malloc((size_t)cap * sizeof(*buckets)) : NULL;
        if (!buckets) { free(data); return -1; }
        for (int i = 0; i < cap; i++) buckets[i] = -1;
        for (int i = 0; i < s_art_count; i++) {
            int *at = &buckets[s_arts[i].hash & (uint32_t)(cap - 1)];
            s_arts[i].next = *at; *at = i;
        }
        free(s_art_buckets); s_art_buckets = buckets; s_art_cap = cap;
    }
    const size_t n = (size_t)w * h;
    uint32_t hash = (uint32_t)brightness;
    for (size_t i = 0; i < n; i++) { hash = (hash ^ data[i]) * 16777619u; hash ^= hash >> 15; }
    int *bucket = &s_art_buckets[hash & (uint32_t)(s_art_cap - 1)];
    for (int i = *bucket; i >= 0; i = s_arts[i].next) {
        const HdArt *a = &s_arts[i];
        if (a->hash == hash && a->brightness == brightness && a->w == w && a->h == h &&
            !memcmp(a->data, data, n * sizeof(*data))) { free(data); return i; }
    }
    HdArt *a = &s_arts[s_art_count];
    a->data = data; a->w = w; a->h = h; a->brightness = brightness;
    a->hash = hash; a->next = *bucket;
    *bucket = s_art_count;
    return s_art_count++;
}

static void register_tile(HdTile *t, int default_tile) {
    uint32_t h = key_hash(&t->key) & (HD_NBUCKETS - 1);
    t->next = NULL;
    if (s_bucket_tails[h]) s_bucket_tails[h]->next = t; else s_buckets[h] = t;
    s_bucket_tails[h] = t;
    track_tile(t);

    if (default_tile || t->key.palette == 0xFFFFFFFFu) {
        HdKey wk = t->key;
        wk.palette = 0xFFFFFFFFu;
        HdAlias *a = (HdAlias *)calloc(1, sizeof(HdAlias));
        a->key = wk; a->tile = t;
        uint32_t wh = key_hash(&wk) & (HD_NBUCKETS - 1);
        if (s_alias_tails[wh]) s_alias_tails[wh]->next = a; else s_alias_buckets[wh] = a;
        s_alias_tails[wh] = a;
    }
}

/* ── PNG sheet loading ────────────────────────────────────────────────────── */

static int safe_image_name(const char *name) {
    if(!name || !*name || *name=='/' || *name=='\\' || strchr(name,':'))return 0;
    const char *start=name;
    for(const char *p=name;;p++)if(!*p || *p=='/' || *p=='\\') {
        if(p==start || (p-start==1 && start[0]=='.') || (p-start==2 && start[0]=='.' && start[1]=='.'))return 0;
        if(!*p)break;
        start=p+1;
    }
    return 1;
}
static HdPicture *picture_slot(const char *name) {
    if (s_picture_count == s_picture_cap) {
        int cap = s_picture_cap ? s_picture_cap * 2 : 64;
        HdPicture *grown = (HdPicture *)realloc(s_pictures, (size_t)cap * sizeof(*grown));
        if (!grown) return NULL;
        s_pictures = grown; s_picture_cap = cap;
    }
    HdPicture *p = &s_pictures[s_picture_count++];
    memset(p, 0, sizeof(*p));
    snprintf(p->name, sizeof(p->name), "%s", name);
    return p;
}
static HdPicture *picture_find(const char *name) {
    for (int i = 0; i < s_picture_count; i++)
        if (!strcmp(s_pictures[i].name, name)) return &s_pictures[i];
    return NULL;
}
/* Decodes the pictures added since `first` side by side, each at most once. */
static void pictures_load(int first) {
    int count = s_picture_count - first;
    if (count <= 0) return;
    enum { PATH = 768 };
    char *paths = (char *)malloc((size_t)count * PATH);
    const char **names = (const char **)malloc((size_t)count * sizeof(*names));
    HdImage **images = (HdImage **)calloc((size_t)count, sizeof(*images));
    if (paths && names && images) {
        for (int i = 0; i < count; i++) {
            char *path = paths + (size_t)i * PATH;
            snprintf(path, PATH, "%s/%s", s_dir, s_pictures[first + i].name);
            names[i] = path;
        }
        hdpack_images_load(names, (size_t)count, images);
        for (int i = 0; i < count; i++) {
            if (!images[i]) {           /* another kind of PNG, or an error to name */
                int w, h, comp;
                unsigned char *rgba = stbi_load(names[i], &w, &h, &comp, 4);
                if (rgba) images[i] = hdpack_image_from_rgba(rgba, (uint32_t)w, (uint32_t)h);
                if (!images[i])
                    fprintf(stderr, "[HDPack] PNG load failed: %s (%s)\n", names[i],
                            rgba ? "too large" : stbi_failure_reason());
                if (rgba) stbi_image_free(rgba);
            }
            s_pictures[first + i].image = images[i];
        }
    }
    free(paths); free(names); free(images);
}
static void picture_want(const char *name) {
    if (safe_image_name(name) && !picture_find(name)) picture_slot(name);
}
static HdPicture *picture_get(const char *name) {
    if (!safe_image_name(name)) { fprintf(stderr, "[HDPack] Unsafe image path rejected\n"); return NULL; }
    HdPicture *p = picture_find(name);
    if (!p) {
        if (!picture_slot(name)) return NULL;
        pictures_load(s_picture_count - 1);
        p = &s_pictures[s_picture_count - 1];
    }
    return p->image ? p : NULL;
}
/* After parsing, tile sheets have been cut into arts; backgrounds keep theirs. */
static void pictures_free(int keep_used) {
    for (int i = 0; i < s_picture_count; i++)
        if (!keep_used || !s_pictures[i].used) hdpack_image_free(s_pictures[i].image);
    free(s_pictures); s_pictures = NULL; s_picture_count = s_picture_cap = 0;
    free((void *)s_sheets); s_sheets = NULL; s_sheet_cap = 0;
}
static void load_sheet(const char *name) {
    const HdPicture *p = picture_get(name);
    if (!p) return;
    if (s_sheet_count == s_sheet_cap) {
        s_sheet_cap = s_sheet_cap ? s_sheet_cap * 2 : 8;
        s_sheets = (const HdImage **)realloc((void *)s_sheets, s_sheet_cap * sizeof(*s_sheets));
    }
    s_sheets[s_sheet_count++] = p->image;
}

/* ── <tile> processing ────────────────────────────────────────────────────── */

static void process_tile(const char *cond_str, char *rest) {
    char *tok[32];
    int n = split_commas(rest, tok, 32);
    if (n < 7) return;
    for (int i = 0; i < n; i++) tok[i] = rstrip(tok[i]);

    HdKey key; memset(&key, 0, sizeof(key));
    int bitmap_index, X, Y, default_tile, brightness;
    int idx = 0;

    if (s_version < 100) {
        /* legacy: tileIdx, img, palR, palG, palB, X, Y, brightness, default[, 16 dec bytes] */
        if (n < 9) return;
        key.tile_index = atoi(tok[idx++]);
        bitmap_index   = atoi(tok[idx++]);
        int pr = atoi(tok[idx++]), pg = atoi(tok[idx++]), pb = atoi(tok[idx++]);
        key.palette = ((uint32_t)pr << 16) | ((uint32_t)pg << 8) | (uint32_t)pb;
        X = atoi(tok[idx++]); Y = atoi(tok[idx++]);
        brightness = (int)(atof(tok[idx++]) * 255.0);
        default_tile = (tok[idx][0] == 'Y' || tok[idx][0] == 'y'); idx++;
        if (n >= 24) {  /* CHR-RAM: 16 decimal bytes appended */
            key.is_chr_ram = 1;
            for (int i = 0; i < 16 && idx < n; i++) key.tile16[i] = (uint8_t)atoi(tok[idx++]);
        }
    } else {
        /* modern: img, tileData, palData, X, Y, brightness, default[, chrBank, tileIdx] */
        bitmap_index = atoi(tok[idx++]);
        const char *tile_data = tok[idx++];
        const char *pal_data  = tok[idx++];
        if (strlen(tile_data) >= 32) {
            key.is_chr_ram = 1;
            for (int i = 0; i < 16; i++) key.tile16[i] = hex_byte(tile_data + i * 2);
            key.tile_index = -1;
        } else {
            key.is_chr_ram = 0;
            key.tile_index = (s_version <= 102) ? atoi(tile_data) : (int32_t)hex_u32(tile_data);
        }
        key.palette = hex_u32(pal_data);
        X = atoi(tok[idx++]); Y = atoi(tok[idx++]);
        brightness = (int)(atof(tok[idx++]) * 255.0);
        default_tile = (tok[idx][0] == 'Y' || tok[idx][0] == 'y'); idx++;
        /* trailing chrBank/tileIndex (CHR-RAM) are not used for matching */
    }

    if (bitmap_index < 0 || bitmap_index >= s_sheet_count) {
        fprintf(stderr, "[HDPack] tile references missing img %d\n", bitmap_index);
        return;
    }
    if (brightness < 0) brightness = 0;

    const HdImage *sh = s_sheets[bitmap_index];
    int W = 8 * s_scale, H = 8 * s_scale;
    if (X < 0 || Y < 0 || (int64_t)X + W > sh->width || (int64_t)Y + H > sh->height) {
        fprintf(stderr, "[HDPack] tile block out of bounds (img %d, %d,%d %dx%d in %ux%u)\n",
                bitmap_index, X, Y, W, H, (unsigned)sh->width, (unsigned)sh->height);
        return;
    }

    struct HdCond **tc = NULL; int *tn = NULL; int tcn = 0;
    if (resolve_cond_list(cond_str, &tc, &tn, &tcn)) s_skipped_cond++;

    HdTile *t = (HdTile *)calloc(1, sizeof(HdTile));
    t->key = key;
    t->w = W; t->h = H;
    t->conds = tc; t->neg = tn; t->ncond = tcn;
    t->brightness = brightness;
    uint32_t *data = (uint32_t *)malloc((size_t)W * H * sizeof(uint32_t));
    t->has_transparent = 0;
    t->fully_transparent = 1;
    for (int y = 0; y < H; y++) {
        uint32_t *dst = data + (size_t)y * W;
        for (int x = 0; x < W; x++) {
            uint32_t v = hdpack_page_pixel(&sh->pages, (uint32_t)(X + x), (uint32_t)(Y + y));
            dst[x] = v;
            if ((v & 0xFF000000u) != 0xFF000000u) t->has_transparent = 1;
            if (v & 0xFF000000u) t->fully_transparent = 0;
        }
    }
    const int art = art_add(data, W, H, brightness);
    if (art < 0) { free(tc); free(tn); free(t); return; }
    t->job_image = (uint32_t)art; t->data = s_arts[art].data;
    register_tile(t, default_tile);
}

/* ── <condition> parsing ──────────────────────────────────────────────────── */

static uint32_t name_hash(const char *s) {
    uint32_t h = 5381; while (*s) h = h * 33u + (uint8_t)*s++; return h;
}
static HdCond *cond_find(const char *name) {
    for (HdCond *c = s_cond_buckets[name_hash(name) & (HDCOND_NBUCKETS - 1)]; c; c = c->next)
        if (!strcmp(c->name, name)) return c;
    return NULL;
}

/* '&'-separated [cond] string -> HdCond* + negation arrays (see fwd decl). */
static int resolve_cond_list(const char *cond_str, struct HdCond ***out_c,
                             int **out_n, int *out_count) {
    *out_c = NULL; *out_n = NULL; *out_count = 0;
    if (!cond_str || !cond_str[0]) return 0;
    char buf[2048];
    snprintf(buf, sizeof(buf), "%s", cond_str);
    char *parts[64]; int np = 0, used = 0, undefined = 0; char *p = buf;
    while (np < 64) { parts[np++] = p; char *amp = strchr(p, '&'); if (!amp) break; *amp = '\0'; p = amp + 1; }
    HdCond **cc = (HdCond **)calloc(np, sizeof(HdCond *));
    int     *nn = (int *)calloc(np, sizeof(int));
    for (int i = 0; i < np; i++) {
        char *nm = rstrip(parts[i]);
        while (*nm == ' ' || *nm == '\t') nm++;
        int neg = 0;
        if (*nm == '!') { neg = 1; nm++; }
        HdCond *c = cond_find(nm);
        if (!c) { undefined++; continue; }
        cc[used] = c; nn[used++] = neg;
    }
    *out_c = cc; *out_n = nn; *out_count = used;
    return undefined;
}
static int parse_op(const char *s, HdCondOp *out) {
    if (!strcmp(s, "=="))      *out = OP_EQ;
    else if (!strcmp(s, "!=")) *out = OP_NE;
    else if (!strcmp(s, ">"))  *out = OP_GT;
    else if (!strcmp(s, "<"))  *out = OP_LT;
    else if (!strcmp(s, "<=")) *out = OP_LE;
    else if (!strcmp(s, ">=")) *out = OP_GE;
    else return 0;
    return 1;
}
/* Parse a tile-data token: 32 hex chars = CHR-RAM content (->tile16, index -1);
 * otherwise a tile index, decimal before version 104. */
static void parse_tiledata(HdCond *c, const char *s) {
    if ((int)strlen(s) >= 32) {
        c->tile_index = -1;
        for (int i = 0; i < 16; i++) c->tile16[i] = hex_byte(s + i * 2);
    } else {
        c->tile_index = s_version < 104 ? atoi(s) : (int32_t)hex_u32(s);
    }
}

static void cond_register(HdCond *c) {
    if (s_cond_count == s_cond_cap) {
        s_cond_cap = s_cond_cap ? s_cond_cap * 2 : 512;
        s_cond_all = (HdCond **)realloc(s_cond_all, s_cond_cap * sizeof(HdCond *));
    }
    s_cond_all[s_cond_count++] = c;
    uint32_t h = name_hash(c->name) & (HDCOND_NBUCKETS - 1);
    c->next = s_cond_buckets[h];
    s_cond_buckets[h] = c;
}

/* Built-in conditions Mesen exposes without a <condition> line: they test the
 * flip flags and attributes of the tile currently being drawn. Registered
 * before parsing so tile rules naming them resolve. */
static void register_builtin_conds(void) {
    static const struct { const char *name; HdCondType type; uint32_t operand; } builtins[] = {
        { "hmirror", CT_HMIRROR, 0 }, { "vmirror", CT_VMIRROR, 0 },
        { "bgpriority", CT_BG_PRIORITY, 0 },
        { "sppalette0", CT_SPRITE_PALETTE, 0 }, { "sppalette1", CT_SPRITE_PALETTE, 1 },
        { "sppalette2", CT_SPRITE_PALETTE, 2 }, { "sppalette3", CT_SPRITE_PALETTE, 3 },
    };
    for (int i = 0; i < (int)(sizeof(builtins) / sizeof(builtins[0])); i++) {
        HdCond *c = (HdCond *)calloc(1, sizeof(HdCond));
        snprintf(c->name, sizeof(c->name), "%s", builtins[i].name);
        c->type = builtins[i].type;
        c->operandA = builtins[i].operand;
        c->tile_index = -1;
        c->use_cache = 0;   /* per-pixel: depends on the tile being matched */
        cond_register(c);
    }
}

static void process_condition(char *rest) {
    char *tok[16];
    int n = split_commas(rest, tok, 16);
    if (n < 2) return;
    for (int i = 0; i < n; i++) tok[i] = rstrip(tok[i]);

    HdCond *c = (HdCond *)calloc(1, sizeof(HdCond));
    snprintf(c->name, sizeof(c->name), "%s", tok[0]);
    c->mask = 0xFF;
    c->tile_index = -1;
    c->use_cache = 1;
    const char *ty = tok[1];

    if (!strcmp(ty, "memoryCheck") || !strcmp(ty, "ppuMemoryCheck")) {
        if (n < 5 || !parse_op(tok[3], &c->op)) { free(c); return; }
        c->type = CT_MEM_CHECK;
        c->is_ppu = (ty[0] == 'p');
        c->operandA = hex_u32(tok[2]);
        c->operandB = hex_u32(tok[4]);
        if (n >= 6) c->mask = (uint8_t)hex_u32(tok[5]);
    } else if (!strcmp(ty, "memoryCheckConstant") || !strcmp(ty, "ppuMemoryCheckConstant")) {
        if (n < 5 || !parse_op(tok[3], &c->op)) { free(c); return; }
        c->type = CT_MEM_CHECK_CONST;
        c->is_ppu = (ty[0] == 'p');
        c->operandA = hex_u32(tok[2]);
        c->operandB = hex_u32(tok[4]) & 0xFF;
        if (n >= 6) c->mask = (uint8_t)hex_u32(tok[5]);
    } else if (!strcmp(ty, "frameRange")) {
        if (n < 4) { free(c); return; }
        c->type = CT_FRAME_RANGE;
        /* modulo and threshold; hex in version 101, decimal since */
        c->operandA = s_version == 101 ? hex_u32(tok[2]) : (uint32_t)atoi(tok[2]);
        c->operandB = s_version == 101 ? hex_u32(tok[3]) : (uint32_t)atoi(tok[3]);
    } else if (!strcmp(ty, "tileAtPosition") || !strcmp(ty, "spriteAtPosition") ||
               !strcmp(ty, "tileNearby")     || !strcmp(ty, "spriteNearby")) {
        if (n < 6) { free(c); return; }
        int sprite = (ty[0] == 's');
        int nearby = strstr(ty, "Nearby") != NULL;
        c->type = sprite ? (nearby ? CT_SPRITE_NEARBY : CT_SPRITE_AT_POS)
                         : (nearby ? CT_TILE_NEARBY   : CT_TILE_AT_POS);
        c->x = atoi(tok[2]);
        c->y = atoi(tok[3]);
        parse_tiledata(c, tok[4]);
        c->palette = hex_u32(tok[5]);
        if (n >= 7 && s_version >= 108 && (tok[6][0] == 'Y' || tok[6][0] == 'y')) c->ignore_palette = 1;
        c->use_cache = !nearby;   /* nearby depends on the current pixel */
    } else if (!strcmp(ty, "positionCheckX") || !strcmp(ty, "positionCheckY") ||
               !strcmp(ty, "originPositionCheckX") || !strcmp(ty, "originPositionCheckY")) {
        if (n < 4 || !parse_op(tok[2], &c->op)) { free(c); return; }
        c->type = !strcmp(ty, "positionCheckX") ? CT_POS_X :
                  !strcmp(ty, "positionCheckY") ? CT_POS_Y :
                  strstr(ty, "X") ? CT_ORIGIN_X : CT_ORIGIN_Y;
        c->operandA = (uint32_t)atoi(tok[3]);
        c->use_cache = 0;
    } else {
        free(c); return;   /* unknown / unsupported condition type */
    }
    cond_register(c);
}

/* ── <background> parsing ─────────────────────────────────────────────────── */

static HdBgImg *load_bg_img(const char *name) {
    HdPicture *p = picture_get(name);
    if (!p) return NULL;
    p->used = 1;
    for (int i = 0; i < s_bgimg_count; i++)
        if (s_bgimgs[i]->image == p->image) return s_bgimgs[i];
    HdBgImg *im = (HdBgImg *)calloc(1, sizeof(HdBgImg));
    im->image = p->image;
    im->w = (int)p->image->width; im->h = (int)p->image->height;
    if (s_bgimg_count == s_bgimg_cap) {
        s_bgimg_cap = s_bgimg_cap ? s_bgimg_cap * 2 : 64;
        s_bgimgs = (HdBgImg **)realloc(s_bgimgs, s_bgimg_cap * sizeof(HdBgImg *));
    }
    s_bgimgs[s_bgimg_count++] = im;
    return im;
}

/* cond_str: the text inside [ ] (may be NULL/empty); rest: after "<background>" */
static void process_background(const char *cond_str, char *rest) {
    char *tok[10];
    int n = split_commas(rest, tok, 10);
    if (n < 1) return;
    for (int i = 0; i < n; i++) tok[i] = rstrip(tok[i]);

    HdBgImg *im = load_bg_img(tok[0]);
    if (!im) { s_bg_unrenderable++; return; }

    if (s_bg_count == s_bg_cap) {
        s_bg_cap = s_bg_cap ? s_bg_cap * 2 : 256;
        s_bgs = (HdBg *)realloc(s_bgs, s_bg_cap * sizeof(HdBg));
    }
    HdBg *b = &s_bgs[s_bg_count];
    memset(b, 0, sizeof(*b));
    b->img = im;
    b->brightness = (n >= 2) ? (int)(atof(tok[1]) * 255.0) : 255;
    if (b->brightness < 0) b->brightness = 0;
    b->hscroll  = (n >= 3) ? (float)atof(tok[2]) : 0.0f;
    b->vscroll  = (n >= 4) ? (float)atof(tok[3]) : 0.0f;
    b->priority = (n >= 5) ? atoi(tok[4]) : 10;
    b->left     = (n >= 6) ? atoi(tok[5]) : 0;
    b->top      = (n >= 7) ? atoi(tok[6]) : 0;
    b->blend    = 0;
    if (n >= 8) {
        if      (!strcmp(tok[7], "Add"))      b->blend = 1;
        else if (!strcmp(tok[7], "Subtract")) b->blend = 2;
    }
    if (b->priority < 0)  b->priority = 0;
    if (b->priority >= HD_PRIORITIES) b->priority = HD_PRIORITIES - 1;

    /* A layer belongs to the frame, not to a pixel: conditions about the current
     * tile or position do not apply to it and Mesen leaves them out. */
    if (resolve_cond_list(cond_str, &b->conds, &b->neg, &b->ncond)) s_missing_cond++;
    int kept = 0;
    for (int i = 0; i < b->ncond; i++)
        if (b->conds[i]->use_cache) { b->conds[kept] = b->conds[i]; b->neg[kept++] = b->neg[i]; }
    b->ncond = kept;
    s_bg_count++;
}

static int bg_priority_cmp(const void *a, const void *b) {
    const HdBg *aa=*(HdBg * const *)a, *bb=*(HdBg * const *)b;
    if (aa->priority != bb->priority) return aa->priority - bb->priority;
    /* Alternatives with equal priority retain their authored order. */
    return (aa > bb) - (aa < bb);
}
static void finalize_backgrounds(void) {
    if (s_bg_count == 0) return;
    s_bg_sorted = (HdBg **)malloc(s_bg_count * sizeof(HdBg *));
    for (int i = 0; i < s_bg_count; i++) s_bg_sorted[i] = &s_bgs[i];
    qsort(s_bg_sorted, s_bg_count, sizeof(HdBg *), bg_priority_cmp);
    s_actbg = (HdBg **)malloc(s_bg_count * sizeof(HdBg *));

    /* File every layer under its rarest condition (list 2*condition + negated),
     * or under the last list when it has none. */
    const int lists = s_cond_count * 2 + 1;
    int *uses = (int *)calloc((size_t)lists, sizeof(*uses));
    int *filed = (int *)malloc((size_t)s_bg_count * sizeof(*filed));
    for (int i = 0; i < s_cond_count; i++) s_cond_all[i]->index = i;
    for (int i = 0; i < s_bg_count; i++)
        for (int k = 0; k < s_bgs[i].ncond; k++) uses[s_bgs[i].conds[k]->index * 2 + !!s_bgs[i].neg[k]]++;
    for (int i = 0; i < s_bg_count; i++) {
        const HdBg *b = s_bg_sorted[i];
        filed[i] = lists - 1;
        for (int k = 0; k < b->ncond; k++) {
            const int list = b->conds[k]->index * 2 + !!b->neg[k];
            if (filed[i] == lists - 1 || uses[list] < uses[filed[i]]) filed[i] = list;
        }
    }
    memset(uses, 0, (size_t)lists * sizeof(*uses));
    for (int i = 0; i < s_bg_count; i++) uses[filed[i]]++;
    s_bg_lists = (HdBgList *)malloc((size_t)lists * sizeof(*s_bg_lists));
    s_bg_listed = (int *)malloc((size_t)s_bg_count * sizeof(*s_bg_listed));
    for (int i = 0, first = 0; i < lists; i++) {
        if (!uses[i]) continue;
        HdBgList *list = &s_bg_lists[s_bg_list_count++];
        list->cond = i == lists - 1 ? NULL : s_cond_all[i / 2];
        list->neg = i & 1; list->first = first; list->count = uses[i];
        uses[i] = first;                /* now the list's fill position */
        first += list->count;
    }
    for (int i = 0; i < s_bg_count; i++) s_bg_listed[uses[filed[i]]++] = i;
    free(uses); free(filed);
}

/* ── <fallback> and <addition> ────────────────────────────────────────────── */

static void process_fallback(char *rest) {
    char *tok[3];
    if (split_commas(rest, tok, 3) == 2) set_fallback(hex_u32(tok[0]), hex_u32(tok[1]));
}

/* automaticFallbackTiles: a CHR-ROM tile without rules uses those of the first
 * tile with rules that looks the same. Explicit <fallback> lines win. */
static void automatic_fallbacks(void) {
#ifdef NESRECOMP_CYCLE_HDPACK
    if (!s_auto_fallback || s_is_chr_ram || !hw_cart.chr) return;
    const uint32_t tiles = hw_cart.info.chr_size / 16;
    if (!tiles) return;
    uint32_t size = 1024;
    while (size < tiles * 2) size *= 2;
    int32_t *table = (int32_t *)malloc(size * sizeof(*table));
    if (!table) return;
    for (uint32_t i = 0; i < size; i++) table[i] = -1;
    unsigned added = 0;
    for (int pass = 0; pass < 2; pass++) {
        const uint32_t count = pass ? tiles : (uint32_t)s_all_count;
        for (uint32_t i = 0; i < count; i++) {
            const int32_t index = pass ? (int32_t)i : s_all[i]->key.tile_index;
            if (index < 0 || (uint32_t)index >= tiles) continue;
            const uint8_t *bytes = hw_cart.chr + (size_t)index * 16;
            uint32_t hash = 2166136261u, any = 0;
            for (int b = 0; b < 16; b++) { hash = (hash ^ bytes[b]) * 16777619u; any |= bytes[b]; }
            uint32_t at = hash & (size - 1);
            while (table[at] >= 0 && memcmp(hw_cart.chr + (size_t)table[at] * 16, bytes, 16)) at = (at + 1) & (size - 1);
            if (!pass) { if (table[at] < 0) table[at] = index; }
            else if (any && table[at] >= 0 && table[at] != index && fallback_index(index) < 0) {
                set_fallback((uint32_t)index, (uint32_t)table[at]); added++;
            }
        }
    }
    free(table);
    printf("[HDPack] automatic fallback tiles=%u\n", added);
#endif
}

/* Wherever the source tile or sprite is drawn, the pack also draws a tile of its
 * own dx,dy pixels away, behind the sprites already there. */
typedef struct HdAddition {
    HdKey source;               /* palette 0xFFFFFFFF: any */
    HdKey extra;
    int   dx, dy, order;
    struct HdAddition *next;    /* in manifest order */
} HdAddition;
#define HD_ADDITION_BUCKETS 4096
static HdAddition *s_additions[HD_ADDITION_BUCKETS];
static int         s_addition_count = 0;
/* A frame may be presented twice, so the runs changed for one are put back. */
typedef struct { uint32_t pixel, sp_first; uint8_t sp_count; } HdExtended;
static HdExtended *s_extended = NULL;
static size_t      s_extended_count = 0, s_extended_cap = 0;

static unsigned addition_bucket(const HdKey *tile) {
    HdKey k = *tile;
    k.palette = 0;
    return key_hash(&k) & (HD_ADDITION_BUCKETS - 1);
}
static void addition_key(HdKey *key, const char *tile, const char *palette) {
    memset(key, 0, sizeof(*key));
    key->palette = hex_u32(palette);
    key->is_chr_ram = strlen(tile) >= 32;
    if (key->is_chr_ram) {
        key->tile_index = -1;
        for (int i = 0; i < 16; i++) key->tile16[i] = hex_byte(tile + i * 2);
    } else key->tile_index = (int32_t)hex_u32(tile);
}
static void process_addition(char *rest) {
    char *tok[8];
    int n = split_commas(rest, tok, 8);
    if (s_version < 107 || n < 6) return;
    for (int i = 0; i < n; i++) tok[i] = rstrip(tok[i]);
    HdAddition *a = (HdAddition *)calloc(1, sizeof(*a));
    if (!a) return;
    addition_key(&a->source, tok[0], tok[1]);
    addition_key(&a->extra, tok[4], tok[5]);
    if (a->source.is_chr_ram != s_is_chr_ram || a->extra.is_chr_ram != s_is_chr_ram) { free(a); return; }
    a->dx = atoi(tok[2]); a->dy = atoi(tok[3]);
    if (s_version >= 108 && n >= 7 && (tok[6][0] == 'Y' || tok[6][0] == 'y')) a->source.palette = 0xFFFFFFFFu;
    a->order = s_addition_count++;
    HdAddition **tail = &s_additions[addition_bucket(&a->source)];
    while (*tail) tail = &(*tail)->next;
    *tail = a;
}
static const HdAddition *addition_next(const HdAddition *a, const HdKey *k) {
    for (; a; a = a->next)
        if ((a->source.palette == 0xFFFFFFFFu || a->source.palette == k->palette) &&
            (k->is_chr_ram ? !memcmp(a->source.tile16, k->tile16, 16) : a->source.tile_index == k->tile_index))
            return a;
    return NULL;
}
/* Appends one sprite to a pixel's run, moved to the pool's second half first. */
static int extend_sprites(uint32_t at, const HdSprite *sp) {
    HdPixel *p = &s_pixels[at];
    if (p->sp_count >= HD_PIXEL_SPRITES) return 1;
    const uint32_t own = ((uint32_t)s_native_w * 240 + at) * HD_PIXEL_SPRITES;
    if (p->sp_first != own || !p->sp_count) {
        if (s_extended_count == s_extended_cap) {
            size_t cap = s_extended_cap ? s_extended_cap * 2 : 1024;
            HdExtended *grown = (HdExtended *)realloc(s_extended, cap * sizeof(*grown));
            if (!grown) return 0;
            s_extended = grown; s_extended_cap = cap;
        }
        const HdExtended was = { at, p->sp_first, p->sp_count };
        s_extended[s_extended_count++] = was;
        memcpy(&s_sprites[own], &s_sprites[p->sp_first], p->sp_count * sizeof(*s_sprites));
        p->sp_first = own;
    }
    s_sprites[own + p->sp_count++] = *sp;
    return 1;
}
static int add_from(const HdKey *key, const HdSprite *source, int x, int y) {
    HdKey fallback = *key;
    if (!key->is_chr_ram) fallback.tile_index = fallback_index(key->tile_index);
    const HdAddition *own = addition_next(s_additions[addition_bucket(key)], key);
    const HdAddition *other = key->is_chr_ram || fallback.tile_index < 0 || fallback.tile_index == key->tile_index
        ? NULL : addition_next(s_additions[addition_bucket(&fallback)], &fallback);
    while (own || other) {
        const HdAddition *a;
        if (own && (!other || own->order < other->order)) { a = own; own = addition_next(own->next, key); }
        else { a = other; other = addition_next(other->next, &fallback); }
        const int64_t nx = (int64_t)x + (source->hm ? -(int64_t)a->dx : a->dx);
        const int64_t ny = (int64_t)y + (source->vm ? -(int64_t)a->dy : a->dy);
        if (nx < 0 || nx >= s_native_w || ny < 0 || ny >= 240) continue;
        HdSprite sp = *source;
        sp.index = a->extra.tile_index; sp.t16 = a->extra.tile16;
        sp.p0_inverted = (uint8_t)~(a->extra.palette >> 24);
        sp.p1 = (uint8_t)(a->extra.palette >> 16); sp.p2 = (uint8_t)(a->extra.palette >> 8);
        sp.p3 = (uint8_t)a->extra.palette;
        sp.opaque = 0;                  /* no native color of its own */
        if (!extend_sprites((uint32_t)(ny * s_native_w + nx), &sp)) return 0;
    }
    return 1;
}

/* ── Parsing driver ───────────────────────────────────────────────────────── */

static void parse_line(char *line) {
    rstrip(line);
    char *L = line;

    /* optional leading [conditions] prefix */
    char *cond_str = NULL;
    if (*L == '[') {
        char *rb = strchr(L, ']');
        if (rb) { *rb = '\0'; cond_str = L + 1; L = rb + 1; }
    }
    if (*L == '\0') return;

    if      (!strncmp(L, "<ver>", 5))        s_version = atoi(L + 5);
    else if (!strncmp(L, "<scale>", 7))      s_scale = clampi(atoi(L + 7), 1, 10);
    else if (!strncmp(L, "<img>", 5))        { char *nm = rstrip(L + 5); load_sheet(nm); }
    else if (!strncmp(L, "<condition>", 11)) process_condition(L + 11);
    else if (!strncmp(L, "<tile>", 6))       process_tile(cond_str, L + 6);
    else if (!strncmp(L, "<background>", 12)) process_background(cond_str, L + 12);
    else if (!strncmp(L, "<bgm>", 5) || !strncmp(L, "<sfx>", 5)) {
        char *tok[4];
        int n = split_commas(L + 5, tok, 4);
        char *end_a, *end_t;
        unsigned long a = n == 3 ? strtoul(tok[0], &end_a, 10) : 256;
        unsigned long t = n == 3 ? strtoul(tok[1], &end_t, 10) : 256;
        if (n != 3 || !*tok[0] || !*tok[1] || *end_a || *end_t ||
            a > 255 || t > 255 ||
            !hdpack_audio_define(L[1] == 'b', (unsigned)a, (unsigned)t, s_dir, tok[2]))
            s_audio_invalid = 1;
    }
    else if (!strncmp(L, "<fallback>", 10))  process_fallback(L + 10);
    else if (!strncmp(L, "<addition>", 10))  process_addition(L + 10);
    else if (!strncmp(L, "<options>", 9)) {
        if (strstr(L + 9, "disableOriginalTiles"))   s_disable_orig = 1;
        if (strstr(L + 9, "automaticFallbackTiles")) s_auto_fallback = 1;
        if (strstr(L + 9, "disableSpriteLimit"))     s_unlimited_sprites = 1;
        if (strstr(L + 9, "alternateRegisterRange")) hdpack_audio_alternate_registers(1);
    }
    else if (!strncmp(L, "<overscan>", 10)) {
        char buf[64]; char *tok[4];
        snprintf(buf, sizeof(buf), "%s", L + 10);
        if (split_commas(buf, tok, 4) == 4) {
            for (int i = 0; i < 4; i++) s_overscan[i] = atoi(tok[i]);
            s_has_overscan = 1;
        }
    }
    /* IPS is verified by the mod importer; audio commands belong to native
     * game hooks. Other unsupported tags retain their existing handling. */
}

/* ── Public API ───────────────────────────────────────────────────────────── */

void hdpack_invalidate_conditions(void) {
    for(int i=0;i<s_cond_count;i++)s_cond_all[i]->cached_frame=UINT64_MAX;
}
void hdpack_map_tile_positions(void (*map)(int *x, int *y)) {
    for (int i = 0; i < s_cond_count; i++)
        if (s_cond_all[i]->type == CT_TILE_AT_POS) map(&s_cond_all[i]->x, &s_cond_all[i]->y);
}
void hdpack_room_change(const HdRoomChange *change) {
    s_in_change = change != NULL;
    if (change) s_change = *change;
}
int hdpack_active(void) { return hdpack_loaded; }
int hdpack_scale(void)  { return hdpack_loaded ? s_scale : 1; }
HdPixel *hdpack_pixels(void) { return hdpack_loaded ? s_pixels : NULL; }
HdSprite *hdpack_sprites(void) { return hdpack_loaded ? s_sprites : NULL; }
HdJobOffset *hdpack_line_scroll(void) { return s_line_scroll; }
int hdpack_unlimited_sprites(void) { return hdpack_loaded && s_unlimited_sprites; }

void hdpack_frame_begin(void) {
    if (hdpack_loaded && s_pixels)
        memset(s_pixels, 0, (size_t)s_native_w * 240 * sizeof(HdPixel));
}

/* Records for every pixel, twice when <addition> rules need room to extend. */
static HdSprite *sprite_pool(int native_w) {
    return (HdSprite *)calloc((size_t)native_w * 240 * HD_PIXEL_SPRITES * (s_addition_count ? 2 : 1),
                              sizeof(HdSprite));
}

int hdpack_resize(int native_w) {
    if (!hdpack_loaded) return 0;
    if (native_w <= 0) return -1;
    if (native_w == s_native_w) return 0;
    HdPixel *np = (HdPixel *)calloc((size_t)native_w * 240, sizeof(HdPixel));
    HdSprite *ns = sprite_pool(native_w);
    if (!np || !ns) {
        free(np); free(ns);
        fprintf(stderr, "[HDPack] side channel realloc to %dx240 failed; pack unloaded\n",
                native_w);
        hdpack_unload();
        return -1;
    }
    free(s_pixels); free(s_sprites);
    s_pixels = np; s_sprites = ns;
    s_native_w = native_w;
    return 0;
}

void hdpack_unload(void) {
    hdpack_audio_reset(); s_audio_invalid = 0;
    int jobs_own_pixels = hd_jobs_owns_assets();
#if defined(NESRECOMP_HDPACK_LAYER_PLANS) && NESRECOMP_HDPACK_LAYER_PLANS
    hd_layer_unload();
#endif
    for (int i = 0; i < HD_NBUCKETS; i++) {
        HdAlias *a = s_alias_buckets[i];
        while (a) { HdAlias *nx = a->next; free(a); a = nx; }
        s_alias_buckets[i] = s_alias_tails[i] = NULL;
        s_buckets[i] = s_bucket_tails[i] = NULL;
    }
    for (int i = 0; i < s_all_count; i++) {
        if (s_all[i]) {
            free(s_all[i]->conds); free(s_all[i]->neg);
            free(s_all[i]);
        }
    }
    free(s_all); s_all = NULL; s_all_count = s_all_cap = 0;
    if (!jobs_own_pixels) for (int i = 0; i < s_art_count; i++) free(s_arts[i].data);
    free(s_arts); s_arts = NULL; free(s_art_buckets); s_art_buckets = NULL; s_art_count = s_art_cap = 0;
    pictures_free(1); s_sheet_count = 0;
    free(s_fallback); s_fallback = NULL; s_fallback_size = 0;
    s_auto_fallback = s_unlimited_sprites = 0;
    hd_additions_unload();

    /* conditions */
    for (int i = 0; i < s_cond_count; i++) free(s_cond_all[i]);
    free(s_cond_all); s_cond_all = NULL; s_cond_count = s_cond_cap = 0;
    for (int i = 0; i < HDCOND_NBUCKETS; i++) s_cond_buckets[i] = NULL;
    /* backgrounds */
    for (int i = 0; i < s_bg_count; i++) { free(s_bgs[i].conds); free(s_bgs[i].neg); }
    free(s_bgs); s_bgs = NULL; s_bg_count = s_bg_cap = 0;
    free(s_bg_sorted); s_bg_sorted = NULL;
    free(s_actbg); s_actbg = NULL; s_nact = 0;
    s_in_change = 0;
    free(s_bg_lists); s_bg_lists = NULL; s_bg_list_count = 0;
    free(s_bg_listed); s_bg_listed = NULL;
    for (int i = 0; i < s_bgimg_count; i++) {
        if (!s_bgimgs[i]) continue;
        if (!jobs_own_pixels) hdpack_image_free(s_bgimgs[i]->image);
        free(s_bgimgs[i]);
    }
    free(s_bgimgs); s_bgimgs = NULL; s_bgimg_count = s_bgimg_cap = 0;
    s_missing_cond = s_bg_unrenderable = 0; s_disable_orig = 0;

    free(s_pixels); s_pixels = NULL;
    free(s_sprites); s_sprites = NULL;
    hdpack_loaded = 0; s_scale = 1; s_version = 0;
    s_skipped_cond = 0; s_has_overscan = 0; s_native_w = 0;
    s_dir[0] = '\0';
    hd_jobs_unload();
}

static char *read_manifest(FILE *f) {
    if (fseek(f, 0, SEEK_END)) return NULL;
    long size = ftell(f);
    if (size < 0 || fseek(f, 0, SEEK_SET)) return NULL;
    char *text = (char *)malloc((size_t)size + 1);
    if (!text) return NULL;
    if (fread(text, 1, (size_t)size, f) != (size_t)size) { free(text); return NULL; }
    text[size] = '\0';
    for (long i = 0; i < size; i++) if (!text[i]) text[i] = ' ';
    return text;
}
static const char *next_line(const char *line) {
    const char *end = strchr(line, '\n');
    return end ? end + 1 : NULL;
}
static void want_line_picture(const char *line) {
    if (*line == '[') while (*line && *line != '\n' && *line++ != ']') {}
    const int sheet = !strncmp(line, "<img>", 5);
    if (!sheet && strncmp(line, "<background>", 12)) return;
    line += sheet ? 5 : 12;
    char name[256];
    size_t n = strcspn(line, sheet ? "\r\n" : ",\r\n");
    if (n >= sizeof(name)) return;
    memcpy(name, line, n); name[n] = '\0';
    picture_want(rstrip(name));
}

int hdpack_load(const char *dir, int is_chr_ram_game, int native_w) {
    hdpack_unload();
    snprintf(s_dir, sizeof(s_dir), "%s", dir);
    s_is_chr_ram = is_chr_ram_game ? 1 : 0;
    s_scale = 1; s_version = 0;

    char path[600];
    snprintf(path, sizeof(path), "%s/hires.txt", dir);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "[HDPack] no hires.txt in %s\n", dir);
        return -1;
    }

    register_builtin_conds();   /* hmirror/vmirror, before any [cond] rules resolve */
    char *text = read_manifest(f);
    fclose(f);
    if (!text) { fprintf(stderr, "[HDPack] %s: hires.txt is unreadable\n", dir); hdpack_unload(); return -1; }
    /* The pictures first, together: decoding them is most of the start-up. */
    for (const char *line = text; line; line = next_line(line)) want_line_picture(line);
    pictures_load(0);
    for (char *line = text, *next; line; line = next) {
        next = (char *)next_line(line);
        if (next) next[-1] = '\0';
        parse_line(line);
    }
    free(text);
    pictures_free(1);
    if (s_audio_invalid || !hdpack_audio_validate_sources()) {
        fprintf(stderr, "[HDPack] Invalid or conflicting audio declaration\n");
        hdpack_unload(); return -1;
    }
    automatic_fallbacks();
    finalize_backgrounds();
#if defined(NESRECOMP_HDPACK_LAYER_PLANS) && NESRECOMP_HDPACK_LAYER_PLANS
    hd_layer_prepare();
#endif

    if (s_all_count == 0 && s_bg_count == 0) {
        fprintf(stderr, "[HDPack] %s: no usable tiles or backgrounds "
                "(%d tile and %d background rules name undefined conditions; %d bg w/ missing PNG)\n",
                dir, s_skipped_cond, s_missing_cond, s_bg_unrenderable);
        hdpack_unload();
        return -1;
    }

    s_native_w = native_w;
    s_pixels = (HdPixel *)calloc((size_t)native_w * 240, sizeof(HdPixel));
    s_sprites = sprite_pool(native_w);
    if (!s_pixels || !s_sprites) { hdpack_unload(); return -1; }

    hdpack_loaded = 1;
    printf("[HDPack] loaded %s: ver=%d scale=%dx imgs=%d tiles=%d (%s match)\n",
           dir, s_version, s_scale, s_sheet_count, s_all_count,
           s_is_chr_ram ? "CHR-RAM content" : "CHR-ROM index");
    printf("[HDPack] distinct tile pictures=%d additions=%d\n", s_art_count, s_addition_count);
    printf("[HDPack] conditions=%d backgrounds=%d (%d unique PNGs)%s\n",
           s_cond_count, s_bg_count, s_bgimg_count,
           s_disable_orig ? "  [disableOriginalTiles]" : "");
    if (s_skipped_cond || s_bg_unrenderable || s_missing_cond)
        printf("[HDPack] note: %d tile and %d background rule(s) name undefined conditions, "
               "which are ignored; dropped %d bg (missing PNG)\n",
               s_skipped_cond, s_missing_cond, s_bg_unrenderable);
    return 0;
}

int hdpack_load_from_config(int is_chr_ram_game, int native_w) {
#if defined(NESRECOMP_GAME_NO_HDPACK) || defined(NESRECOMP_CYCLE_HDPACK_MODS)
    /* This build opts out of HD packs entirely (e.g. stock/unpatched Zelda):
     * never load one, even if a config.ini HdPackEnabled=1 or the NESRECOMP_HDPACK
     * env var is set. The launcher also hides the HD-pack panel for this build. */
    (void)is_chr_ram_game; (void)native_w;
    return -1;
#else
    /* 1. NESRECOMP_HDPACK is an explicit override — always wins. */
    const char *env = getenv("NESRECOMP_HDPACK");
    if (env && env[0]) return hdpack_load(env, is_chr_ram_game, native_w);

    /* 2. Master switch (config.ini HdPackEnabled / the launcher's "Enable HD
     *    pack" toggle). Off => no pack, even if pack files are present. */
    if (!g_nes_config.hdpack_enabled) return -1;

    /* 3. Configured folder, else the default drop-in location <exe_dir>/hdpack.
     *    An empty HdPackDir means "use the default" and is resolved here at load
     *    time (not baked into config), so the build can be moved and still find
     *    its hdpack/ folder. */
    char autobuf[600];
    const char *dir = g_nes_config.hdpack_dir;
    if (!dir || !dir[0]) {
        char exedir[512];
#ifdef NESRECOMP_CYCLE_HDPACK
        if (!cyc_user_path(exedir, sizeof(exedir), "")) snprintf(exedir, sizeof(exedir), "./");
#else
        nesrecomp_exe_dir(exedir, sizeof(exedir));
#endif
        snprintf(autobuf, sizeof(autobuf), "%shdpack", exedir);
        dir = autobuf;
    }

    /* 4. Only load when the folder actually holds a pack, so "enabled but no
     *    pack present" stays byte-identical to stock (and avoids error spam). */
    char probe[700];
    snprintf(probe, sizeof(probe), "%s/hires.txt", dir);
    FILE *pf = fopen(probe, "rb");
    if (!pf) return -1;
    fclose(pf);
    return hdpack_load(dir, is_chr_ram_game, native_w);
#endif /* NESRECOMP_GAME_NO_HDPACK */
}

/* ── HD rendering (mirrors HdNesPack::DrawTile sampling) ───────────────────── */

static uint32_t adjust_brightness(uint32_t px, int b) {
    uint32_t a = px >> 24;
    int r = (px >> 16) & 0xFF, g = (px >> 8) & 0xFF, bl = px & 0xFF;
    r = r * b / 255; if (r > 255) r = 255;
    g = g * b / 255; if (g > 255) g = 255;
    bl = bl * b / 255; if (bl > 255) bl = 255;
    return (a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

/* Premultiplied alpha over an opaque background color. */
static uint32_t blend_over(uint32_t under, uint32_t src) {
    uint32_t a = src >> 24;
    uint32_t inv = 255 - a;
    int r = ((src >> 16) & 0xFF) + (int)((((under >> 16) & 0xFF) * inv) / 255);
    int g = ((src >> 8) & 0xFF) + (int)((((under >> 8) & 0xFF) * inv) / 255);
    int b = (src & 0xFF) + (int)(((under & 0xFF) * inv) / 255);
    if (r > 255) r = 255; if (g > 255) g = 255; if (b > 255) b = 255;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* Shared HD-tile sampling setup: returns the starting source offset and the
 * per-pixel / per-row increments for the scale*scale block at (off_x,off_y),
 * honoring horizontal/vertical mirroring (mirrors HdNesPack::DrawTile). */
static void blit_setup(const HdTile *t, int off_x, int off_y, int hmir, int vmir,
                       int s, long *base, int *small_inc, int *large_inc) {
    int tileW = t->w;                /* 8*s */
    int src_off_x = hmir ? (7 - off_x) : off_x;
    *base = (long)(off_y * s) * tileW + (long)src_off_x * s;
    *small_inc = 1; *large_inc = tileW - s;
    if (hmir) { *base += s - 1; *small_inc = -1; *large_inc = tileW + s; }
    if (vmir) { *base += (long)tileW * (s - 1); *large_inc = (hmir ? s : -s) - tileW; }
}

/* Background blit: transparent HD pixels resolve to a solid under-color
 * (the backdrop). Opaque -> HD; partial -> HD over backdrop. */
static void blit_under(uint32_t *dst, int hd_w, const HdTile *t,
                       int off_x, int off_y, int hmir, int vmir,
                       uint32_t under, int s) {
    const uint32_t *bm = t->data;
    long bo; int small_inc, large_inc;
    blit_setup(t, off_x, off_y, hmir, vmir, s, &bo, &small_inc, &large_inc);
    uint32_t *out = dst;
    for (int y = 0; y < s; y++) {
        for (int x = 0; x < s; x++) {
            uint32_t px = bm[bo];
            if (t->brightness != 255) px = adjust_brightness(px, t->brightness);
            uint32_t a = px >> 24;
            if (!t->has_transparent || a == 0xFF) out[x] = px;
            else if (a)                            out[x] = blend_over(under, px);
            else                                   out[x] = under;
            bo += small_inc;
        }
        bo += large_inc; out += hd_w;
    }
}

/* Sprite blit: composites over whatever is already in dst (the HD background),
 * so transparent HD-sprite pixels keep the HD background beneath. */
static void blit_over(uint32_t *dst, int hd_w, const HdTile *t,
                      int off_x, int off_y, int hmir, int vmir, int s) {
    const uint32_t *bm = t->data;
    long bo; int small_inc, large_inc;
    blit_setup(t, off_x, off_y, hmir, vmir, s, &bo, &small_inc, &large_inc);
    uint32_t *out = dst;
    for (int y = 0; y < s; y++) {
        for (int x = 0; x < s; x++) {
            uint32_t px = bm[bo];
            if (t->brightness != 255) px = adjust_brightness(px, t->brightness);
            uint32_t a = px >> 24;
            if (a == 0xFF)  out[x] = px;
            else if (a)     out[x] = blend_over(out[x], px);
            /* else fully transparent: keep the HD background already in dst */
            bo += small_inc;
        }
        bo += large_inc; out += hd_w;
    }
}

/* Greyscale and color emphasis as Mesen draws them for a pack: the grey is the
 * channels' mean, and each emphasized color gains a tenth over the other two,
 * which lose one. Integer steps, as the GPU consumer repeats them. */
static uint32_t tint_color(uint32_t color, uint32_t tint) {
    uint32_t c[3] = { color >> 16 & 0xFF, color >> 8 & 0xFF, color & 0xFF };
    if (tint & HD_TINT_GREY) c[0] = c[1] = c[2] = (c[0] + c[1] + c[2]) / 3;
    uint32_t div = 1;
    for (int e = 0; e < 3; e++) {
        if (!(tint & (HD_TINT_RED << e))) continue;
        for (int i = 0; i < 3; i++) c[i] *= i == e ? 11 : 9;
        div *= 10;
    }
    for (int i = 0; i < 3; i++) { c[i] /= div; if (c[i] > 255) c[i] = 255; }
    return 0xFF000000u | c[0] << 16 | c[1] << 8 | c[2];
}
static void tint_block(uint32_t *dst, size_t pitch, uint32_t tint, unsigned s) {
    for (unsigned y = 0; y < s; y++, dst += pitch)
        for (unsigned x = 0; x < s; x++) dst[x] = tint_color(dst[x], tint);
}
/* What lies under every layer. A tinted pixel starts from its plain backdrop. */
static uint32_t base_color(const HdPixel *p, uint32_t native) {
    return p->bg_has || p->sp_count || p->tint ? p->backdrop : native;
}

static void fill_block(uint32_t *dst, int hd_w, uint32_t color, int s) {
    for (int y = 0; y < s; y++) {
        uint32_t *o = dst + (long)y * hd_w;
        for (int x = 0; x < s; x++) o[x] = color;
    }
}

/* The rule key and match context of a recorded background tile or sprite. */
static HdKey bg_key(const HdPixel *p, HdMatch *cur) {
    HdKey k; memset(&k, 0, sizeof(k));
    memset(cur, 0, sizeof(*cur));
    cur->ox = p->bg_ox; cur->oy = p->bg_oy;
    k.is_chr_ram = s_is_chr_ram;
    if (s_is_chr_ram) { if (p->bg_t16) memcpy(k.tile16, p->bg_t16, 16); }
    else              k.tile_index = p->bg_index;
    k.palette = ((uint32_t)p->bg_p1 << 16) | ((uint32_t)p->bg_p2 << 8) | (uint32_t)p->bg_p3;
    if (s_version >= 100) k.palette |= (uint32_t)p->bg_p0 << 24;
    return k;
}
static uint32_t sprite_palette(const HdSprite *sp) {
    uint32_t pal = ((uint32_t)sp->p1 << 16) | ((uint32_t)sp->p2 << 8) | (uint32_t)sp->p3;
    return s_version >= 100 ? pal | (uint32_t)(uint8_t)~sp->p0_inverted << 24 : pal;
}
static HdKey sprite_key(const HdSprite *sp, HdMatch *cur) {
    HdKey k; memset(&k, 0, sizeof(k));
    memset(cur, 0, sizeof(*cur));
    cur->ox = sp->ox; cur->oy = sp->oy; cur->hm = sp->hm; cur->vm = sp->vm;
    cur->behind = sp->behind; cur->sprite = 1 + sp->palette;
    k.is_chr_ram = s_is_chr_ram;
    if (s_is_chr_ram) { if (sp->t16) memcpy(k.tile16, sp->t16, 16); }
    else              k.tile_index = sp->index;
    k.palette = sprite_palette(sp);
    return k;
}
static HdTile *match_bg(const HdPixel *p, int x, int y) {
    HdMatch cur; HdKey k = bg_key(p, &cur);
    return find_tile(&k, x, y, &cur);
}
static HdTile *match_sprite(const HdSprite *sp, int x, int y) {
    HdMatch cur; HdKey k = sprite_key(sp, &cur);
    return find_tile(&k, x, y, &cur);
}

/* Extends this frame's sprites with the pack's additions, in reading order: one
 * may start another further on. The caller undoes it after drawing. Returns 0
 * when out of memory. */
static int hd_additions_apply(void) {
    if (!s_addition_count) return 1;
    HdKey tile; HdMatch cur;
    const HdPixel *last = NULL;         /* neighbours mostly share the tile */
    int last_adds = 0;
    for (int y = 0; y < 240; y++) for (int x = 0; x < s_native_w; x++) {
        const HdPixel *p = &s_pixels[(size_t)y * s_native_w + x];
        for (int k = 0; k < p->sp_count; k++) {
            const HdSprite source = s_sprites[p->sp_first + k];
            const HdKey key = sprite_key(&source, &cur);
            if (!add_from(&key, &source, x, y)) return 0;
        }
        if (!p->bg_has) continue;
        if (!last || p->bg_index != last->bg_index || p->bg_t16 != last->bg_t16 ||
            memcmp(&p->bg_p0, &last->bg_p0, 4)) {
            tile = bg_key(p, &cur); last = p;
            last_adds = 1;
            if (!s_additions[addition_bucket(&tile)]) {
                HdKey other = tile;
                other.tile_index = tile.is_chr_ram ? -1 : fallback_index(tile.tile_index);
                last_adds = other.tile_index >= 0 && s_additions[addition_bucket(&other)];
            }
        }
        if (!last_adds) continue;
        HdSprite source; memset(&source, 0, sizeof(source));
        source.ox = p->bg_ox; source.oy = p->bg_oy;
        if (!add_from(&tile, &source, x, y)) return 0;
    }
    return 1;
}
static void hd_additions_undo(void) {
    while (s_extended_count) {
        const HdExtended *was = &s_extended[--s_extended_count];
        s_pixels[was->pixel].sp_first = was->sp_first;
        s_pixels[was->pixel].sp_count = was->sp_count;
    }
}
static void hd_additions_unload(void) {
    for (int i = 0; i < HD_ADDITION_BUCKETS; i++) {
        while (s_additions[i]) { HdAddition *next = s_additions[i]->next; free(s_additions[i]); s_additions[i] = next; }
    }
    s_addition_count = 0;
    free(s_extended); s_extended = NULL; s_extended_count = s_extended_cap = 0;
}

/* The PPU settles priority between sprites first: an opaque behind-BG sprite
 * masks every later sprite, front ones included. Returns the end of the pixel's
 * front sprites. */
static int front_sprite_end(const HdPixel *p, const HdSprite *sprites) {
    for (int k = 0; k < p->sp_count; k++)
        if (sprites[k].behind && sprites[k].opaque) return k;
    return p->sp_count;
}

static int s_opt_debug = -1;       /* unmatched: BG->magenta, sprite->cyan */
static int s_opt_hide_orig = -1;   /* unmatched tiles show backdrop, not the original */

/* ── <condition> evaluation ───────────────────────────────────────────────── */

static uint8_t read_cpu_mem(uint32_t addr) {
    addr &= 0xFFFF;
    if (addr < 0x2000) return g_ram[addr & 0x07FF];
#ifdef NESRECOMP_CYCLE_HDPACK
    return cyc_mod_peek((uint16_t)addr);   /* cartridge RAM and ROM; no side effects */
#else
    return 0;   /* outside internal RAM (PPU regs / ROM): not tracked */
#endif
}
/* The picture memory a ppuMemoryCheck condition names, without a bus access. */
static uint8_t read_ppu_mem(uint32_t addr) {
    addr &= 0x3FFF;
#ifdef NESRECOMP_CYCLE_HDPACK
    if (addr < 0x2000) return cyc_render_chr((uint16_t)addr);
    if (addr < 0x3F00) return cyc_render_nametable((uint16_t)addr);
    return cyc_render_palette((addr & 3) ? (int)(addr & 0x1F) : (int)(addr & 0x0F));
#else
    (void)addr; return 0;
#endif
}
static uint8_t read_cond_mem(const HdCond *c, uint32_t addr) {
    return c->is_ppu ? read_ppu_mem(addr) : read_cpu_mem(addr);
}
static int cond_cmp(int a, HdCondOp op, int b) {
    switch (op) {
        case OP_EQ: return a == b; case OP_NE: return a != b;
        case OP_GT: return a >  b; case OP_LT: return a <  b;
        case OP_LE: return a <= b; case OP_GE: return a >= b;
    }
    return 0;
}
/* Compare the tile, or any sprite, recorded at side-channel index `off` to a
 * condition. */
static int key_matches(const HdCond *c, const uint8_t *t16, int32_t index, uint32_t pal) {
    if (!c->ignore_palette && pal != c->palette) return 0;
    if (c->tile_index < 0) return t16 && memcmp(t16, c->tile16, 16) == 0;  /* CHR-RAM */
    return index == c->tile_index || fallback_index(index) == c->tile_index; /* CHR-ROM */
}
static int bg_matches(const HdCond *c, const HdPixel *p);
static int tile_matches(const HdCond *c, int off, int sprite) {
    const HdPixel *p = &s_pixels[off];
    if (sprite) {
        const HdSprite *sp = s_sprites + p->sp_first;
        for (int i = 0; i < p->sp_count; i++) {
            if (key_matches(c, sp[i].t16, sp[i].index, sprite_palette(&sp[i]))) return 1;
        }
        return 0;
    }
    return bg_matches(c, p);
}
static int bg_matches(const HdCond *c, const HdPixel *p) {
    /* With the background off, a CHR RAM pack still sees the tile last drawn
     * here (Mesen keeps its bytes and forgets a CHR ROM tile's number). A room
     * change that blanks the screen holds its layers this way. */
    if (!p->bg_has && (!s_is_chr_ram || !p->bg_t16)) return 0;
    uint32_t pal = ((uint32_t)p->bg_p1 << 16) | ((uint32_t)p->bg_p2 << 8) | p->bg_p3;
    if (s_version >= 100) pal |= (uint32_t)p->bg_p0 << 24;
    return key_matches(c, p->bg_t16, p->bg_index, pal);
}
/* During a room change a tile rule's condition on the room depends on the tile. */
static int asks_room(const HdCond *c) {
    return s_in_change && !c->is_ppu &&
           ((c->type == CT_MEM_CHECK_CONST && c->operandA == s_change.address) ||
            (c->type == CT_MEM_CHECK && (c->operandA == s_change.address || c->operandB == s_change.address)));
}
/* The conditions a room change answers in its own way for the background tile
 * at x,y: their value, or -1. Kept out of cond_eval, which runs for every pixel. */
static int cond_in_change(const HdCond *c, int x, int y) {
    if (y < s_change.first_row) return -1;
    if (asks_room(c)) {
        const int room = s_change.room(x, y);
        const int a = c->operandA == s_change.address ? room : read_cond_mem(c, c->operandA);
        if (c->type == CT_MEM_CHECK_CONST) return cond_cmp(a & c->mask, c->op, (int)c->operandB);
        const int b = c->operandB == s_change.address ? room : read_cond_mem(c, c->operandB);
        return cond_cmp(a & c->mask, c->op, b & c->mask);
    }
    if (c->type != CT_TILE_NEARBY) return -1;
    const int px = x + c->x, py = y + c->y;
    HdPixel tile;
    if (px >= 0 && px < s_native_w && py >= s_change.first_row && py < 240) return -1;
    return s_change.outside(x, y, px, py, &tile) ? bg_matches(c, &tile) : -1;
}
/* x,y / cur are the current pixel and tile (used by per-pixel conditions only). */
static int cond_eval(HdCond *c, int x, int y, const HdMatch *cur) {
    if (s_in_change && cur && !cur->sprite) {
        const int v = cond_in_change(c, x, y);
        if (v >= 0) return v;
    }
    if (c->use_cache && c->cached_frame == g_frame_count + 1) return c->cached_val;
    int r = 0;
    switch (c->type) {
        case CT_MEM_CHECK_CONST:
            r = cond_cmp(read_cond_mem(c, c->operandA) & c->mask, c->op, (int)c->operandB);
            break;
        case CT_MEM_CHECK:
            r = cond_cmp(read_cond_mem(c, c->operandA) & c->mask, c->op,
                         read_cond_mem(c, c->operandB) & c->mask);
            break;
        case CT_FRAME_RANGE:
            r = c->operandA ? ((uint32_t)(g_frame_count % c->operandA) >= c->operandB) : 0;
            break;
        case CT_TILE_AT_POS:
        case CT_SPRITE_AT_POS:
            if (c->x >= 0 && c->x < s_native_w && c->y >= 0 && c->y < 240)
                r = tile_matches(c, c->y * s_native_w + c->x, c->type == CT_SPRITE_AT_POS);
            break;
        case CT_TILE_NEARBY:
        case CT_SPRITE_NEARBY: {
            int sprite = (c->type == CT_SPRITE_NEARBY);
            int xs = (cur && sprite && cur->hm) ? -1 : 1;
            int ys = (cur && sprite && cur->vm) ? -1 : 1;
            int px = x + c->x * xs, py = y + c->y * ys;
            if (px >= 0 && px < s_native_w && py >= 0 && py < 240)
                r = tile_matches(c, py * s_native_w + px, sprite);
            break;
        }
        case CT_POS_X: r = cond_cmp(x, c->op, (int)c->operandA); break;
        case CT_POS_Y: r = cond_cmp(y, c->op, (int)c->operandA); break;
        /* The fetched row of a flipped sprite counts from its other edge. */
        case CT_ORIGIN_X:
            if (cur) r = cond_cmp(x - (cur->hm ? 7 - cur->ox : cur->ox), c->op, (int)c->operandA);
            break;
        case CT_ORIGIN_Y:
            if (cur) r = cond_cmp(y - (cur->vm ? 7 - cur->oy : cur->oy), c->op, (int)c->operandA);
            break;
        case CT_HMIRROR:  r = cur && cur->hm; break;  /* NES BG tiles never flip */
        case CT_VMIRROR:  r = cur && cur->vm; break;
        case CT_BG_PRIORITY: r = cur && cur->behind; break;
        case CT_SPRITE_PALETTE: r = cur && cur->sprite == 1 + (int)c->operandA; break;
        default: break;
    }
    if (c->use_cache) { c->cached_frame = g_frame_count + 1; c->cached_val = r; }
    return r;
}

/* ── Background activation (once per frame) + compositing ──────────────────── */

/* Far beyond every image, and safe to scale: such a row shows nothing. */
static int32_t layer_offset(int origin, int scroll, float ratio) {
    const double at = (double)origin + (double)(int64_t)((float)scroll * ratio), limit = 1 << 24;
    return (int32_t)(at < -limit ? -limit : at > limit ? limit : at);
}

/* Layers follow the scroll register as each line starts, like Mesen: a line
 * after a split has its own scroll, whether the game rewrote the row (vertical
 * room changes) or only the column (horizontal ones). */
static void scroll_layer(HdBg *b, HdJobOffset *rows) {
    for (int y = 0; y < 240; y++) {
        rows[y].x = layer_offset(b->left, s_line_scroll[y].x, b->hscroll);
        rows[y].y = layer_offset(b->top, s_line_scroll[y].y, b->vscroll);
    }
    b->rows = rows;
}

static void eval_backgrounds_for_frame(void) {
    s_nact = 0;
    s_band_behind = s_band_mid = s_band_fg = s_hud_rows = 0;
    if (!s_actbg) return;
    /* Each priority is an ordered list of alternatives, not a stack: the first
     * whose conditions all hold is shown. */
    int chosen[HD_PRIORITIES];
    for (int i = 0; i < HD_PRIORITIES; i++) chosen[i] = s_bg_count;
    for (int i = 0; i < s_bg_list_count; i++) {
        const HdBgList *list = &s_bg_lists[i];
        if (list->cond && cond_eval(list->cond, 0, 0, NULL) == (list->neg != 0)) continue;
        for (int n = list->first; n < list->first + list->count; n++) {
            const HdBg *b = s_bg_sorted[s_bg_listed[n]];
            if (s_bg_listed[n] >= chosen[b->priority]) continue;
            int k = 0;
            while (k < b->ncond && cond_eval(b->conds[k], 0, 0, NULL) != (b->neg[k] != 0)) k++;
            if (k == b->ncond) chosen[b->priority] = s_bg_listed[n];
        }
    }
    for (int i = 0; i < HD_PRIORITIES; i++) {
        if (chosen[i] == s_bg_count) continue;
        HdBg *b = s_bg_sorted[chosen[i]];
        scroll_layer(b, s_layer_rows[s_nact]);
        s_actbg[s_nact++] = b;
    }
    s_band_behind = s_band_mid = s_band_fg = s_nact;
    for (int i = 0; i < s_nact; i++) {
        if (s_actbg[i]->priority >= 10 && s_band_behind == s_nact) s_band_behind = i;
        if (s_actbg[i]->priority >= 20 && s_band_mid == s_nact) s_band_mid = i;
        if (s_actbg[i]->priority >= 30 && s_band_fg  == s_nact) { s_band_fg = i; break; }
    }

    /* HUD mask: an opaque foreground overlay (e.g. hud.png at priority 39) sits
     * over the top strip. The scrolling room backgrounds underneath bleed through
     * the overlay's transparent holes (empty item/heart slots). Find the top
     * contiguous span of rows the overlay fully spans, so the compositor can skip
     * the room backgrounds there and let those holes fall back to the backdrop. */
    s_hud_rows = 0;
    for (int i = s_band_fg; i < s_nact; i++) {
        HdBg *b = s_actbg[i];
        int rows = 0;
        for (int sy = 0; sy < 240; sy++) {
            int py = (sy + b->rows[sy].y) * s_scale;
            if (py < 0 || py >= b->img->h) break;
            int opaque = 0;
            for (int sx = 0; sx < s_native_w; sx++) {
                int px = (sx + b->rows[sy].x) * s_scale;
                if (px >= 0 && px < b->img->w &&
                    (hdpack_page_pixel(&b->img->image->pages, (uint32_t)px, (uint32_t)py) >> 24) == 0xFF) { opaque = 1; break; }
            }
            if (!opaque) break;
            rows = sy + 1;
        }
        if (rows > s_hud_rows && rows < 120) s_hud_rows = rows;  /* top strip only, not a full-screen overlay */
    }
}

static uint32_t sat_add(uint32_t u, uint32_t s) {
    int r = ((u>>16)&0xFF)+((s>>16)&0xFF), g = ((u>>8)&0xFF)+((s>>8)&0xFF), b = (u&0xFF)+(s&0xFF);
    if (r>255) r=255; if (g>255) g=255; if (b>255) b=255;
    return 0xFF000000u | ((uint32_t)r<<16) | ((uint32_t)g<<8) | (uint32_t)b;
}
static uint32_t sat_sub(uint32_t u, uint32_t s) {
    int r = ((u>>16)&0xFF)-((s>>16)&0xFF), g = ((u>>8)&0xFF)-((s>>8)&0xFF), b = (u&0xFF)-(s&0xFF);
    if (r<0) r=0; if (g<0) g=0; if (b<0) b=0;
    return 0xFF000000u | ((uint32_t)r<<16) | ((uint32_t)g<<8) | (uint32_t)b;
}
/* Composite one background's scale*scale contribution at native pixel (sx,sy). */
static void blend_bg_block(uint32_t *dst, int hd_w, const HdBg *b, int sx, int sy, int s) {
    const HdJobOffset at = b->rows[sy];
    const HdBgImg *im = b->img;
    for (int dy = 0; dy < s; dy++) {
        int py = (sy + at.y) * s + dy;
        if (py < 0 || py >= im->h) continue;
        uint32_t *out = dst + (long)dy * hd_w;
        for (int dx = 0; dx < s; dx++) {
            int px = (sx + at.x) * s + dx;
            if (px < 0 || px >= im->w) continue;
            uint32_t v = hdpack_page_pixel(&im->image->pages, (uint32_t)px, (uint32_t)py);
            if (b->brightness != 255) v = adjust_brightness(v, b->brightness);
            uint32_t a = v >> 24;
            if (!a) continue;
            if (b->blend == 1)      out[dx] = sat_add(out[dx], v);
            else if (b->blend == 2) out[dx] = sat_sub(out[dx], v);
            else if (a == 0xFF)     out[dx] = v;
            else                    out[dx] = blend_over(out[dx], v);
        }
    }
}

/* A matched rule replaces the tile, even with fully transparent art: packs use
 * that to remove it. Only an unmatched tile shows its original color, and only
 * where that color is not transparent. */
static void draw_bg_tile(uint32_t *dst, int hd_w, const HdPixel *p, const HdTile *t, int hide_orig, int s) {
    if (t) { if (!t->fully_transparent) blit_over(dst, hd_w, t, p->bg_ox, p->bg_oy, 0, 0, s); }
    else if (s_opt_debug) fill_block(dst, hd_w, 0xFFFF00FFu, s);   /* magenta */
    else if (!hide_orig && p->bg_opaque) fill_block(dst, hd_w, p->bg_argb, s);
}
static void draw_sprite(uint32_t *dst, int hd_w, const HdSprite *sp, const HdTile *t, int s) {
    if (t) { if (!t->fully_transparent) blit_over(dst, hd_w, t, sp->ox, sp->oy, sp->hm, sp->vm, s); }
    else if (!sp->opaque) return;
    else if (s_opt_debug) fill_block(dst, hd_w, 0xFF00FFFFu, s);   /* cyan */
    else if (!s_opt_hide_orig) fill_block(dst, hd_w, sp->argb, s);
}

void hdpack_upscale(const uint32_t *native_fb, int native_w, uint32_t *hd_buf) {
    if (!hdpack_loaded) return;
#if !(defined(NESRECOMP_HDPACK_PLAN_REFERENCE) && NESRECOMP_HDPACK_PLAN_REFERENCE) && \
    !(defined(NESRECOMP_HDPACK_JOBS_REFERENCE) && NESRECOMP_HDPACK_JOBS_REFERENCE)
    const HdJobFrame *jobs = hdpack_prepare_jobs(native_fb, native_w);
    if (jobs) {
        int result = hdpack_render_jobs(jobs, (unsigned)s_scale, hd_buf,
                                       (size_t)native_w * (unsigned)s_scale);
        hdpack_jobs_release(jobs);
        if (!result) return;
    }
#endif
    if (s_opt_debug < 0)     s_opt_debug = getenv("NESRECOMP_HDPACK_DEBUG") ? 1 : 0;
    if (s_opt_hide_orig < 0) s_opt_hide_orig = getenv("NESRECOMP_HDPACK_HIDE_ORIGINALS") ? 1 : 0;
    int s = s_scale, hd_w = native_w * s;
    int hide_orig = s_disable_orig || s_opt_hide_orig;

    hd_additions_apply();               /* out of memory: without the rest of them */
    eval_backgrounds_for_frame();
#if defined(NESRECOMP_HDPACK_LAYER_PLANS) && NESRECOMP_HDPACK_LAYER_PLANS
    if (hd_layer_upscale(native_fb, native_w, hd_buf, s, hd_w, hide_orig)) { hd_additions_undo(); return; }
#endif

    for (int sy = 0; sy < 240; sy++) {
        for (int sx = 0; sx < native_w; sx++) {
            int idx = sy * native_w + sx;
            uint32_t *dst = hd_buf + (long)(sy * s) * hd_w + (long)sx * s;
            const HdPixel *p = &s_pixels[idx];
            const HdSprite *sprites = s_sprites + p->sp_first;

            /* base: backdrop where the pixel was recorded, else the universal native pixel */
            fill_block(dst, hd_w, base_color(p, native_fb[idx]), s);

            /* priority 0..9, then behind-BG sprites, then priority 10..19. Layers under
             * the BG tile are suppressed inside an opaque HUD overlay's top strip so its
             * transparent holes (empty item/heart slots) fall back to the backdrop
             * instead of bleeding the scrolling room art. */
            if (sy >= s_hud_rows)
                for (int i = 0; i < s_band_behind; i++) blend_bg_block(dst, hd_w, s_actbg[i], sx, sy, s);
            for (int k = p->sp_count - 1; k >= 0; k--)
                if (sprites[k].behind)
                    draw_sprite(dst, hd_w, &sprites[k], match_sprite(&sprites[k], sx, sy), s);
            if (sy >= s_hud_rows)
                for (int i = s_band_behind; i < s_band_mid; i++) blend_bg_block(dst, hd_w, s_actbg[i], sx, sy, s);

            /* NES background HD tile (composites over whatever is beneath) */
            if (p->bg_has) draw_bg_tile(dst, hd_w, p, match_bg(p, sx, sy), hide_orig, s);

            /* mid-backgrounds (priority 20..29, over the BG tile, under sprites) */
            for (int i = s_band_mid; i < s_band_fg; i++) blend_bg_block(dst, hd_w, s_actbg[i], sx, sy, s);

            /* front sprites, back to front (over the HD background) */
            for (int k = front_sprite_end(p, sprites) - 1; k >= 0; k--)
                if (!sprites[k].behind)
                    draw_sprite(dst, hd_w, &sprites[k], match_sprite(&sprites[k], sx, sy), s);

            /* foreground backgrounds (priority 30..39, over everything) */
            for (int i = s_band_fg; i < s_nact; i++) blend_bg_block(dst, hd_w, s_actbg[i], sx, sy, s);
            if (p->tint) tint_block(dst, (size_t)hd_w, p->tint, (unsigned)s);
        }
    }
    hd_additions_undo();
}

#if defined(NESRECOMP_HDPACK_LAYER_PLANS) && NESRECOMP_HDPACK_LAYER_PLANS
#include "hdpack_layered.inc"
#endif

#include "hdpack_jobs.inc"
