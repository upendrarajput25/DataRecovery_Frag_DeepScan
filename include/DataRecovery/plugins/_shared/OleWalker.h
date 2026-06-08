// =============================================================================
//  DataRecovery/plugins/_shared/OleWalker.h
//
//  OLE2 / CFBF (Compound File Binary Format) parser, shared by the legacy
//  Office plugins (doc/xls/ppt), Outlook msg, Publisher, Visio, Works, and the
//  existing msi plugin. Container magic at +0:  D0 CF 11 E0 A1 B1 1A E1.
//
//  Header (512 bytes, all little-endian) fields we use:
//    +0   8  signature
//    +24  2  minor version
//    +26  2  major version (3 => 512-byte sectors, 4 => 4096)
//    +28  2  byte order (FE FF = little-endian)
//    +30  2  sector shift (9 => 512, 12 => 4096)
//    +32  2  mini sector shift (6 => 64)
//    +44  4  number of FAT sectors
//    +48  4  first directory sector
//    +56  4  mini-stream cutoff size (usually 4096)
//    +60  4  first mini-FAT sector
//    +64  4  number of mini-FAT sectors
//    +68  4  first DIFAT sector
//    +72  4  number of DIFAT sectors
//    +76  436 first 109 DIFAT entries (u32 each)
//
//  Directory entries are 128 bytes; the name is UTF-16LE (up to 32 code units),
//  with a u16 name length (in bytes, including the terminating NUL) at +64.
//  Object type at +66: 0=empty, 1=storage, 2=stream, 5=root.
//
//  Every accessor is bounds-checked against the supplied buffer; nothing reads
//  past buf.size(). On a partial header buffer (only the first sector present)
//  the directory walk simply yields whatever entries are reachable.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace DataRecovery::plugins::shared {

class OleWalker {
public:
    static bool is_olecf(ByteView buf) noexcept;   // 8-byte magic at +0

    struct Header {
        bool          ok                 = false;
        std::uint16_t major_version      = 0;
        std::uint16_t sector_shift       = 0;   // 9 or 12
        std::uint16_t mini_sector_shift  = 0;   // usually 6
        std::uint32_t sector_size        = 0;   // 1 << sector_shift
        std::uint32_t num_fat_sectors    = 0;
        std::uint32_t dir_first_sector   = 0;
        std::uint32_t mini_cutoff        = 0;
        std::uint32_t minifat_first      = 0;
        std::uint32_t num_minifat        = 0;
        std::uint32_t difat_first        = 0;
        std::uint32_t num_difat          = 0;
    };

    // Parse + sanity-check the 512-byte header. ok=false on bad magic / absurd
    // shift values / byte order.
    static Header parse_header(ByteView buf) noexcept;

    struct DirEntry {
        std::string   name;          // ASCII-folded copy of the UTF-16LE name
        std::uint8_t  type   = 0;    // 1=storage 2=stream 5=root
        std::uint32_t start  = 0;    // starting sector of the stream
        std::uint64_t size   = 0;    // stream size in bytes
    };

    // Read directory entries reachable within `buf`, following the directory
    // sector chain through the FAT for as long as both stay inside the buffer.
    // Best-effort: returns whatever is reachable (may be empty on a partial
    // header block). At most `max_entries` are returned.
    static std::vector<DirEntry>
    read_directory(ByteView buf, const Header& h, std::size_t max_entries = 256) noexcept;

    // True if a directory entry whose (ASCII-folded) name equals `name` exists.
    // Convenience wrapper over read_directory.
    static bool has_stream(ByteView buf, const Header& h, std::string_view name) noexcept;

    // True if any directory entry name starts with `prefix` (e.g. "__substg1.0_"
    // for Outlook .msg). Convenience wrapper.
    static bool has_stream_prefix(ByteView buf, const Header& h,
                                  std::string_view prefix) noexcept;
};

} // namespace DataRecovery::plugins::shared
