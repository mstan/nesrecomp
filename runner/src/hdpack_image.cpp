/* See hdpack_image.h. The PNG subset follows the PNG specification (ISO/IEC
 * 15948); inflation is the engine's zlib. */
#include "hdpack_image.h"
#include "nes_inflate.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <system_error>
#include <unordered_map>
#include <vector>
/* MinGW's win32 thread model has no std::thread; there the pictures load in turn. */
#if !defined(__GLIBCXX__) || defined(_GLIBCXX_HAS_GTHREADS)
#include <thread>
#define HD_IMAGE_THREADS 1
#endif

namespace {

constexpr uint32_t kPage = HD_IMAGE_PAGE;
constexpr size_t kPagePixels = (size_t)kPage * kPage;
constexpr size_t kPageBytes = kPagePixels * 4;
constexpr uint64_t kMaxPixels = 1ull << 30;
constexpr size_t kHeldBytes = 512 * 1024;

inline uint32_t premultiplied(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    if (a != 255) {
        const uint32_t factor = a + 1;
        r = (r * factor) >> 8; g = (g * factor) >> 8; b = (b * factor) >> 8;
    }
    return a << 24 | r << 16 | g << 8 | b;
}

bool all_zero(const uint8_t *p, size_t n)
{
    uint64_t any = 0, word;
    for (; n >= 8; p += 8, n -= 8) { std::memcpy(&word, p, 8); any |= word; }
    for (; n; --n) any |= *p++;
    return !any;
}

/* Collects one band of pages at a time, then shares the equal ones. */
class PageBuilder {
public:
    bool begin(uint32_t width, uint32_t height)
    {
        if (!width || !height || (uint64_t)width * height > kMaxPixels) return false;
        columns_ = (width + kPage - 1) / kPage;
        const uint32_t rows = (height + kPage - 1) / kPage;
        image_.reset((HdImage *)std::calloc(1, sizeof(HdImage)));
        if (!image_) return false;
        image_->width = width; image_->height = height;
        image_->pages.columns = columns_; image_->pages.rows = rows;
        const size_t count = (size_t)columns_ * rows;
        map_ = (const uint32_t **)std::calloc(count, sizeof(*map_));
        image_->pages.page = map_;
        image_->blocks = (uint32_t **)std::calloc(count, sizeof(*image_->blocks));
        if (!map_ || !image_->blocks) return false;
        band_.assign((size_t)columns_ * kPagePixels, 0);
        drawn_.assign(columns_, 0);
        return true;
    }
    /* Where a row's pixels in one page go; the page then counts as drawn. */
    uint32_t *row(uint32_t column, uint32_t y)
    {
        drawn_[column] = 1;
        return band_.data() + (size_t)column * kPagePixels + (size_t)(y % kPage) * kPage;
    }
    bool row_done(uint32_t y)
    {
        return (y % kPage != kPage - 1 && y != image_->height - 1) || store(y / kPage);
    }
    HdImage *take() { return image_.release(); }

private:
    bool store(uint32_t row)
    {
        for (uint32_t column = 0; column < columns_; ++column) {
            if (!drawn_[column]) continue;
            drawn_[column] = 0;
            uint32_t *pixels = band_.data() + (size_t)column * kPagePixels;
            uint64_t hash = 1469598103934665603ull, any = 0;
            for (size_t i = 0; i < kPagePixels; i += 2) {
                uint64_t word; std::memcpy(&word, pixels + i, 8);
                any |= word; hash = (hash ^ word) * 1099511628211ull; hash ^= hash >> 32;
            }
            if (!any) continue;
            const uint32_t *shared = nullptr;
            const auto same = known_.equal_range(hash);
            for (auto it = same.first; it != same.second && !shared; ++it)
                if (!std::memcmp(it->second, pixels, kPageBytes)) shared = it->second;
            if (!shared) {
                uint32_t *own = (uint32_t *)std::malloc(kPageBytes);
                if (!own) return false;
                std::memcpy(own, pixels, kPageBytes);
                image_->blocks[image_->block_count++] = own;
                known_.emplace(hash, own); shared = own;
            }
            map_[(size_t)row * columns_ + column] = shared;
            std::memset(pixels, 0, kPageBytes);
        }
        return true;
    }
    struct Free { void operator()(HdImage *image) const { hdpack_image_free(image); } };
    std::unique_ptr<HdImage, Free> image_;
    const uint32_t **map_ = nullptr;
    uint32_t columns_ = 0;
    std::vector<uint32_t> band_;
    std::vector<uint8_t> drawn_;
    std::unordered_multimap<uint64_t, const uint32_t *> known_;
};

uint32_t big32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

bool read_whole(const char *path, std::vector<uint8_t> &out)
{
    std::FILE *file = std::fopen(path, "rb");
    if (!file) return false;
    bool good = !std::fseek(file, 0, SEEK_END);
    const long size = good ? std::ftell(file) : -1;
    good = size > 0 && !std::fseek(file, 0, SEEK_SET);
    if (good) {
        out.resize((size_t)size);
        good = std::fread(out.data(), 1, out.size(), file) == out.size();
    }
    std::fclose(file);
    return good;
}

/* Reverses one row's filter. Blocks that carry no difference below and right of
 * empty pixels stay empty, which is most of a map layer. */
bool unfilter(unsigned kind, uint8_t *row, const uint8_t *above, size_t size, size_t step)
{
    if (kind == 0) return true;
    if (kind > 4) return false;
    constexpr size_t kBlock = 64;
    for (size_t at = 0; at < size;) {
        const size_t end = std::min(size, at + kBlock);
        const size_t before = at < step ? at : step;
        if (all_zero(row + at, end - at) && (!before || all_zero(row + at - before, before)) &&
            (kind == 1 || all_zero(above + at - before, end - at + before))) {
            at = end; continue;
        }
        switch (kind) {
        case 1:
            for (size_t i = std::max(at, step); i < end; ++i) row[i] = (uint8_t)(row[i] + row[i - step]);
            break;
        case 2:
            for (size_t i = at; i < end; ++i) row[i] = (uint8_t)(row[i] + above[i]);
            break;
        case 3:
            for (size_t i = at; i < end; ++i)
                row[i] = (uint8_t)(row[i] + (((i < step ? 0 : row[i - step]) + above[i]) >> 1));
            break;
        default:
            for (size_t i = at; i < end; ++i) {
                const int a = i < step ? 0 : row[i - step], b = above[i], c = i < step ? 0 : above[i - step];
                const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
                row[i] = (uint8_t)(row[i] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c));
            }
        }
        at = end;
    }
    return true;
}

HdImage *decode_png(const char *path)
{
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    std::vector<uint8_t> file;
    if (!read_whole(path, file) || file.size() < 57 || std::memcmp(file.data(), signature, 8) ||
        big32(&file[8]) != 13 || std::memcmp(&file[12], "IHDR", 4)) return nullptr;
    const uint32_t width = big32(&file[16]), height = big32(&file[20]);
    const unsigned depth = file[24], color = file[25], interlace = file[28];
    static const uint8_t channels_of[7] = {1, 0, 3, 1, 2, 0, 4};
    if (depth != 8 || color > 6 || !channels_of[color] || file[26] || file[27] || interlace) return nullptr;
    const size_t step = channels_of[color];

    uint32_t palette[256];
    for (uint32_t &entry : palette) entry = 0xff000000u;
    unsigned palette_size = 0;
    struct Span { const uint8_t *data; size_t size; };
    std::vector<Span> spans;
    bool ended = false;
    for (size_t at = 33; !ended && file.size() - at >= 12;) {
        const size_t size = big32(&file[at]);
        if (size > file.size() - at - 12) return nullptr;
        const uint8_t *kind = &file[at + 4], *data = kind + 4;
        if (!std::memcmp(kind, "IDAT", 4)) spans.push_back({data, size});
        else if (!std::memcmp(kind, "IEND", 4)) ended = true;
        else if (!std::memcmp(kind, "PLTE", 4)) {
            if (size > 768 || size % 3) return nullptr;
            palette_size = (unsigned)size / 3;
            for (unsigned i = 0; i < palette_size; ++i)
                palette[i] = premultiplied(data[i * 3], data[i * 3 + 1], data[i * 3 + 2], 255);
        } else if (!std::memcmp(kind, "tRNS", 4)) {
            if (color != 3 || size > palette_size) return nullptr;   /* a color key: the general decoder */
            for (size_t i = 0; i < size; ++i)
                palette[i] = premultiplied(palette[i] >> 16 & 255, palette[i] >> 8 & 255, palette[i] & 255, data[i]);
        } else if (!(kind[0] & 32)) return nullptr;                  /* an unknown critical chunk */
        at += size + 12;
    }
    if (spans.empty() || (color == 3 && !palette_size)) return nullptr;

    PageBuilder pages;
    if (!pages.begin(width, height)) return nullptr;
    struct Close { void operator()(NesInflate *s) const { nes_inflate_close(s); } };
    std::unique_ptr<NesInflate, Close> stream(nes_inflate_open(0));
    if (!stream) return nullptr;
    /* Many rows a call: every call has the inflater keep its last 32 KiB. */
    const size_t row_size = (size_t)width * step, stride = row_size + 1;
    const uint32_t held = (uint32_t)std::min<size_t>(height, std::max<size_t>(1, kHeldBytes / stride));
    std::vector<uint8_t> rows(stride * ((size_t)held + 1), 0);      /* rows[0] is the one above */
    size_t span = 0;
    const uint8_t *in = spans[0].data;
    size_t in_size = spans[0].size;
    bool done = false;
    for (uint32_t y = 0, ready = 0, at = 0; y < height; ++y, ++at) {
        if (at == ready) {
            std::memmove(rows.data(), rows.data() + stride * ready, stride);
            ready = std::min(held, height - y); at = 0;
        }
        uint8_t *out = rows.data() + stride;
        size_t room = at ? 0 : stride * ready;
        while (room) {
            if (done) return nullptr;                               /* fewer rows than declared */
            while (!in_size && span + 1 < spans.size()) { ++span; in = spans[span].data; in_size = spans[span].size; }
            const size_t had_in = in_size, had_room = room;
            const int result = nes_inflate_run(stream.get(), &in, &in_size, &out, &room);
            if (result == NES_INFLATE_ERROR || (result == NES_INFLATE_MORE && had_in == in_size && had_room == room))
                return nullptr;
            done = result == NES_INFLATE_END;
        }
        uint8_t *const above = rows.data() + stride * at + 1, *const row = above + stride;
        if (!unfilter(row[-1], row, above, row_size, step)) return nullptr;
        for (uint32_t x = 0, column = 0; x < width; x += kPage, ++column) {
            const uint32_t n = std::min(kPage, width - x);
            const uint8_t *src = row + (size_t)x * step;
            /* Empty RGBA pixels; every other kind is opaque or has a palette. */
            if (color == 6 && all_zero(src, (size_t)n * 4)) continue;
            uint32_t *dst = pages.row(column, y);
            switch (color) {
            case 0: for (uint32_t i = 0; i < n; ++i) dst[i] = premultiplied(src[i], src[i], src[i], 255); break;
            case 2: for (uint32_t i = 0; i < n; ++i, src += 3) dst[i] = premultiplied(src[0], src[1], src[2], 255); break;
            case 3: for (uint32_t i = 0; i < n; ++i) dst[i] = palette[src[i]]; break;
            case 4: for (uint32_t i = 0; i < n; ++i, src += 2) dst[i] = premultiplied(src[0], src[0], src[0], src[1]); break;
            default: for (uint32_t i = 0; i < n; ++i, src += 4) dst[i] = premultiplied(src[0], src[1], src[2], src[3]);
            }
        }
        if (!pages.row_done(y)) return nullptr;
    }
    return pages.take();
}

HdImage *decode_or_null(const char *path)
{
    try { return decode_png(path); }
    catch (const std::exception &) { return nullptr; }
}

}  // namespace

extern "C" void hdpack_images_load(const char *const *paths, size_t count, HdImage **out)
{
    std::fill(out, out + count, nullptr);
    std::atomic<size_t> next{0};
    const auto work = [&] {
        for (size_t i; (i = next.fetch_add(1)) < count;) out[i] = decode_or_null(paths[i]);
    };
#ifdef HD_IMAGE_THREADS
    const size_t wanted = std::min<size_t>({count, 8, std::max(1u, std::thread::hardware_concurrency())});
    std::vector<std::thread> helpers;
    /* A platform without threads refuses the first one; this thread does it all. */
    try { while (helpers.size() + 1 < wanted) helpers.emplace_back(work); }
    catch (const std::system_error &) {}
    work();
    for (std::thread &helper : helpers) helper.join();
#else
    work();
#endif
}

extern "C" HdImage *hdpack_image_from_rgba(const uint8_t *rgba, uint32_t width, uint32_t height)
{
    try {
        PageBuilder pages;
        if (!rgba || !pages.begin(width, height)) return nullptr;
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t *src = rgba + (size_t)y * width * 4;
            for (uint32_t x = 0, column = 0; x < width; x += kPage, ++column) {
                uint32_t *dst = pages.row(column, y);
                for (uint32_t i = 0, n = std::min(kPage, width - x); i < n; ++i, src += 4)
                    dst[i] = premultiplied(src[0], src[1], src[2], src[3]);
            }
            if (!pages.row_done(y)) return nullptr;
        }
        return pages.take();
    } catch (const std::bad_alloc &) { return nullptr; }
}

extern "C" void hdpack_image_free(HdImage *image)
{
    if (!image) return;
    for (uint32_t i = 0; i < image->block_count; ++i) std::free(image->blocks[i]);
    std::free(image->blocks);
    std::free((void *)image->pages.page);
    std::free(image);
}
