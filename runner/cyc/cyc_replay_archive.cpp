// Finalize only after DiagnosticSession has drained. Each segment remains
// individually seekable in the ZIP. Never prune another session's files.
#include "cyc_replay.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <cstdint>
#include <zlib.h>

namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;

struct Entry {
    fs::path path;
    std::string name;
    uint32_t offset, size, packed, crc;
    uint16_t method;
};

// Flat ZIP32. Compress one checkpoint at a time with the engine's zlib.
class Archive {
    std::ofstream out;
    std::vector<Entry> entries;

    uint32_t offset() {
        const auto pos = out.tellp();
        if (pos < 0 || pos >= 0xffffffffLL) throw std::runtime_error("ZIP size limit");
        return static_cast<uint32_t>(pos);
    }
    void u16(uint16_t n) { out.put(char(n)); out.put(char(n >> 8)); }
    void u32(uint32_t n) { u16(uint16_t(n)); u16(uint16_t(n >> 16)); }
    void header(const Entry &e, bool central) {
        u32(central ? 0x02014b50 : 0x04034b50);
        if (central) u16(20);
        u16(20); u16(0x800); u16(e.method); u16(0); u16(33);
        u32(e.crc); u32(e.packed); u32(e.size);
        u16(uint16_t(e.name.size())); u16(0);
        if (central) { u16(0); u16(0); u16(0); u32(0); u32(e.offset); }
        out << e.name;
    }
public:
    explicit Archive(const fs::path &path) {
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.open(path, std::ios::binary);
    }
    void add(const fs::path &path, const std::string &name) {
        if (!fs::is_regular_file(fs::symlink_status(path))) throw std::runtime_error("missing replay file");
        auto len = fs::file_size(path);
        if (len > 512u * 1024 * 1024) throw std::runtime_error("oversized replay file");
        Bytes data(static_cast<size_t>(len));
        std::ifstream in(path, std::ios::binary);
        if (!in || (len && !in.read(reinterpret_cast<char *>(data.data()), len)))
            throw std::runtime_error("cannot read replay file");
        Entry e{path, name, offset(), uint32_t(len), uint32_t(len), 0, 0};
        e.crc = uint32_t(crc32(0, data.data(), e.size));
        Bytes compressed(compressBound(e.size));
        z_stream stream{};
        if (len && deflateInit2(&stream, 3, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK) {
            stream.next_in = data.data();
            stream.avail_in = e.size;
            stream.next_out = compressed.data();
            stream.avail_out = static_cast<uInt>(compressed.size());
            if (deflate(&stream, Z_FINISH) == Z_STREAM_END && stream.total_out < len) {
                e.method = 8;
                e.packed = uint32_t(stream.total_out);
            }
            deflateEnd(&stream);
        }
        const auto *payload = e.method ? compressed.data() : data.data();
        header(e, false);
        if (e.packed) out.write(reinterpret_cast<const char *>(payload), e.packed);
        entries.push_back(e);
    }
    void publish(const fs::path &temp, const fs::path &dest) {
        const auto start = offset();
        for (auto &e : entries) header(e, true);
        const auto end = offset();
        u32(0x06054b50); u16(0); u16(0);
        u16(uint16_t(entries.size())); u16(uint16_t(entries.size()));
        u32(end - start); u32(start); u16(0);
        out.close();
        if (fs::exists(dest)) throw std::runtime_error("archive already exists");
        fs::rename(temp, dest);
        std::error_code ec;
        for (auto &e : entries)
            if (e.path.parent_path() == temp.parent_path() && e.name != "session.log")
                fs::remove(e.path, ec);
        fs::remove(temp.parent_path(), ec); // only if empty
    }
};
}

// Atomically reserve a recovery directory. A second launch within the
// same second, even in the same process, must never overwrite a replay.
extern "C" bool cyc_archive_begin(const char *root, char *name, size_t capacity,
                                  char *folder, size_t size) {
    try {
        const std::string base(name);
        for (unsigned i = 0; i < 1000; ++i) {
            auto stem = i ? base + "0" + std::to_string(i) : base;
            auto path = fs::u8path(root) / (stem + ".partial");
            auto utf8 = path.generic_u8string();
            if (stem.size() >= capacity || utf8.size() >= size) return false;
            if (fs::exists(fs::u8path(root) / (stem + ".zip")) || !fs::create_directory(path)) continue;
            std::snprintf(name, capacity, "%s", stem.c_str());
            std::snprintf(folder, size, "%s", reinterpret_cast<const char *>(utf8.c_str()));
            return true;
        }
    } catch (...) {}
    return false;
}

extern "C" bool cyc_archive_finish(const char *folder, const char *stem, unsigned first,
                                   unsigned last, const char *log) {
    try {
        auto dir = fs::u8path(folder);
        auto temp = dir / "session.zip.tmp";
        if (!last) { fs::remove(dir); return true; }
        if (!first || first > last || last - first >= CYC_REPLAY_SEGMENTS || last == UINT32_MAX) return false;
        Archive zip(temp);
        for (unsigned i = first; i <= last; ++i) {
            std::ostringstream id;
            id.imbue(std::locale::classic());
            id << stem << '-' << std::setfill('0') << std::setw(6) << i << ".cycreplay";
            for (const char *suffix : {"", ".state", ".config.ini", ".mods.toml"}) {
                auto name = id.str() + suffix;
                auto path = dir / name;
                if (*suffix && std::string(suffix) != ".state" && !fs::exists(path)) continue;
                zip.add(path, name);
            }
        }
        if (log && *log) zip.add(fs::u8path(log), "session.log");
        zip.publish(temp, dir.parent_path() / (std::string(stem) + ".zip"));
        return true;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[replay] archive failed: %s\n", e.what());
        return false;
    }
}
