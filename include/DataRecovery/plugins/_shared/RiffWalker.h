// =============================================================================
//  DataRecovery/plugins/_shared/RiffWalker.h
//
//  RIFF format primer (used by webp / avi / wav):
//    [ "RIFF" : 4 ][ size : u32_le ][ form_type : 4 ][ chunks... ]
//        - total_file_size = size + 8 (size doesn't include "RIFF" + size field)
//
//  Each chunk:
//    [ fourcc : 4 ][ size : u32_le ][ payload ][ pad-to-even ]
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <string_view>

namespace DataRecovery::plugins::shared {

class RiffWalker {
public:
    static bool is_riff(ByteView buf) noexcept;        // "RIFF" at +0

    struct Header {
        bool             ok        = false;
        std::uint32_t    riff_size = 0;                // value at offset +4
        std::uint64_t    total_file_size = 0;          // riff_size + 8
        std::string_view form_type;                    // 4 chars at +8 (view into buf)
    };

    static Header parse_header(ByteView buf) noexcept;

    // Convenience: is the form_type exactly `expected` (e.g. "WEBP", "AVI ", "WAVE")?
    static bool is_form(ByteView buf, std::string_view expected) noexcept;

    // Walk one chunk header at a fixed offset. Returns ok=false if there
    // aren't enough bytes for the 8-byte chunk header.
    struct Chunk {
        bool             ok        = false;
        std::string_view fourcc;        // 4 chars
        std::uint32_t    size      = 0;
        std::size_t      payload_offset = 0;     // absolute offset within buf
    };
    static Chunk parse_chunk_at(ByteView buf, std::size_t offset) noexcept;
};

} // namespace DataRecovery::plugins::shared
