// =============================================================================
//  DataRecovery/recovery/CarverStage1.h
//
//  Stage 1: continuous file recovery + zero-block elimination.
//
//  Walks the device sequentially or partitioned-parallel:
//
//   - Single-threaded mode (worker_count == 1): one outer loop b = 0..N
//   - Multi-threaded mode  (worker_count >  1): the device is split into
//     `worker_count` contiguous spans dispatched to a ThreadPool. Each
//     worker runs the same per-block loop on its assigned span; shared
//     state (BlockTracker, OutputWriter, FragmentedFilesList, LRUCache,
//     ProgressReporter) is already thread-safe from prior phases.
//
//  Per-thread scratch buffers are sector-aligned and held in thread_local
//  storage so each worker has its own staging area for raw-device reads.
//
//  Stats are accumulated through atomic counters and returned by value via
//  stats(); callers should not hold a long-lived reference.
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

namespace DataRecovery {

class CarverStage1 {
public:
    struct Config {
        std::uint32_t block_size              = 4096;
        std::uint64_t max_continuous_bytes    = 256ull * 1024 * 1024;
        bool          enable_zero_elimination = true;
        // 0 = auto (= hardware_concurrency); 1 = single-threaded; N = parallel
        std::size_t   worker_count            = 1;
    };

    struct Stats {
        std::uint64_t blocks_total                 = 0;
        std::uint64_t blocks_visited               = 0;
        std::uint64_t blocks_zero                  = 0;
        std::uint64_t blocks_already_used_skipped  = 0;
        std::uint64_t blocks_signature_hit         = 0;
        std::uint64_t files_continuous             = 0;
        std::uint64_t files_fragmented             = 0;
        std::uint64_t bytes_recovered_continuous   = 0;
        std::uint64_t bytes_streamed_fragmented    = 0;
    };

    CarverStage1(DiskReader&            disk,
                 BlockLruCache&         cache,
                 BlockTracker&          tracker,
                 FragmentedFilesList&   frag_list,
                 PluginManager&         plugin_manager,
                 OutputWriter&          output,
                 ProgressReporter&      progress,
                 Config                 cfg);

    ~CarverStage1() = default;

    CarverStage1(const CarverStage1&)            = delete;
    CarverStage1& operator=(const CarverStage1&) = delete;

    Status run();

    // Snapshot of accumulated stats - returned by value so callers don't
    // race with worker increments.
    [[nodiscard]] Stats stats() const noexcept;

private:
    // Per-span worker entry point. Same as the original single-threaded
    // body, restricted to [start_block, end_block).
    Status run_span(std::uint64_t start_block, std::uint64_t end_block);

    // Read one block_id worth of bytes through the cache. Internally uses a
    // thread_local sector-aligned scratch buffer.
    bool read_block(std::uint64_t block_id, BlockBuffer& out);

    // Try every plugin that claims a header at block_id. Caller has already
    // confirmed the block isn't used / isn't all-zero.
    Status process_signature_hits(std::uint64_t block_id, ByteView block_data);

    // Continuous-recovery attempt for a single (plugin, header) pair. May
    // also enrol the file in FragmentedFilesList if continuous recovery
    // doesn't complete.
    Status try_recover(IFilePlugin* plugin,
                       std::uint64_t header_block,
                       const DetectResult& dr,
                       ByteView header_block_data);

    DiskReader&            disk_;
    BlockLruCache&         cache_;
    BlockTracker&          tracker_;
    FragmentedFilesList&   frag_list_;
    PluginManager&         pm_;
    OutputWriter&          output_;
    ProgressReporter&      progress_;
    Config                 cfg_;

    // -------- Atomic counters (multi-threaded safe) --------
    std::atomic<std::uint64_t> a_blocks_total_{0};                   // set once at run() start
    std::atomic<std::uint64_t> a_blocks_visited_{0};
    std::atomic<std::uint64_t> a_blocks_zero_{0};
    std::atomic<std::uint64_t> a_blocks_already_used_skipped_{0};
    std::atomic<std::uint64_t> a_blocks_signature_hit_{0};
    std::atomic<std::uint64_t> a_files_continuous_{0};
    std::atomic<std::uint64_t> a_files_fragmented_{0};
    std::atomic<std::uint64_t> a_bytes_recovered_continuous_{0};
    std::atomic<std::uint64_t> a_bytes_streamed_fragmented_{0};
};

} // namespace DataRecovery
