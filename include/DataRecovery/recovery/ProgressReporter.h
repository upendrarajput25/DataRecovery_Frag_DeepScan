// =============================================================================
//  DataRecovery/recovery/ProgressReporter.h
//
//  Threaded progress dispatcher. Engine threads update counters via the
//  on_*() helpers (cheap, lock-protected); a single reporter thread emits a
//  ProgressInfo snapshot to the user-supplied callback at a fixed rate.
//
//  The architecture document mandates that DeepScan() force a final 100%
//  callback at scan end; force_complete() does that synchronously.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace DataRecovery {

struct ProgressInfo {
    enum class Phase : std::uint8_t {
        Detect   = 0,
        Stage1   = 1,
        Stage2   = 2,
        Finalise = 3,
    };

    Phase         phase                = Phase::Detect;
    double        percent              = 0.0;     // 0..100, computed as used/total
    std::uint64_t blocks_processed     = 0;
    std::uint64_t total_blocks         = 0;
    std::uint64_t zero_blocks          = 0;
    std::uint64_t files_complete       = 0;
    std::uint64_t files_partial        = 0;
    std::uint64_t bytes_streamed       = 0;
    double        blocks_per_second    = 0.0;     // EMA-smoothed
    double        eta_seconds          = 0.0;     // 0 if unknown
    std::string   status;
};

const char* to_string(ProgressInfo::Phase p) noexcept;

using ProgressCallback = std::function<void(const ProgressInfo&)>;

class ProgressReporter {
public:
    // hz_ defaults to 4 (one update every 250 ms). Pass 0 to suppress periodic
    // emissions (force_complete() and explicit emit_now() still fire).
    ProgressReporter(std::uint64_t total_blocks, ProgressCallback cb, int hz = 4);
    ~ProgressReporter();

    ProgressReporter(const ProgressReporter&)            = delete;
    ProgressReporter& operator=(const ProgressReporter&) = delete;

    // Start/stop the periodic worker. start() is idempotent.
    void start();
    void stop() noexcept;

    void set_phase(ProgressInfo::Phase p);
    void set_status(std::string s);

    void on_blocks_processed(std::uint64_t delta);
    void on_zero_blocks(std::uint64_t count);
    void on_file_complete(std::uint64_t bytes);
    void on_file_partial(std::uint64_t bytes);

    // Used when Stage 2 finishes assembling a file that Stage 1 had previously
    // enrolled as fragmented. Decrements files_partial, increments files_complete,
    // and adds `bytes_extra` (bytes added in Stage 2 only) to bytes_streamed.
    void promote_partial_to_complete(std::uint64_t bytes_extra);

    // Stops the worker, then synchronously emits a final snapshot with
    // percent = 100 and eta_seconds = 0. Safe to call multiple times.
    void force_complete();

    // Take an immediate snapshot and emit to the callback on the calling
    // thread. Useful from main thread when the worker is paused.
    void emit_now();

private:
    void worker_loop();
    ProgressInfo snapshot_locked() const;

    ProgressCallback cb_;
    int              hz_;
    std::uint64_t    total_;

    mutable std::mutex     mutex_;
    std::condition_variable cv_;

    std::atomic<bool> running_{false};
    std::thread       worker_;

    // Counters under mutex_:
    std::uint64_t blocks_processed_{0};
    std::uint64_t zero_blocks_{0};
    std::uint64_t files_complete_{0};
    std::uint64_t files_partial_{0};
    std::uint64_t bytes_streamed_{0};

    ProgressInfo::Phase phase_{ProgressInfo::Phase::Detect};
    std::string         status_;

    // EMA bookkeeping:
    std::chrono::steady_clock::time_point start_time_;
    std::chrono::steady_clock::time_point last_tick_time_;
    std::uint64_t                         last_tick_blocks_{0};
    double                                blocks_per_second_ema_{0.0};
};

} // namespace DataRecovery
