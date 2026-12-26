/* See nes_zip.hpp. Written from PKWARE's APPNOTE.TXT. */
#include "nes_zip.hpp"
#include "nes_inflate.h"

#include <algorithm>
#include <memory>

namespace NESRecomp {
namespace {

constexpr size_t kChunk = 256 * 1024;
constexpr size_t kMostDirectory = 16 * 1024 * 1024;

uint32_t le16(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8; }
uint32_t le32(const uint8_t* p) { return le16(p) | le16(p + 2) << 16; }

}  // namespace

bool ZipFile::fail(std::string* error, const std::string& what) const {
    if (error) *error = what;
    return false;
}

bool ZipFile::bytes_at(uint64_t at, uint8_t* out, size_t size) {
    if (at > size_ || size > size_ - at) return false;
    file_.clear();
    file_.seekg((std::streamoff)(offset_ + at));
    return (bool)file_.read((char*)out, (std::streamsize)size);
}

bool ZipFile::open(const std::filesystem::path& path, std::string* error) {
    std::error_code ec;
    const uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec) return fail(error, "cannot open " + path.u8string());
    return open(path, 0, size, error);
}

bool ZipFile::open(const std::filesystem::path& path, uint64_t offset, uint64_t size, std::string* error) {
    path_ = path; offset_ = offset; size_ = size;
    members_.clear(); directory_.clear();
    file_.close(); file_.clear();
    file_.open(path, std::ios::binary);
    if (!file_) return fail(error, "cannot open " + path.u8string());

    /* The end record lies in the last 64 KiB; a comment may follow it. */
    std::vector<uint8_t> tail((size_t)std::min<uint64_t>(size, 22 + 65535));
    if (tail.size() < 22 || !bytes_at(size - tail.size(), tail.data(), tail.size()))
        return fail(error, "not a ZIP archive");
    size_t end = tail.size() - 22;
    while (le32(&tail[end]) != 0x06054b50u || le16(&tail[end + 20]) > tail.size() - end - 22)
        if (!end--) return fail(error, "not a ZIP archive");
    const uint8_t* record = &tail[end];
    const uint32_t count = le16(record + 10), length = le32(record + 12), start = le32(record + 16);
    if (count == 0xffff || length == 0xffffffffu || start == 0xffffffffu)
        return fail(error, "ZIP64 archives are not supported");
    if (le16(record + 4) || le16(record + 6) || le16(record + 8) != count)
        return fail(error, "split ZIP archives are not supported");
    if (length > kMostDirectory) return fail(error, "the ZIP directory is too large");
    directory_.resize(length);
    if (!bytes_at(start, directory_.data(), length)) return fail(error, "the ZIP directory is damaged");

    for (size_t at = 0, i = 0; i < count; ++i) {
        const uint8_t* p = directory_.data() + at;
        if (directory_.size() - at < 46 || le32(p) != 0x02014b50u)
            return fail(error, "the ZIP directory is damaged");
        const size_t name = le16(p + 28), rest = le16(p + 30) + (size_t)le16(p + 32);
        if (directory_.size() - at - 46 < name + rest) return fail(error, "the ZIP directory is damaged");
        ZipMember m;
        m.name.assign((const char*)p + 46, name);
        std::replace(m.name.begin(), m.name.end(), '\\', '/');
        m.directory = !m.name.empty() && m.name.back() == '/';
        m.method = (uint16_t)le16(p + 10);
        m.crc = le32(p + 16); m.packed = le32(p + 20); m.size = le32(p + 24);
        m.attributes = le32(p + 38); m.header = le32(p + 42);
        if (le16(p + 8) & 1) return fail(error, "encrypted ZIP entries are not supported");
        if (m.packed == 0xffffffffu || m.size == 0xffffffffu || m.header == 0xffffffffu)
            return fail(error, "ZIP64 archives are not supported");
        members_.push_back(std::move(m));
        at += 46 + name + rest;
    }
    return true;
}

bool ZipFile::data_at(const ZipMember& member, uint64_t& at, std::string* error) {
    uint8_t header[30];
    if (!bytes_at(member.header, header, sizeof(header)) || le32(header) != 0x04034b50u)
        return fail(error, "damaged ZIP entry: " + member.name);
    at = member.header + sizeof(header) + le16(header + 26) + le16(header + 28);
    return at <= size_ && member.packed <= size_ - at ? true : fail(error, "damaged ZIP entry: " + member.name);
}

bool ZipFile::read(const ZipMember& member, const Sink& sink, std::string* error) {
    const std::string damaged = "damaged ZIP entry: " + member.name;
    if (member.method != 0 && member.method != 8)
        return fail(error, "ZIP compression method is not supported: " + member.name);
    if (!member.method && member.packed != member.size) return fail(error, damaged);
    uint64_t at;
    if (!data_at(member, at, error)) return false;
    struct Close { void operator()(NesInflate* stream) const { nes_inflate_close(stream); } };
    std::unique_ptr<NesInflate, Close> stream(member.method ? nes_inflate_open(1) : nullptr);
    if (member.method && !stream) return fail(error, "out of memory");

    std::vector<uint8_t> packed(kChunk), expanded(member.method ? kChunk : 0);
    uint64_t left = member.packed, written = 0;
    uint32_t crc = 0;
    auto emit = [&](const uint8_t* data, size_t size) {
        written += size;
        if (written > member.size) return fail(error, damaged);
        crc = nes_crc32(crc, data, size);
        return sink(data, size) ? true : fail(error, "cannot write " + member.name);
    };
    bool ended = !member.method;
    size_t have = 0;
    const uint8_t* in = nullptr;
    while (left || (have && !ended)) {
        if (!have) {
            have = (size_t)std::min<uint64_t>(left, packed.size());
            if (!bytes_at(at, packed.data(), have)) return fail(error, damaged);
            at += have; left -= have; in = packed.data();
        }
        if (!member.method) {
            if (!emit(in, have)) return false;
            have = 0; continue;
        }
        if (ended) return fail(error, damaged);
        for (int state = NES_INFLATE_MORE; state == NES_INFLATE_MORE;) {
            uint8_t* out = expanded.data();
            size_t room = expanded.size();
            const size_t before = have;
            state = nes_inflate_run(stream.get(), &in, &have, &out, &room);
            const size_t made = expanded.size() - room;
            if (state == NES_INFLATE_ERROR || (made && !emit(expanded.data(), made)))
                return state == NES_INFLATE_ERROR ? fail(error, damaged) : false;
            ended = state == NES_INFLATE_END;
            if (!made && before == have) break;         /* needs more input */
        }
        if (!ended && have) return fail(error, damaged);
    }
    return ended && written == member.size && crc == member.crc ? true : fail(error, damaged);
}

bool ZipFile::open_stored(const ZipMember& member, ZipFile& inner, std::string* error) {
    uint64_t at;
    if (member.method || member.packed != member.size) return fail(error, "not a stored ZIP entry: " + member.name);
    return data_at(member, at, error) && inner.open(path_, offset_ + at, member.size, error);
}

}  // namespace NESRecomp
