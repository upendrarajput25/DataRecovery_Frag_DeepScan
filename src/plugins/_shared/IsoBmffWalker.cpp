// =============================================================================
//  DataRecovery/plugins/_shared/IsoBmffWalker.cpp
// =============================================================================
#include "DataRecovery/plugins/_shared/IsoBmffWalker.h"

#include <cstring>

namespace DataRecovery::plugins::shared {

namespace {

inline std::uint32_t be32(const byte* p) noexcept {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(p[0])) << 24) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[1])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[2])) <<  8) |
            static_cast<std::uint32_t>(static_cast<unsigned char>(p[3]));
}
inline std::uint64_t be64(const byte* p) noexcept {
    return (static_cast<std::uint64_t>(be32(p)) << 32) |
            static_cast<std::uint64_t>(be32(p + 4));
}

} // namespace

bool IsoBmffWalker::is_printable_4cc(const byte* p) noexcept {
    for (int i = 0; i < 4; ++i) {
        const auto c = static_cast<unsigned char>(p[i]);
        const bool ok = (c >= 'a' && c <= 'z')
                     || (c >= 'A' && c <= 'Z')
                     || (c >= '0' && c <= '9')
                     ||  c == ' ' || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

IsoBmffWalker::AtomHeader IsoBmffWalker::parse_at(ByteView buf, std::size_t offset) noexcept {
    AtomHeader h;
    if (buf.size() < offset + 8) return h;
    const byte* p = buf.data() + offset;
    if (!is_printable_4cc(p + 4)) return h;

    h.fourcc = std::string_view(reinterpret_cast<const char*>(p + 4), 4);

    const std::uint32_t size32 = be32(p);
    if (size32 == 1) {
        if (buf.size() < offset + 16) return h;
        h.size       = be64(p + 8);
        h.header_len = 16;
        if (h.size < 16) return h;
    } else if (size32 == 0) {
        h.size       = 0;
        h.header_len = 8;
    } else {
        if (size32 < 8) return h;
        h.size       = size32;
        h.header_len = 8;
    }
    h.ok = true;
    return h;
}

bool IsoBmffWalker::has_ftyp_at_offset_4(ByteView buf) noexcept {
    if (buf.size() < 8) return false;
    return  buf[4] == byte{'f'} && buf[5] == byte{'t'}
         && buf[6] == byte{'y'} && buf[7] == byte{'p'};
}

bool IsoBmffWalker::is_known_top_level(std::string_view fourcc) noexcept {
    static constexpr const char* kKnown[] = {
        "ftyp", "moov", "mdat", "free", "skip", "wide", "udta", "meta",
        "mvex", "moof", "mfra", "sidx", "ssix", "styp", "pdin", "uuid",
        // JPEG-2000 top-level boxes ('jP  ' is the 12-byte signature box).
        "jP  ", "jp2h", "jp2c", "xml ", "colr",
    };
    if (fourcc.size() != 4) return false;
    for (const char* k : kKnown) {
        if (std::memcmp(fourcc.data(), k, 4) == 0) return true;
    }
    return false;
}

std::string_view IsoBmffWalker::major_brand(ByteView buf) noexcept {
    if (!has_ftyp_at_offset_4(buf)) return {};
    if (buf.size() < 12) return {};
    return std::string_view(reinterpret_cast<const char*>(buf.data() + 8), 4);
}

bool IsoBmffWalker::has_brand(ByteView buf, std::string_view brand) noexcept {
    if (brand.size() != 4) return false;
    if (!has_ftyp_at_offset_4(buf)) return false;
    // The ftyp box header is at +0 (size,'ftyp'); major brand at +8, minor at
    // +12, compatible brands from +16 up to the declared ftyp box size.
    const auto box = parse_at(buf, 0);
    if (!box.ok || box.fourcc != "ftyp") return false;

    // Major brand at +8.
    if (buf.size() >= 12 &&
        std::memcmp(buf.data() + 8, brand.data(), 4) == 0) {
        return true;
    }
    // Compatible brands: clamp the scan to whatever is actually present.
    std::size_t end = buf.size();
    if (box.size >= 16 && box.size <= buf.size()) {
        end = static_cast<std::size_t>(box.size);
    }
    for (std::size_t off = 16; off + 4 <= end; off += 4) {
        if (std::memcmp(buf.data() + off, brand.data(), 4) == 0) return true;
    }
    return false;
}

IsoBmffWalker::AtomHeader
IsoBmffWalker::find_top_level(ByteView buf, std::string_view fourcc) noexcept {
    std::size_t cursor = 0;
    while (cursor + 8 <= buf.size()) {
        const auto a = parse_at(buf, cursor);
        if (!a.ok) break;
        if (a.fourcc == fourcc) return a;
        if (a.size == 0) break;                       // to-EOF; nothing after it
        if (a.size > buf.size() - cursor) break;      // spills past buffer
        cursor += static_cast<std::size_t>(a.size);
    }
    return AtomHeader{};
}

bool IsoBmffWalker::is_jp2_signature(ByteView buf) noexcept {
    static const unsigned char kSig[12] = {
        0x00, 0x00, 0x00, 0x0C, 'j', 'P', ' ', ' ', 0x0D, 0x0A, 0x87, 0x0A
    };
    if (buf.size() < 12) return false;
    return std::memcmp(buf.data(), kSig, 12) == 0;
}

} // namespace DataRecovery::plugins::shared
