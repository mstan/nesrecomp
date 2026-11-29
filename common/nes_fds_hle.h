/* Optional disk-system extension contract; implementations belong to fdsrecomp. */
#ifdef NESRECOMP_HAS_FDS
#include <fds_hle.h>
#else

#ifndef NES_FDS_HLE_H
#define NES_FDS_HLE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    int8_t auto_swap, fast_load;
} NesFdsHleAsk;

#define NES_FDS_HLE_ASK_NONE ((NesFdsHleAsk){ -1, -1 })

static inline bool nes_fds_hle_word(const char *s, size_t n, const char *w)
{ return 0; }

static inline bool nes_fds_hle_parse(const char *s, NesFdsHleAsk *ask, const char **bad)
{ *ask = NES_FDS_HLE_ASK_NONE; if (bad) *bad = s; return !s || !*s; }

typedef struct {
    uint16_t id_check;
    uint8_t  id_pointer;
    uint8_t  check_len;
    uint8_t  check[3];
} NesFdsHleAnchor;

static inline NesFdsHleAnchor nes_fds_hle_builtin_anchor(uint32_t bios_crc32)
{ NesFdsHleAnchor empty = {0}; return empty; }

#define NES_FDS_HLE_ID_BYTES 10u

static inline bool nes_fds_hle_id_matches(const uint8_t id[NES_FDS_HLE_ID_BYTES], const uint8_t block1[56])
{ return 0; }

static inline bool nes_fds_hle_block1(const uint8_t *stream, uint32_t len, uint8_t out[56])
{ return 0; }

typedef struct {

    NesFdsHleAsk config, user, env, cli, live;
    bool     is_fds;
    bool     have_anchor;
    unsigned sides;
    unsigned sides_with_id;
} NesFdsHleRequest;

typedef struct {
    bool auto_swap, fast_load;

    bool auto_swap_denied, fast_load_denied;
    const char *auto_swap_why, *fast_load_why;

    const char *auto_swap_from, *fast_load_from;

    bool observe;
} NesFdsHlePlan;

static inline int8_t nes_fds_hle_pick(int8_t config, int8_t user, int8_t env, int8_t cli, int8_t live,
                                      const char **from)
{ return 0; }

static inline NesFdsHlePlan nes_fds_hle_plan(NesFdsHleRequest r)
{ NesFdsHlePlan empty = {0}; return empty; }

typedef struct {
    const char *word;
    const char *key;
    const char *label;
    const char *help;
    size_t ask;
    size_t on, denied, why, from;
} NesFdsHleAxis;

static inline const NesFdsHleAxis *nes_fds_hle_axes(unsigned *count)
{ if (count) *count = 0; return NULL; }

static inline int8_t *nes_fds_hle_ask_axis(NesFdsHleAsk *a, const NesFdsHleAxis *axis)
{ return NULL; }
static inline bool nes_fds_hle_plan_on(const NesFdsHlePlan *p, const NesFdsHleAxis *axis)
{ return 0; }
static inline bool nes_fds_hle_plan_denied(const NesFdsHlePlan *p, const NesFdsHleAxis *axis)
{ return 0; }
static inline const char *nes_fds_hle_plan_why(const NesFdsHlePlan *p, const NesFdsHleAxis *axis)
{ return "unavailable"; }
static inline const char *nes_fds_hle_plan_from(const NesFdsHlePlan *p, const NesFdsHleAxis *axis)
{ return "unavailable"; }

#endif

#endif
