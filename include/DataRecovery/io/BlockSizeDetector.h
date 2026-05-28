// =============================================================================
//  DataRecovery/io/BlockSizeDetector.h
//
//  Picks the block size to use for the rest of the scan. Strategy:
//
//    1. Determine `sector_size_floor` from the device geometry (typically
//       512 or 4096; image files default to 512).
//    2. Read N evenly-spaced sample regions across the device.
//    3. At every sector-aligned offset within each sample, run the plugin
//       manager's anchored signature matcher; record the absolute offsets
//       where any plugin's header signature hit.
//    4. For each candidate block size in
//          { sector_size_floor, 1024, 2048, 4096, 8192,
//            16384, 32768, 65536 }
//       (filtered to >= sector_size_floor), score = number of hits whose
//       absolute offset is a multiple of the candidate. Pick the candidate
//       with the highest score; tie-break to the largest candidate.
//    5. If no hits were found anywhere (rare for non-empty devices), fall
//       back to max(sector_size_floor, 4096).
//
//  This is a heuristic. The user can override with the --block-size CLI
//  option in Phase 5.
// =============================================================================
#pragma once

#include "DataRecovery/io/DiskReader.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Common.h"

#include <cstdint>

namespace DataRecovery {

class BlockSizeDetector {
public:
    struct Result {
        std::uint32_t block_size         = 4096;
        std::uint32_t sector_size_floor  = 512;
        std::uint64_t bytes_sampled      = 0;
        std::uint64_t header_hits        = 0;
        double        confidence         = 0.0;     // [0..1]
        bool          fell_back_to_default = false;
    };

    struct Options {
        std::size_t   sample_count   = 32;                       // evenly spaced
        std::uint64_t bytes_per_sample = 1ull * 1024 * 1024;     // 1 MiB each
        // Total budget upper bound; if smaller than count*bytes, the latter shrinks.
        std::uint64_t max_total_bytes = 128ull * 1024 * 1024;    // 128 MiB
        // Stop early once we have at least this many strong-anchor hits.
        std::uint64_t target_hit_count = 50;
    };

    static Result detect(DiskReader&         disk,
                         const PluginManager& pm,
                         const Options&       opt = {});
};

} // namespace DataRecovery
