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
    };
    if (fourcc.size() != 4) return false;
    for (const char* k : kKnown) {
        if (std::memcmp(fourcc.data(), k, 4) == 0) return true;
    }
    return false;
}

} // namespace DataRecovery::plugins::shared
