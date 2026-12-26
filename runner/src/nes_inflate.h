/* Streaming DEFLATE over the engine's zlib (recomp-persistence-core's
 * provider). HD pack imports and PNG layers are too large to expand in memory:
 * a reader hands in what it has and takes what fits. zlib's own headers and
 * symbol prefix stay inside nes_inflate.c. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NesInflate NesInflate;
enum { NES_INFLATE_ERROR = -1, NES_INFLATE_MORE = 0, NES_INFLATE_END = 1 };

/* raw: a bare DEFLATE stream (ZIP); otherwise a zlib stream (PNG). */
NesInflate *nes_inflate_open(int raw);
/* Consumes from *in and fills *out, advancing both and their sizes. MORE: call
 * again with more input or more room. */
int nes_inflate_run(NesInflate *stream, const uint8_t **in, size_t *in_size,
                    uint8_t **out, size_t *out_size);
void nes_inflate_close(NesInflate *stream);
/* CRC32 of what `crc` already covers (0 to begin) followed by `data`. */
uint32_t nes_crc32(uint32_t crc, const uint8_t *data, size_t size);

#ifdef __cplusplus
}
#endif
