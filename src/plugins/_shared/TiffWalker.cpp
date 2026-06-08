// =============================================================================
//  DataRecovery/plugins/_shared/TiffWalker.cpp
// =============================================================================
#include "DataRecovery/plugins/_shared/TiffWalker.h"

#include <cstring>

namespace DataRecovery::plugins::shared {

namespace {

inline std::uint16_t rd16(const byte* p, TiffWalker::Endian e) noexcept {
    const auto a = static_cast<std::uint16_t>(static_cast<unsigned char>(p[0]));
    const auto b = static_cast<std::uint16_t>(static_cast<unsigned char>(p[1]));
    return (e == TiffWalker::Endian::Little)
        ? static_cast<std::uint16_t>(a | (b << 8))
        : static_cast<std::uint16_t>((a << 8) | b);
}

inline std::uint32_t rd32(const byte* p, TiffWalker::Endian e) noexcept {
    const std::uint32_t a = static_cast<unsigned char>(p[0]);
    const std::uint32_t b = static_cast<unsigned char>(p[1]);
    const std::uint32_t c = static_cast<unsigned char>(p[2]);
    const std::uint32_t d = static_cast<unsigned char>(p[3]);
    return (e == TiffWalker::Endian::Little)
        ? (a | (b << 8) | (c << 16) | (d << 24))
        : ((a << 24) | (b << 16) | (c << 8) | d);
}

// Size in bytes of a TIFF field type (1..12 known; 0 for unknown).
std::uint32_t type_size(std::uint16_t type) noexcept {
    switch (type) {
        case 1: case 2: case 6: case 7:           return 1;  // BYTE/ASCII/SBYTE/UNDEF
        case 3: case 8:                            return 2;  // SHORT/SSHORT
        case 4: case 9: case 11:                   return 4;  // LONG/SLONG/FLOAT
        case 5: case 10: case 12:                  return 8;  // RATIONAL/SRATIONAL/DOUBLE
        default:                                   return 0;
    }
}

} // namespace

TiffWalker::Endian TiffWalker::detect_endian(ByteView buf) noexcept {
    if (buf.size() < 4) return Endian::None;
    const auto* p = reinterpret_cast<const unsigned char*>(buf.data());
    if (p[0] == 'I' && p[1] == 'I' && p[2] == 0x2A && p[3] == 0x00) return Endian::Little;
    if (p[0] == 'M' && p[1] == 'M' && p[2] == 0x00 && p[3] == 0x2A) return Endian::Big;
    return Endian::None;
}

bool TiffWalker::is_tiff(ByteView buf) noexcept {
    return detect_endian(buf) != Endian::None;
}

std::optional<std::uint32_t> TiffWalker::ifd0_offset(ByteView buf, Endian e) noexcept {
    if (e == Endian::None || buf.size() < 8) return std::nullopt;
    return rd32(buf.data() + 4, e);
}

TiffWalker::Ifd TiffWalker::parse_ifd(ByteView buf, std::uint32_t ifd_off, Endian e) noexcept {
    Ifd out;
    if (e == Endian::None) return out;
    // Need the 2-byte entry count at ifd_off.
    if (ifd_off < 8 || static_cast<std::uint64_t>(ifd_off) + 2 > buf.size()) return out;
    const std::uint16_t n = rd16(buf.data() + ifd_off, e);
    if (n == 0 || n > 512) return out;   // sane upper bound for IFD0
    // Need all entries present: 12 bytes each after the count.
    const std::uint64_t need = static_cast<std::uint64_t>(ifd_off) + 2
                             + static_cast<std::uint64_t>(n) * 12;
    if (need > buf.size()) {
        // Entries spill past the header buffer; still report count so callers
        // can treat it as plausible, but mark entries_off as just-past-count.
        out.ok          = false;
        out.entry_count = n;
        out.entries_off = static_cast<std::size_t>(ifd_off) + 2;
        return out;
    }
    out.ok          = true;
    out.entry_count = n;
    out.entries_off = static_cast<std::size_t>(ifd_off) + 2;
    return out;
}

std::optional<TiffWalker::IfdEntry>
TiffWalker::find_entry(ByteView buf, const Ifd& ifd, Endian e, std::uint16_t tag) noexcept {
    if (!ifd.ok || e == Endian::None) return std::nullopt;
    for (std::uint16_t i = 0; i < ifd.entry_count; ++i) {
        const std::size_t off = ifd.entries_off + static_cast<std::size_t>(i) * 12;
        if (off + 12 > buf.size()) break;
        const byte* p = buf.data() + off;
        const std::uint16_t t = rd16(p, e);
        if (t == tag) {
            IfdEntry ent;
            ent.tag          = t;
            ent.type         = rd16(p + 2, e);
            ent.count        = rd32(p + 4, e);
            ent.value_offset = rd32(p + 8, e);
            return ent;
        }
    }
    return std::nullopt;
}

bool TiffWalker::has_tag(ByteView buf, Endian e, std::uint16_t tag) noexcept {
    const auto off = ifd0_offset(buf, e);
    if (!off) return false;
    const Ifd ifd = parse_ifd(buf, *off, e);
    if (!ifd.ok) return false;
    return find_entry(buf, ifd, e, tag).has_value();
}

std::optional<std::string_view>
TiffWalker::string_tag(ByteView buf, Endian e, std::uint16_t tag) noexcept {
    const auto off = ifd0_offset(buf, e);
    if (!off) return std::nullopt;
    const Ifd ifd = parse_ifd(buf, *off, e);
    if (!ifd.ok) return std::nullopt;
    const auto ent = find_entry(buf, ifd, e, tag);
    if (!ent || ent->type != 2 || ent->count == 0) return std::nullopt;

    // ASCII (type 2): if it fits in the 4-byte value field it is inline at the
    // entry's value_offset field position; otherwise value_offset is a file
    // offset. We recompute the inline position from the entry location.
    std::size_t data_off = 0;
    if (ent->count <= 4) {
        // Inline: locate this entry again to get the value-field position.
        // The value field sits at entry_off + 8.
        for (std::uint16_t i = 0; i < ifd.entry_count; ++i) {
            const std::size_t eo = ifd.entries_off + static_cast<std::size_t>(i) * 12;
            if (eo + 12 > buf.size()) break;
            if (rd16(buf.data() + eo, e) == tag) { data_off = eo + 8; break; }
        }
    } else {
        data_off = ent->value_offset;
    }
    if (data_off == 0) return std::nullopt;
    if (static_cast<std::uint64_t>(data_off) + ent->count > buf.size()) return std::nullopt;

    std::size_t len = ent->count;
    // Trim a trailing NUL (TIFF ASCII includes it).
    const char* s = reinterpret_cast<const char*>(buf.data() + data_off);
    while (len > 0 && s[len - 1] == '\0') --len;
    if (len == 0) return std::nullopt;
    return std::string_view(s, len);
}

bool TiffWalker::entries_tag_ascending(ByteView buf, const Ifd& ifd, Endian e) noexcept {
    if (!ifd.ok || e == Endian::None || ifd.entry_count < 2) return ifd.ok;
    std::uint16_t prev = 0;
    bool first = true;
    for (std::uint16_t i = 0; i < ifd.entry_count; ++i) {
        const std::size_t off = ifd.entries_off + static_cast<std::size_t>(i) * 12;
        if (off + 12 > buf.size()) break;
        const std::uint16_t t = rd16(buf.data() + off, e);
        if (!first && t < prev) return false;
        prev  = t;
        first = false;
    }
    return true;
}

std::optional<std::uint64_t> TiffWalker::predict_size(ByteView buf, Endian e) noexcept {
    const auto off = ifd0_offset(buf, e);
    if (!off) return std::nullopt;
    const Ifd ifd = parse_ifd(buf, *off, e);
    if (!ifd.ok) return std::nullopt;

    auto read_array_max_sum = [&](std::uint16_t off_tag, std::uint16_t cnt_tag)
        -> std::optional<std::uint64_t> {
        const auto offs = find_entry(buf, ifd, e, off_tag);
        const auto cnts = find_entry(buf, ifd, e, cnt_tag);
        if (!offs || !cnts || offs->count == 0 || offs->count != cnts->count)
            return std::nullopt;

        const std::uint32_t n = offs->count;
        const std::uint32_t ots = type_size(offs->type);
        const std::uint32_t cts = type_size(cnts->type);
        if (ots == 0 || cts == 0) return std::nullopt;

        auto locate = [&](const IfdEntry& ent, std::uint32_t elem_size,
                          std::size_t& base) -> bool {
            if (static_cast<std::uint64_t>(elem_size) * ent.count <= 4) {
                for (std::uint16_t i = 0; i < ifd.entry_count; ++i) {
                    const std::size_t eo = ifd.entries_off + static_cast<std::size_t>(i) * 12;
                    if (eo + 12 > buf.size()) return false;
                    if (rd16(buf.data() + eo, e) == ent.tag) { base = eo + 8; return true; }
                }
                return false;
            }
            base = ent.value_offset;
            return true;
        };

        std::size_t obase = 0, cbase = 0;
        if (!locate(*offs, ots, obase) || !locate(*cnts, cts, cbase)) return std::nullopt;

        auto rdN = [&](std::size_t at, std::uint32_t sz) -> std::optional<std::uint64_t> {
            if (static_cast<std::uint64_t>(at) + sz > buf.size()) return std::nullopt;
            if (sz == 2) return rd16(buf.data() + at, e);
            if (sz == 4) return rd32(buf.data() + at, e);
            if (sz == 1) return static_cast<std::uint64_t>(
                static_cast<unsigned char>(buf[at]));
            return std::nullopt;
        };

        std::uint64_t max_end = 0;
        for (std::uint32_t i = 0; i < n; ++i) {
            const auto o = rdN(obase + static_cast<std::size_t>(i) * ots, ots);
            const auto c = rdN(cbase + static_cast<std::size_t>(i) * cts, cts);
            if (!o || !c) return std::nullopt;
            const std::uint64_t end = *o + *c;
            if (end > max_end) max_end = end;
        }
        return max_end > 0 ? std::optional<std::uint64_t>(max_end) : std::nullopt;
    };

    if (auto s = read_array_max_sum(kTagStripOffsets, kTagStripByteCnts)) return s;
    if (auto s = read_array_max_sum(kTagTileOffsets,  kTagTileByteCnts))  return s;
    return std::nullopt;
}

} // namespace DataRecovery::plugins::shared
