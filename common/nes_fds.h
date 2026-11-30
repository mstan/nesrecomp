/* Optional disk-system extension contract; implementations belong to fdsrecomp. */
#ifdef NESRECOMP_HAS_FDS
#include <fds_media.h>
#else

#ifndef NES_FDS_H
#define NES_FDS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "nes_cart.h"

#define NES_FDS_SIDE_BYTES      65500u
#define NES_FDS_QD_SIDE_BYTES   65536u
#define NES_FDS_HEADER_BYTES    16u
#define NES_FDS_LEAD_IN_BYTES   (28300u / 8u)
#define NES_FDS_BLOCK_GAP_BYTES (976u / 8u)
#define NES_FDS_GAP_MARK        0x80u
#define NES_FDS_INFO_BYTES      56u
#define NES_FDS_AMOUNT_BYTES    2u
#define NES_FDS_FILE_HDR_BYTES  16u

typedef enum { NES_FDS_NONE, NES_FDS_FWNES, NES_FDS_RAW, NES_FDS_QD } NesFdsFormat;
typedef enum { NES_FDS_OK, NES_FDS_ERR_NOT_FDS, NES_FDS_ERR_NO_SIDES } NesFdsError;
typedef enum { NES_FDS_PROFILE_MESEN099, NES_FDS_PROFILE_MESEN2 } NesFdsProfile;
typedef enum { NES_FDS_CRC_COMPUTED, NES_FDS_CRC_MESEN } NesFdsCrc;

#define NES_FDS_IMG_TRUNCATED 1u
#define NES_FDS_IMG_TRAILING  2u

typedef struct {
    const uint8_t *image;
    size_t size, data_offset;
    uint32_t side_bytes;
    unsigned sides, flags;
    NesFdsFormat format;
    NesFdsError error;
} NesFdsImage;

#define NES_FDS_SIDE_NO_INFO       0x001u
#define NES_FDS_SIDE_BAD_SIGNATURE 0x002u
#define NES_FDS_SIDE_NO_AMOUNT     0x004u
#define NES_FDS_SIDE_NO_DATA       0x008u
#define NES_FDS_SIDE_OVERRUN       0x010u
#define NES_FDS_SIDE_TRUNCATED     0x020u
#define NES_FDS_SIDE_MISSING_FILES 0x040u
#define NES_FDS_SIDE_BAD_CRC       0x080u
#define NES_FDS_SIDE_HIDDEN_FILES  0x100u
#define NES_FDS_SIDE_TAIL_DATA     0x200u
#define NES_FDS_SIDE_DEFECTS       0x0FFu

typedef struct {
    uint8_t raw[NES_FDS_INFO_BYTES];
    char game_name[4];
    uint8_t licensee, game_type, revision, side_number, disk_number, disk_type;
    uint8_t boot_file_id, country, rewrite_count, actual_side, disk_type_other, disk_version;
    uint8_t mfg_date[3], rewrite_date[3];
    uint8_t writer_serial[2];
} NesFdsDiskInfo;

typedef struct {
    unsigned index;
    uint8_t number, id, type;
    char name[9];
    uint16_t load_addr, size;
    uint32_t header_pos, data_pos;
    const uint8_t *data;
    bool hidden, has_data;
} NesFdsFile;

typedef struct {
    NesFdsDiskInfo info;
    unsigned file_amount, file_count, flags;
    uint32_t end_pos;
    uint8_t end_code;
} NesFdsSide;

typedef struct {
    const NesFdsImage *img;
    unsigned side, index, file_amount, flags;
    uint32_t pos;
    bool done;
} NesFdsWalk;

static inline uint16_t nes_fds_crc16(uint16_t crc, const uint8_t *data, size_t len)
{ return 0; }

static inline bool nes_fds_is_raw_side(const uint8_t *p, size_t size)
{ return 0; }

static inline bool nes_fds_looks_qd(const uint8_t *p, size_t size)
{ return 0; }

static inline bool nes_fds_image(const uint8_t *image, size_t size, NesFdsFormat hint, NesFdsImage *img)
{ memset(img, 0, sizeof(*img)); img->error = NES_FDS_ERR_NOT_FDS; return false; }

static inline const char *nes_fds_format_name(NesFdsFormat f)
{ return "unavailable"; }

static inline int64_t nes_fds_offset(const NesFdsImage *img, unsigned side, int64_t pos)
{ return 0; }

static inline uint8_t nes_fds_byte(const NesFdsImage *img, unsigned side, int64_t pos, bool bounded)
{ return 0; }

static inline size_t nes_fds_side_stream(const NesFdsImage *img, unsigned side, NesFdsProfile profile,
                                         NesFdsCrc crc_mode, uint8_t *out, size_t cap)
{ return 0; }

static inline bool nes_fds_block_fits(NesFdsWalk *w, uint32_t pos, uint32_t len)
{ return 0; }

static inline uint32_t nes_fds_block_end(NesFdsWalk *w, uint32_t pos, uint32_t len)
{ return 0; }

static inline uint8_t nes_fds_walk_byte(const NesFdsWalk *w, uint32_t pos)
{ return 0; }

static inline bool nes_fds_side_begin(const NesFdsImage *img, unsigned side, NesFdsSide *s, NesFdsWalk *w)
{ return 0; }

static inline void nes_fds_walk_end(NesFdsWalk *w)
{  }

static inline bool nes_fds_next_file(NesFdsWalk *w, NesFdsFile *f)
{ return 0; }

static inline bool nes_fds_side(const NesFdsImage *img, unsigned side, NesFdsSide *s)
{ return 0; }

#define NES_FDS_MAPPER        20u
#define NES_FDS_BIOS_BYTES    8192u
#define NES_FDS_BIOS_CRC32    0x5E607DCFu
#define NES_FDS_PRG_RAM_BYTES 32768u
#define NES_FDS_CHR_RAM_BYTES 8192u

static inline void nes_fds_cart_info(NesCartInfo *c)
{  }

static inline bool nes_fds_bios_matches(const uint8_t *bios, size_t size, uint32_t expected_crc32)
{ return 0; }

static inline const char *nes_fds_file_type_name(uint8_t type)
{ return "unavailable"; }
#endif

#endif
