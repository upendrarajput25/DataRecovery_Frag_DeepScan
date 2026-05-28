// =============================================================================
//  DataRecovery/plugins/_shared/ZipWalker.h
//
//  Tiny ZIP-format helper shared by docx / xlsx / pptx / zip plugins.
//
//  ZIP layout primer (only the bits we need):
//    - Local File Header (LFH) magic     = 50 4B 03 04   ("PK\x03\x04")
//    - Central Directory entry magic     = 50 4B 01 02   ("PK\x01\x02")
//    - End of Central Directory (EOCD)   = 50 4B 05 06   ("PK\x05\x06")
//
//  LFH layout (little-endian, after the 4-byte signature):
//    u16 version_needed
//    u16 flags
//    u16 compression
//    u16 mtime
//    u16 mdate
//    u32 crc32
//    u32 compressed_size
//    u32 uncompressed_size
//    u16 fname_len
//    u16 extra_len
//    u8  fname[fname_len]
//    u8  extra[extra_len]
//    u8  data[compressed_size]   (or ZIP64 / streamed forms)
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace DataRecovery::plugins::shared {

class ZipWalker {
public:
    // Magic-only checks.
    static bool is_lfh(ByteView buf) noexcept;       // PK\x03\x04 at +0
    static bool is_central(ByteView buf) noexcept;   // PK\x01\x02 at +0
    static bool is_eocd(ByteView buf) noexcept;      // PK\x05\x06 at +0

    // Parsed local file header. fname is a non-owning view into the input.
    struct LfhInfo {
        bool             ok                  = false;
        std::uint16_t    version_needed      = 0;
        std::uint16_t    flags               = 0;
        std::uint16_t    compression         = 0;
        std::uint32_t    crc32               = 0;
        std::uint32_t    compressed_size     = 0;
        std::uint32_t    uncompressed_size   = 0;
        std::uint16_t    fname_len           = 0;
        std::uint16_t    extra_len           = 0;
        std::string_view fname;                       // points into the source buffer
        std::size_t      header_bytes        = 0;     // 30 + fname_len + extra_len
    };

    // Try to parse one LFH at the start of `buf`. Returns a struct whose
    // `ok` field is true on success. The returned `fname` is a view into
    // `buf`; the caller must keep `buf` alive while using it.
    static LfhInfo parse_lfh(ByteView buf) noexcept;

    // Returns true if any LFH whose filename starts with `prefix` is found
    // in `buf`. Used by docx/xlsx/pptx to detect the OOXML content path
    // ("word/", "xl/", "ppt/").
    static bool any_lfh_with_path_prefix(ByteView buf,
                                         std::string_view prefix) noexcept;

    // Predicted total ZIP size if EOCD is reachable in `buf`. Returns 0 if
    // no EOCD found. EOCD fields needed: total bytes between EOCD and end
    // of file = 22 + comment_len.
    static std::uint64_t predict_size_via_eocd(ByteView buf) noexcept;
};

} // namespace DataRecovery::plugins::shared
