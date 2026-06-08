// =============================================================================
//  DataRecovery/plugins/_shared/IsoBmffWalker.h
//
//  ISO Base Media File Format atom-box parser, shared by mp4 / mov plugins.
//
//  Atom layout:
//    [ size : u32_be ][ fourcc : 4 ][ payload ]
//      - size == 1 : the next 8 bytes are a 64-bit big-endian size; payload
//                    follows
//      - size == 0 : extends to EOF (top-level atoms only)
//      - else      : size includes the 8-byte header
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <string_view>

namespace DataRecovery::plugins::shared {

class IsoBmffWalker {
public:
    struct AtomHeader {
        bool             ok            = false;
        std::uint64_t    size          = 0;     // 0 means "to EOF"
        std::string_view fourcc;                 // 4 chars
        std::size_t      header_len    = 0;     // 8 (normal) or 16 (size==1)
    };

    static AtomHeader parse_at(ByteView buf, std::size_t offset = 0) noexcept;

    // Magic-only: 'ftyp' fourcc at offset 4 (the major-brand atom).
    static bool has_ftyp_at_offset_4(ByteView buf) noexcept;

    // The major brand 4CC at +8 (only valid when 'ftyp' is at +4). Returns an
    // empty view if the buffer is too short or 'ftyp' is not present.
    static std::string_view major_brand(ByteView buf) noexcept;

    // True if `brand` (4 chars) matches the major brand at +8 OR appears in the
    // compatible-brands list (from +16 to the end of the ftyp box). Bounds-safe.
    static bool has_brand(ByteView buf, std::string_view brand) noexcept;

    // Walk top-level boxes from the start of `buf` and return the first box
    // whose fourcc equals `fourcc`. ok=false if not found within the buffer.
    static AtomHeader find_top_level(ByteView buf, std::string_view fourcc) noexcept;

    // JPEG-2000 family signature box at +0: size=12, type 'jP  ', body 0D 0A 87 0A.
    static bool is_jp2_signature(ByteView buf) noexcept;

    // Returns true for a small whitelist of known top-level atom types
    // (ftyp, moov, mdat, free, skip, wide, udta, meta, mvex, moof, mfra,
    //  sidx, ssix, styp, pdin, uuid, and the JPEG-2000 boxes jP, jp2h, jp2c).
    static bool is_known_top_level(std::string_view fourcc) noexcept;

    // Are all 4 bytes printable ASCII (a-z, A-Z, 0-9, '_', '-', '.', ' ')?
    static bool is_printable_4cc(const byte* p) noexcept;
};

} // namespace DataRecovery::plugins::shared
