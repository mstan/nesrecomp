#include "nes_inflate.h"
#include <stdlib.h>
#include <zlib.h>

struct NesInflate { z_stream z; };

NesInflate *nes_inflate_open(int raw)
{
    NesInflate *stream = (NesInflate *)calloc(1, sizeof(*stream));
    if (stream && inflateInit2(&stream->z, raw ? -MAX_WBITS : MAX_WBITS) != Z_OK) {
        free(stream);
        return NULL;
    }
    /* A PNG's checksum would cost as much as expanding it, and a wrong pixel
     * is the worst it could find. A ZIP's CRC32 is the reader's to check. */
    if (stream && !raw) inflateValidate(&stream->z, 0);
    return stream;
}

int nes_inflate_run(NesInflate *stream, const uint8_t **in, size_t *in_size,
                    uint8_t **out, size_t *out_size)
{
    const uInt most = (uInt)1 << 30;
    z_stream *z = &stream->z;
    const uInt give = *in_size > most ? most : (uInt)*in_size;
    const uInt room = *out_size > most ? most : (uInt)*out_size;
    z->next_in = (Bytef *)*in; z->avail_in = give;
    z->next_out = *out; z->avail_out = room;
    const int result = inflate(z, Z_NO_FLUSH);
    *in += give - z->avail_in; *in_size -= give - z->avail_in;
    *out += room - z->avail_out; *out_size -= room - z->avail_out;
    if (result == Z_STREAM_END) return NES_INFLATE_END;
    /* Z_BUF_ERROR: nothing could move with this input and room. */
    return result == Z_OK || result == Z_BUF_ERROR ? NES_INFLATE_MORE : NES_INFLATE_ERROR;
}

void nes_inflate_close(NesInflate *stream)
{
    if (!stream) return;
    inflateEnd(&stream->z);
    free(stream);
}

uint32_t nes_crc32(uint32_t crc, const uint8_t *data, size_t size)
{
    while (size) {
        const uInt n = size > ((uInt)1 << 30) ? (uInt)1 << 30 : (uInt)size;
        crc = (uint32_t)crc32(crc, data, n);
        data += n; size -= n;
    }
    return crc;
}
