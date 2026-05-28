// =============================================================================
//  DataRecovery/recovery/ProgressReporter.cpp
// =============================================================================
#include "DataRecovery/recovery/ProgressReporter.h"

#include <algorithm>

namespace DataRecovery {

const char* to_string(ProgressInfo::Phase p) noexcept {
    switch (p) {
        case ProgressInfo::Phase::Detect:   return "Detect";
        case ProgressInfo::Phase::Stage1:   return "Stage1";
        case ProgressInfo::Phase::Stage2:   return "Stage2";
        case ProgressInfo::Phase::Finalise: return "Finalise";
    }
    return "?";
}

// -----------------------------------------------------------------------------
//  Construction / destruction
// -----------------------------------------------------------------------------
ProgressReporter::ProgressReporter(std::uint64_t total_blocks,
                                   ProgressCallback cb,
                                   int hz)
    : cb_(std::move(cb)),
      hz_(hz),
      total_(total_blocks),
      start_time_(std::chrono::steady_clock::now()),
      last_tick_time_(start_time_) {}

ProgressReporter::~ProgressReporter() {
    stop();
}

// -----------------------------------------------------------------------------
//  start / stop
// -----------------------------------------------------------------------------
void ProgressReporter::start() {
    if (hz_ <= 0) return;                        // periodic mode disabled
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true,
                                          std::memory_order_acq_rel)) {
        return;                                  // already running
    }
    {
        std::lock_guard<std::mutex> lk(mutex_);
        start_time_       = std::chrono::steady_clock::now();
        last_tick_time_   = start_time_;
        last_tick_blocks_ = blocks_processed_;
    }
    worker_ = std::thread(&ProgressReporter::worker_loop, this);
}

void ProgressReporter::stop() noexcept {
    if (!running_.exchange(false, std::memory_order_acq_rel)) return;
    cv_.notify_all();
    if (worker_.joinable()) {
        try { worker_.join(); } catch (...) {}
    }
}

// -----------------------------------------------------------------------------
//  Mutators
// -----------------------------------------------------------------------------
void ProgressReporter::set_phase(ProgressInfo::Phase p) {
    std::lock_guard<std::mutex> lk(mutex_);
    phase_ = p;
}

void ProgressReporter::set_status(std::string s) {
    std::lock_guard<std::mutex> lk(mutex_);
    status_ = std::move(s);
}

void ProgressReporter::on_blocks_processed(std::uint64_t delta) {
    if (delta == 0) return;
    std::lock_guard<std::mutex> lk(mutex_);
    blocks_processed_ += delta;
    if (blocks_processed_ > total_) blocks_processed_ = total_;
}

void ProgressReporter::on_zero_blocks(std::uint64_t count) {
    if (count == 0) return;
    std::lock_guard<std::mutex> lk(mutex_);
    zero_blocks_ += count;
}

void ProgressReporter::on_file_complete(std::uint64_t bytes) {
    std::lock_guard<std::mutex> lk(mutex_);
    ++files_complete_;
    bytes_streamed_ += bytes;
}

void ProgressReporter::on_file_partial(std::uint64_t bytes) {
    std::lock_guard<std::mutex> lk(mutex_);
    ++files_partial_;
    bytes_streamed_ += bytes;
}

void ProgressReporter::promote_partial_to_complete(std::uint64_t bytes_extra) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (files_partial_ > 0) --files_partial_;
    ++files_complete_;
    bytes_streamed_ += bytes_extra;
}

// -----------------------------------------------------------------------------
//  Snapshot + callback
// -----------------------------------------------------------------------------
ProgressInfo ProgressReporter::snapshot_locked() const {
    ProgressInfo info;
    info.phase             = phase_;
    info.total_blocks      = total_;
    info.blocks_processed  = blocks_processed_;
    info.zero_blocks       = zero_blocks_;
    info.files_complete    = files_complete_;
    info.files_partial     = files_partial_;
    info.bytes_streamed    = bytes_streamed_;
    info.blocks_per_second = blocks_per_second_ema_;
    info.status            = status_;

    info.percent = (total_ == 0) ? 0.0
        : (100.0 * static_cast<double>(blocks_processed_) /
                   static_cast<double>(total_));
    if (info.percent > 100.0) info.percent = 100.0;

    if (blocks_per_second_ema_ > 0.0 && blocks_processed_ < total_) {
        const double remaining =
            static_cast<double>(total_ - blocks_processed_);
        info.eta_seconds = remaining / blocks_per_second_ema_;
    } else {
        info.eta_seconds = 0.0;
    }
    return info;
}

void ProgressReporter::emit_now() {
    ProgressInfo info;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        info = snapshot_locked();
    }
    if (cb_) cb_(info);
}

// -----------------------------------------------------------------------------
//  Worker loop
// -----------------------------------------------------------------------------
void ProgressReporter::worker_loop() {
    using namespace std::chrono;
    const auto interval = milliseconds(std::max(1, 1000 / std::max(1, hz_)));

    auto next_tick = steady_clock::now() + interval;

    while (running_.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> lk(mutex_);
        cv_.wait_until(lk, next_tick, [this] {
            return !running_.load(std::memory_order_acquire);
        });
        if (!running_.load(std::memory_order_acquire)) break;

        const auto now = steady_clock::now();
        const auto elapsed_ms =
            duration_cast<milliseconds>(now - last_tick_time_).count();
        if (elapsed_ms > 0) {
            const std::uint64_t delta = blocks_processed_ - last_tick_blocks_;
            const double bps_inst = static_cast<double>(delta) * 1000.0
                                  / static_cast<double>(elapsed_ms);
            // EMA with α = 0.30
            blocks_per_second_ema_ =
                0.30 * bps_inst + 0.70 * blocks_per_second_ema_;
            last_tick_time_   = now;
            last_tick_blocks_ = blocks_processed_;
        }

        ProgressInfo info = snapshot_locked();
        lk.unlock();

        if (cb_) cb_(info);

        next_tick += interval;
        const auto current = steady_clock::now();
        if (next_tick < current) next_tick = current + interval;  // catch up
    }
}

// -----------------------------------------------------------------------------
//  force_complete
// -----------------------------------------------------------------------------
void ProgressReporter::force_complete() {
    stop();   // ensure no concurrent emission

    ProgressInfo info;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        blocks_processed_ = total_;
        info              = snapshot_locked();
        info.percent      = 100.0;
        info.eta_seconds  = 0.0;
        if (info.status.empty()) info.status = "Complete";
    }
    if (cb_) cb_(info);
}

} // namespace DataRecovery
