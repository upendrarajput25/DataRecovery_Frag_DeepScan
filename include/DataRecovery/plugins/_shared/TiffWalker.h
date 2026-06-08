// =============================================================================
//  DataRecovery/plugins/_shared/TiffWalker.h
//
//  TIFF / Exif IFD parser, shared by the plain-TIFF plugin and the camera-RAW
//  family (dng, cr2, nef, arw, sr2, pef, srw, iiq, and TIFF-variant orf/rw2).
//
//  TIFF layout:
//    [ byte order : "II"(little) or "MM"(big) ]
//    [ magic 42   : u16 in that order ]
//    [ ifd0 offset: u32 ]
//    IFD := [ u16 entry_count ][ entry_count * 12-byte entries ][ u32 next_ifd ]
//    entry := [ u16 tag ][ u16 type ][ u32 count ][ u32 value-or-offset ]
//
//  All multi-byte fields honour the file's byte order. Every accessor is
//  bounds-checked; nothing reads past buf.size().
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace DataRecovery::plugins::shared {

class TiffWalker {
public:
    enum class Endian { None, Little, Big };

    // Common Exif/TIFF tag ids.
    static constexpr std::uint16_t kTagMake          = 0x010F;
    static constexpr std::uint16_t kTagModel         = 0x0110;
    static constexpr std::uint16_t kTagStripOffsets  = 0x0111;
    static constexpr std::uint16_t kTagStripByteCnts = 0x0117;
    static constexpr std::uint16_t kTagTileOffsets   = 0x0144;
    static constexpr std::uint16_t kTagTileByteCnts  = 0x0145;
    static constexpr std::uint16_t kTagDngVersion    = 0xC612;

    struct IfdEntry {
        std::uint16_t tag          = 0;
        std::uint16_t type         = 0;
        std::uint32_t count        = 0;
        std::uint32_t value_offset = 0;   // raw 32-bit value/offset field
    };

    struct Ifd {
        bool          ok          = false;
        std::uint16_t entry_count = 0;
        std::size_t   entries_off = 0;     // byte offset of the first 12-byte entry
    };

    // "II"+42 / "MM"+42 at +0. Endian::None if neither.
    static Endian detect_endian(ByteView buf) noexcept;
    static bool   is_tiff(ByteView buf) noexcept;   // detect_endian != None

    // Offset of IFD0 (the u32 at +4). nullopt if out of bounds / not TIFF.
    static std::optional<std::uint32_t> ifd0_offset(ByteView buf, Endian e) noexcept;

    // Parse the IFD header at `ifd_off` (entry count, entries start). Bounds-safe.
    static Ifd parse_ifd(ByteView buf, std::uint32_t ifd_off, Endian e) noexcept;

    // Find an entry by tag within a parsed IFD. nullopt if absent / OOB.
    static std::optional<IfdEntry>
    find_entry(ByteView buf, const Ifd& ifd, Endian e, std::uint16_t tag) noexcept;

    // Convenience: parse IFD0 and report whether `tag` is present.
    static bool has_tag(ByteView buf, Endian e, std::uint16_t tag) noexcept;

    // ASCII string value (type 2) of a tag in IFD0, e.g. Make / Model. The view
    // points into `buf`; empty if absent / unreachable. Trailing NULs trimmed.
    static std::optional<std::string_view>
    string_tag(ByteView buf, Endian e, std::uint16_t tag) noexcept;

    // True if the IFD0 entries are in strictly ascending tag order (TIFF spec
    // requires it) — a strong structural signal that this is a real TIFF.
    static bool entries_tag_ascending(ByteView buf, const Ifd& ifd, Endian e) noexcept;

    // Predicted total file size = max(strip/tile offset + bytecount) over IFD0,
    // when those tags are reachable. nullopt if not derivable.
    static std::optional<std::uint64_t> predict_size(ByteView buf, Endian e) noexcept;
};

} // namespace DataRecovery::plugins::shared
