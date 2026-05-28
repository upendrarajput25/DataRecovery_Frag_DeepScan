// =============================================================================
//  DataRecovery/recovery/FragmentAssemblerStage2.h
//
//  Stage 2: bi-directional proximity search for fragmented files.
//
//  Inputs : the FragmentedFilesList that Stage 1 populated, the BlockTracker
//           snapshot of UNUSED disk space (sorted ascending), and the per-
//           file parser+context held inside each FragmentedFile.
//
//  For each fragmented file F (one task per file, parallelised via the
//  ThreadPool):
//
//    delta = initial_delta_blocks       // 1 block by default
//    while not parser.is_complete(ctx):
//        upward_band   = unused_ranges ∩ [F.first - delta, F.first)
//        downward_band = unused_ranges ∩ [F.tail,         F.tail + delta)
//        for each candidate in interleave(nearest first):
//            block = read(candidate)
//            if zero(block) : continue
//            v = parser.validate_fragment(ctx, block, candidate)
//            if v == ACCEPT:
//                append, mark USED, restart proximity scan, reconsider stash
//            elif v == MAYBE: stash for later reconsideration
//        if no ACCEPT this round:
//            if delta < disk_size: delta *= 2
//            else                : save partial, give up
//
//  Multi-threaded: each FragmentedFile is owned by one task. All shared
//  state (BlockTracker, LRUCache, OutputWriter, ProgressReporter, Disk-
//  Reader, FragmentedFilesList) is already thread-safe.
// =============================================================================
#pragma once

#include "DataRecovery/io/DiskReader.h"
#include "DataRecovery/io/LRUCache.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/recovery/BlockTracker.h"
#include "DataRecovery/recovery/FragmentedFilesList.h"
#include "DataRecovery/recovery/OutputWriter.h"
#include "DataRecovery/recovery/ProgressReporter.h"
#include "DataRecovery/utils/Common.h"

#include <atomic>
#include <cstdint>
#include <mutex>

namespace DataRecovery {

class FragmentAssemblerStage2 {
public:
    struct Config {
        std::uint32_t block_size            = 4096;
        std::uint64_t initial_delta_blocks  = 1;          // search radius starts here
        std::uint64_t max_delta_blocks      = 0;          // 0 = clamped to disk size
        std::size_t   max_maybe_stash       = 16384;     // entries per file (~64 MB)
        std::size_t   worker_count          = 0;          // 0 = hardware_concurrency
        // Per-file safety cap on total candidate reads (prevents pathological
        // cases on extremely large UNUSED spaces with no real fragments).
        std::uint64_t max_reads_per_file    = 1ull << 20; // 1 M reads
    };

    struct Stats {
        std::uint64_t files_processed       = 0;
        std::uint64_t files_completed       = 0;
        std::uint64_t files_partial         = 0;
        std::uint64_t fragments_accepted    = 0;
        std::uint64_t fragments_maybe       = 0;
        std::uint64_t fragments_rejected    = 0;
        std::uint64_t bytes_recovered       = 0;
        std::uint64_t blocks_examined       = 0;
        std::uint64_t blocks_zero_skipped   = 0;
    };

    FragmentAssemblerStage2(DiskReader&            disk,
                            BlockLruCache&         cache,
                            BlockTracker&          tracker,
                            FragmentedFilesList&   frag_list,
                            PluginManager&         plugin_manager,
                            OutputWriter&          output,
                            ProgressReporter&      progress,
                            Config                 cfg);

    ~FragmentAssemblerStage2();

    FragmentAssemblerStage2(const FragmentAssemblerStage2&)            = delete;
    FragmentAssemblerStage2& operator=(const FragmentAssemblerStage2&) = delete;

    Status run();

    [[nodiscard]] const Stats& stats() const noexcept { return stats_; }

private:
    // Single-file worker. Runs on a ThreadPool worker.
    void process_file(FragmentedFile* f);

    // Cache-backed read. The loader uses a thread-local sector-aligned scratch.
    bool read_block(std::uint64_t block_id, BlockBuffer& out);

    // Build the candidate list for one round: upward and downward bands of
    // the UNUSED space, interleaved by distance from the current tail.
    std::vector<std::uint64_t>
    build_candidates(std::uint64_t anchor_first_block,
                     std::uint64_t tail_block_exclusive,
                     std::uint64_t delta_blocks,
                     const std::vector<BlockRange>& unused) const;

    // After an ACCEPT, replay every stashed MAYBE through the parser - some
    // may now be acceptable in the updated context.
    bool reconsider_stash(FragmentedFile* f);

    void increment_stats_accept(std::uint64_t bytes);
    void increment_stats_maybe();
    void increment_stats_reject();
    void increment_blocks_examined();
    void increment_blocks_zero();

    DiskReader&            disk_;
    BlockLruCache&         cache_;
    BlockTracker&          tracker_;
    FragmentedFilesList&   frag_list_;
    PluginManager&         pm_;
    OutputWriter&          output_;
    ProgressReporter&      progress_;
    Config                 cfg_;

    Stats                  stats_{};
    mutable std::mutex     stats_mutex_;
};

} // namespace DataRecovery
