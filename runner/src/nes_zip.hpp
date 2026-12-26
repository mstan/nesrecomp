/* Reads a ZIP download from disk, a member at a time: creator downloads run to
 * hundreds of megabytes and hold more ZIPs. Unlike recomp-mod-core's archive
 * API it never holds the file, nor expands members nobody asked for. */
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace NESRecomp {

struct ZipMember {
    std::string name;                   /* '/' separators; ends in '/' for a folder */
    uint64_t packed = 0, size = 0, header = 0;
    uint32_t crc = 0, attributes = 0;
    uint16_t method = 0;
    bool directory = false;
};

class ZipFile {
public:
    using Sink = std::function<bool(const uint8_t* data, size_t size)>;

    /* The archive is `size` bytes at `offset` of the file: a member another
     * archive stores uncompressed opens in place. */
    bool open(const std::filesystem::path& path, uint64_t offset, uint64_t size, std::string* error);
    bool open(const std::filesystem::path& path, std::string* error);

    const std::vector<ZipMember>& members() const { return members_; }
    /* The central directory's bytes: every member's name, size and CRC32. */
    const std::vector<uint8_t>& directory() const { return directory_; }
    /* Expands a member into `sink` in order and checks its size and CRC32. */
    bool read(const ZipMember& member, const Sink& sink, std::string* error);
    /* Opens a ZIP member that is stored uncompressed. */
    bool open_stored(const ZipMember& member, ZipFile& inner, std::string* error);

private:
    bool fail(std::string* error, const std::string& what) const;
    bool bytes_at(uint64_t at, uint8_t* out, size_t size);
    bool data_at(const ZipMember& member, uint64_t& at, std::string* error);

    std::filesystem::path path_;
    std::ifstream file_;
    uint64_t offset_ = 0, size_ = 0;
    std::vector<ZipMember> members_;
    std::vector<uint8_t> directory_;
};

}  // namespace NESRecomp
