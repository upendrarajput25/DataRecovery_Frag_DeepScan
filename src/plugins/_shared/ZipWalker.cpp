// =============================================================================
//  DataRecovery/plugins/_shared/ZipWalker.cpp
// =============================================================================
#include "DataRecovery/plugins/_shared/ZipWalker.h"

#include <cstring>

namespace DataRecovery::plugins::shared {

namespace {

inline std::uint16_t le16(const byte* p) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(static_cast<unsigned char>(p[0])))      |
        (static_cast<std::uint16_t>(static_cast<unsigned char>(p[1])) << 8));
}
inline std::uint32_t le32(const byte* p) noexcept {
    return  static_cast<std::uint32_t>(static_cast<unsigned char>(p[0]))        |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[2])) << 16)|
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[3])) << 24);
}

bool magic_at(ByteView buf, std::size_t off,
              unsigned char a, unsigned char b,
              unsigned char c, unsigned char d) noexcept {
    if (buf.size() < off + 4) return false;
    return  static_cast<unsigned char>(buf[off + 0]) == a
         && static_cast<unsigned char>(buf[off + 1]) == b
         && static_cast<unsigned char>(buf[off + 2]) == c
         && static_cast<unsigned char>(buf[off + 3]) == d;
}

} // namespace

bool ZipWalker::is_lfh(ByteView buf) noexcept {
    return magic_at(buf, 0, 0x50, 0x4B, 0x03, 0x04);
}
bool ZipWalker::is_central(ByteView buf) noexcept {
    return magic_at(buf, 0, 0x50, 0x4B, 0x01, 0x02);
}
bool ZipWalker::is_eocd(ByteView buf) noexcept {
    return magic_at(buf, 0, 0x50, 0x4B, 0x05, 0x06);
}

ZipWalker::LfhInfo ZipWalker::parse_lfh(ByteView buf) noexcept {
    LfhInfo info;
    if (buf.size() < 30) return info;
    if (!is_lfh(buf))    return info;

    const auto* p = reinterpret_cast<const byte*>(buf.data());
    info.version_needed    = le16(p +  4);
    info.flags             = le16(p +  6);
    info.compression       = le16(p +  8);
    info.crc32             = le32(p + 14);
    info.compressed_size   = le32(p + 18);
    info.uncompressed_size = le32(p + 22);
    info.fname_len         = le16(p + 26);
    info.extra_len         = le16(p + 28);

    const std::size_t need = 30 + info.fname_len + info.extra_len;
    if (buf.size() < need) {
        info.header_bytes = 30;          // partial — don't expose fname
        return info;
    }
    info.fname = std::string_view(
        reinterpret_cast<const char*>(p + 30), info.fname_len);
    info.header_bytes = need;
    info.ok = true;
    return info;
}

bool ZipWalker::any_lfh_with_path_prefix(ByteView buf,
                                         std::string_view prefix) noexcept {
    // Scan every byte position for a fresh LFH; this is robust to OOXML files
    // that start with a tiny [Content_Types].xml LFH then put word/xl/ppt
    // entries deeper in. Bounded by buf.size().
    if (buf.size() < 30) return false;
    const std::size_t end = buf.size() - 4;
    for (std::size_t i = 0; i <= end; ++i) {
        if (i + 30 > buf.size()) break;
        ByteView sub(buf.data() + i, buf.size() - i);
        if (!is_lfh(sub)) continue;
        const auto info = parse_lfh(sub);
        if (!info.ok) continue;
        if (info.fname.size() >= prefix.size()
            && std::memcmp(info.fname.data(), prefix.data(), prefix.size()) == 0) {
            return true;
        }
        // Skip past the LFH header proper; data may follow.
        i += info.header_bytes - 1;       // -1 because the for-loop will ++i
    }
    return false;
}

std::uint64_t ZipWalker::predict_size_via_eocd(ByteView buf) noexcept {
    if (buf.size() < 22) return 0;
    // EOCD has variable-length comment at the end. Search backwards.
    for (std::size_t i = buf.size() - 22; i + 22 >= 22; --i) {
        ByteView sub(buf.data() + i, buf.size() - i);
        if (is_eocd(sub)) {
            const std::uint16_t comment_len =
                le16(reinterpret_cast<const byte*>(buf.data() + i + 20));
            return static_cast<std::uint64_t>(i) + 22ull + comment_len;
        }
        if (i == 0) break;
    }
    return 0;
}

} // namespace DataRecovery::plugins::shared
