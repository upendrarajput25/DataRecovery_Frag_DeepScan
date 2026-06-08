// =============================================================================
//  DataRecovery/plugins/_shared/OleWalker.cpp
// =============================================================================
#include "DataRecovery/plugins/_shared/OleWalker.h"

#include <cstring>

namespace DataRecovery::plugins::shared {

namespace {

const unsigned char kMagic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};

inline std::uint16_t rd16(const byte* p) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<unsigned char>(p[0]) |
        (static_cast<unsigned char>(p[1]) << 8));
}
inline std::uint32_t rd32(const byte* p) noexcept {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(p[0]))
         | (static_cast<std::uint32_t>(static_cast<unsigned char>(p[1])) << 8)
         | (static_cast<std::uint32_t>(static_cast<unsigned char>(p[2])) << 16)
         | (static_cast<std::uint32_t>(static_cast<unsigned char>(p[3])) << 24);
}

constexpr std::uint32_t kEndOfChain = 0xFFFFFFFE;
constexpr std::uint32_t kFreeSect   = 0xFFFFFFFF;

// Fold a 128-byte directory entry's UTF-16LE name to a printable ASCII string.
// Non-ASCII code units are dropped; this is only used for name matching against
// known ASCII stream names ("WordDocument", "Workbook", ...).
std::string fold_name(const byte* entry, std::size_t avail) noexcept {
    if (avail < 66) return {};
    std::uint16_t name_len = rd16(entry + 64);   // bytes incl. terminating NUL
    if (name_len < 2 || name_len > 64) return {};
    const std::size_t units = static_cast<std::size_t>(name_len / 2) - 1;  // drop NUL
    std::string out;
    out.reserve(units);
    for (std::size_t i = 0; i < units; ++i) {
        const std::size_t at = i * 2;
        if (at + 1 >= 64) break;
        const auto lo = static_cast<unsigned char>(entry[at]);
        const auto hi = static_cast<unsigned char>(entry[at + 1]);
        if (hi == 0 && lo >= 0x20 && lo < 0x7F) {
            out.push_back(static_cast<char>(lo));
        } else if (hi == 0 && lo == 0) {
            break;
        } else {
            out.push_back('?');
        }
    }
    return out;
}

} // namespace

bool OleWalker::is_olecf(ByteView buf) noexcept {
    if (buf.size() < 8) return false;
    return std::memcmp(buf.data(), kMagic, 8) == 0;
}

OleWalker::Header OleWalker::parse_header(ByteView buf) noexcept {
    Header h;
    if (buf.size() < 512) return h;
    if (!is_olecf(buf)) return h;

    // Byte order marker must be FE FF (little-endian) at +28.
    if (!(static_cast<unsigned char>(buf[28]) == 0xFE &&
          static_cast<unsigned char>(buf[29]) == 0xFF)) {
        return h;
    }

    h.major_version     = rd16(buf.data() + 26);
    h.sector_shift      = rd16(buf.data() + 30);
    h.mini_sector_shift = rd16(buf.data() + 32);
    if (!(h.sector_shift == 9 || h.sector_shift == 12)) return h;
    if (h.mini_sector_shift != 6) return h;

    h.sector_size      = 1u << h.sector_shift;
    h.num_fat_sectors  = rd32(buf.data() + 44);
    h.dir_first_sector = rd32(buf.data() + 48);
    h.mini_cutoff      = rd32(buf.data() + 56);
    h.minifat_first    = rd32(buf.data() + 60);
    h.num_minifat      = rd32(buf.data() + 64);
    h.difat_first      = rd32(buf.data() + 68);
    h.num_difat        = rd32(buf.data() + 72);
    h.ok = true;
    return h;
}

namespace {

// Absolute byte offset of sector `s` (sector numbering starts after the 512-byte
// header). Returns false if the sector body would fall outside `buf`.
bool sector_offset(ByteView buf, const OleWalker::Header& h,
                   std::uint32_t s, std::size_t& off) noexcept {
    const std::uint64_t base = 512ull
        + static_cast<std::uint64_t>(s) * h.sector_size;
    if (base + h.sector_size > buf.size()) return false;
    off = static_cast<std::size_t>(base);
    return true;
}

// Read the FAT next-pointer for sector `s` by walking the DIFAT (first 109
// entries in the header) -> FAT sector -> entry. Bounds-safe; returns
// kFreeSect if unreachable.
std::uint32_t fat_next(ByteView buf, const OleWalker::Header& h,
                       std::uint32_t s) noexcept {
    const std::uint32_t per_fat = h.sector_size / 4;          // entries per FAT sector
    const std::uint32_t fat_idx = s / per_fat;                 // which FAT sector
    const std::uint32_t in_fat  = s % per_fat;                 // entry within it
    if (fat_idx >= 109) return kFreeSect;                      // DIFAT-extension not followed
    // DIFAT entry fat_idx lives in the header at +76 + 4*fat_idx.
    const std::size_t difat_at = 76 + static_cast<std::size_t>(fat_idx) * 4;
    if (difat_at + 4 > buf.size()) return kFreeSect;
    const std::uint32_t fat_sector = rd32(buf.data() + difat_at);
    if (fat_sector == kFreeSect || fat_sector == kEndOfChain) return kFreeSect;
    std::size_t fat_off = 0;
    if (!sector_offset(buf, h, fat_sector, fat_off)) return kFreeSect;
    const std::size_t entry_at = fat_off + static_cast<std::size_t>(in_fat) * 4;
    if (entry_at + 4 > buf.size()) return kFreeSect;
    return rd32(buf.data() + entry_at);
}

} // namespace

std::vector<OleWalker::DirEntry>
OleWalker::read_directory(ByteView buf, const Header& h, std::size_t max_entries) noexcept {
    std::vector<DirEntry> out;
    if (!h.ok) return out;

    const std::uint32_t per_sector = h.sector_size / 128;   // dir entries per sector
    std::uint32_t sector = h.dir_first_sector;
    std::size_t   guard  = 0;                                // cycle/extent guard

    while (sector != kEndOfChain && sector != kFreeSect && guard < 4096) {
        ++guard;
        std::size_t soff = 0;
        if (!sector_offset(buf, h, sector, soff)) break;

        for (std::uint32_t i = 0; i < per_sector; ++i) {
            const std::size_t eoff = soff + static_cast<std::size_t>(i) * 128;
            if (eoff + 128 > buf.size()) break;
            const byte* e = buf.data() + eoff;
            const std::uint8_t type = static_cast<unsigned char>(e[66]);
            if (type != 1 && type != 2 && type != 5) continue;  // skip empty/unknown

            DirEntry de;
            de.type  = type;
            de.name  = fold_name(e, 128);
            de.start = rd32(e + 116);
            de.size  = static_cast<std::uint64_t>(rd32(e + 120))
                     | (static_cast<std::uint64_t>(rd32(e + 124)) << 32);
            if (!de.name.empty()) out.push_back(std::move(de));
            if (out.size() >= max_entries) return out;
        }
        sector = fat_next(buf, h, sector);
    }
    return out;
}

bool OleWalker::has_stream(ByteView buf, const Header& h, std::string_view name) noexcept {
    const auto entries = read_directory(buf, h);
    for (const auto& e : entries) {
        if (e.name.size() == name.size() &&
            std::memcmp(e.name.data(), name.data(), name.size()) == 0) {
            return true;
        }
    }
    return false;
}

bool OleWalker::has_stream_prefix(ByteView buf, const Header& h,
                                  std::string_view prefix) noexcept {
    const auto entries = read_directory(buf, h);
    for (const auto& e : entries) {
        if (e.name.size() >= prefix.size() &&
            std::memcmp(e.name.data(), prefix.data(), prefix.size()) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace DataRecovery::plugins::shared
