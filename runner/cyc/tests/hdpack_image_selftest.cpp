/* The page decoder against pictures written here: every color type, row filter
 * and page edge, split and repeated data, and what it leaves to stb_image. */
#include "hdpack_image.h"
#include "nes_inflate.h"
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using Bytes = std::vector<uint8_t>;
static int failures;
static void check(bool value, const char *what, int color = -1)
{
    if (value) return;
    std::fprintf(stderr, "FAIL %s (color type %d)\n", what, color); ++failures;
}
static void put32(Bytes &out, uint32_t v) { for (int s = 24; s >= 0; s -= 8) out.push_back((uint8_t)(v >> s)); }
static void chunk(Bytes &out, const char *kind, const Bytes &data)
{
    put32(out, (uint32_t)data.size());
    const size_t at = out.size();
    out.insert(out.end(), kind, kind + 4); out.insert(out.end(), data.begin(), data.end());
    put32(out, nes_crc32(0, &out[at], out.size() - at));
}
static const unsigned channels[7] = {1, 0, 3, 1, 2, 0, 4};
struct Picture { uint32_t w, h; int color; unsigned depth = 8; Bytes samples, plte, trns; };

/* Row y uses filter y % 5; the DEFLATE stream is stored blocks. */
static Bytes png(const Picture &p, size_t idat = 1000, uint8_t interlace = 0)
{
    const size_t step = channels[p.color], row = p.w * step;
    Bytes raw;
    for (uint32_t y = 0; y < p.h; ++y) {
        raw.push_back((uint8_t)(y % 5));
        for (size_t i = 0; i < row; ++i) {
            const uint8_t *s = &p.samples[y * row + i];
            const int a = i < step ? 0 : s[-(ptrdiff_t)step], b = y ? s[-(ptrdiff_t)row] : 0,
                      c = i < step || !y ? 0 : s[-(ptrdiff_t)(row + step)];
            const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
            const int predicted[5] = {0, a, b, (a + b) / 2, pa <= pb && pa <= pc ? a : pb <= pc ? b : c};
            raw.push_back((uint8_t)(*s - predicted[y % 5]));
        }
    }
    Bytes stream = {0x78, 0x01};
    for (size_t at = 0; at < raw.size();) {
        const size_t n = std::min<size_t>(raw.size() - at, 65535);
        const uint8_t head[5] = {(uint8_t)(at + n == raw.size()), (uint8_t)n, (uint8_t)(n >> 8), (uint8_t)~n, (uint8_t)(~n >> 8)};
        stream.insert(stream.end(), head, head + 5);
        stream.insert(stream.end(), raw.begin() + at, raw.begin() + at + n); at += n;
    }
    uint32_t s1 = 1, s2 = 0;
    for (uint8_t v : raw) { s1 = (s1 + v) % 65521; s2 = (s2 + s1) % 65521; }
    put32(stream, s2 << 16 | s1);
    Bytes out = {0x89, 'P', 'N', 'G', 13, 10, 26, 10}, head;
    put32(head, p.w); put32(head, p.h);
    const uint8_t rest[5] = {(uint8_t)p.depth, (uint8_t)p.color, 0, 0, interlace};
    head.insert(head.end(), rest, rest + 5);
    chunk(out, "IHDR", head); chunk(out, "tEXt", {'a', 0, 'b'});
    if (!p.plte.empty()) chunk(out, "PLTE", p.plte);
    if (!p.trns.empty()) chunk(out, "tRNS", p.trns);
    for (size_t at = 0; at < stream.size(); at += idat)
        chunk(out, "IDAT", Bytes(stream.begin() + at, stream.begin() + std::min(stream.size(), at + idat)));
    chunk(out, "IEND", {});
    return out;
}
static HdImage *load(const Bytes &file)
{
    const char *path = "hdpack-image-selftest.png";
    std::FILE *f = std::fopen(path, "wb");
    if (!f || std::fwrite(file.data(), 1, file.size(), f) != file.size() || std::fclose(f)) std::abort();
    HdImage *image = nullptr;
    hdpack_images_load(&path, 1, &image);
    std::remove(path);
    return image;
}
static uint32_t expected(const Picture &p, uint32_t x, uint32_t y)
{
    const uint8_t *s = &p.samples[((size_t)y * p.w + x) * channels[p.color]];
    uint32_t r = s[0], g = s[0], b = s[0], a = 255;
    if (p.color == 2 || p.color == 6) { g = s[1]; b = s[2]; }
    if (p.color == 6) a = s[3];
    if (p.color == 4) a = s[1];
    if (p.color == 3) {
        r = p.plte[s[0] * 3]; g = p.plte[s[0] * 3 + 1]; b = p.plte[s[0] * 3 + 2];
        a = s[0] < p.trns.size() ? p.trns[s[0]] : 255;
    }
    if (a != 255) { r = r * (a + 1) >> 8; g = g * (a + 1) >> 8; b = b * (a + 1) >> 8; }
    return a << 24 | r << 16 | g << 8 | b;
}

int main()
{
    for (int color : {0, 2, 3, 4, 6}) {
        Picture p{300, 270, color, 8, {}, {}, {}};
        p.samples.resize((size_t)p.w * p.h * channels[color]);
        uint32_t seed = 7;
        for (uint8_t &v : p.samples) { seed = seed * 1103515245u + 12345u; v = (uint8_t)(seed >> 16); }
        if (color == 3) {
            for (int i = 0; i < 768; ++i) p.plte.push_back((uint8_t)(i * 7));
            for (int i = 0; i < 100; ++i) p.trns.push_back((uint8_t)(i * 2));
        }
        HdImage *image = load(png(p));
        check(image && image->width == p.w && image->height == p.h &&
              image->pages.columns == 3 && image->pages.rows == 3, "loads", color);
        bool same = image != nullptr;
        for (uint32_t y = 0; same && y < p.h; ++y) for (uint32_t x = 0; x < p.w; ++x)
            same &= hdpack_page_pixel(&image->pages, x, y) == expected(p, x, y);
        check(same, "every pixel", color);
        hdpack_image_free(image);
    }

    /* A sparse layer: empty pages take nothing and equal pages are one. The row
     * buffer must carry the row above across its refills. */
    Picture sparse{128 * 5, 128 * 9, 6, 8, {}, {}, {}};
    sparse.samples.resize((size_t)sparse.w * sparse.h * 4);
    const auto pixel = [&](uint32_t x, uint32_t y) { return &sparse.samples[((size_t)y * sparse.w + x) * 4]; };
    for (uint32_t page : {1u, 3u, 17u}) for (uint32_t i = 0; i < 128; ++i) {
        uint8_t *s = pixel(page % 5 * 128 + i, page / 5 * 128 + (i * 5 & 127));
        s[0] = (uint8_t)i; s[1] = 9; s[2] = 200; s[3] = 255;
    }
    pixel(4 * 128, 8 * 128 + 127)[3] = 255;
    HdImage *image = load(png(sparse, 70000));
    check(image && image->block_count == 2, "equal pages are stored once");
    if (image) {
        const uint32_t *const *page = image->pages.page;
        check(page[1] && page[1] == page[3] && page[1] == page[17] && page[44] && page[44] != page[1] && !page[0] && !page[43],
              "empty pages take nothing");
        bool same = true;
        for (uint32_t y = 0; y < sparse.h; ++y) for (uint32_t x = 0; x < sparse.w; ++x)
            same &= hdpack_page_pixel(&image->pages, x, y) == expected(sparse, x, y);
        check(same, "every pixel of a sparse layer");
        HdImage *copy = hdpack_image_from_rgba(sparse.samples.data(), sparse.w, sparse.h);
        check(copy && copy->block_count == 2, "an expanded picture gives the same pages");
        hdpack_image_free(copy);
    }
    hdpack_image_free(image);

    /* Damaged files and those left to the general decoder load nothing. */
    Picture small{9, 9, 6, 8, Bytes(9 * 9 * 4, 77), {}, {}};
    const Bytes good = png(small);
    image = load(good); check(image != nullptr, "the control loads"); hdpack_image_free(image);
    for (size_t size = 0; size < good.size() - 24; size += 7)
        check(!load(Bytes(good.begin(), good.begin() + (ptrdiff_t)size)), "a truncated file is refused");
    check(!load(png(small, 1000, 1)), "interlaced files are left to the general decoder");
    small.depth = 16; check(!load(png(small)), "16-bit files are left to the general decoder");
    small.depth = 8; small.h = 10; small.samples.resize(9 * 10 * 4);
    Bytes shorter = png(small); shorter[23] = 11;                  /* declares a row more than it has */
    check(!load(shorter), "missing rows are refused");
    if (failures) return 1;
    std::puts("PASS: HD pack pictures decode exactly into shared pages");
    return 0;
}
