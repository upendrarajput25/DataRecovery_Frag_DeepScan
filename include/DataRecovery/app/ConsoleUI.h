// =============================================================================
//  DataRecovery/app/ConsoleUI.h
//
//  Progress UI for the deep-scan engine. Renders a single-line, in-place
//  progress bar (with `\r`) on stdout. The architecture-mandated fields -
//  ETA, percent, files-recovered count - are all shown.
//
//  Intended use:
//      ConsoleUI ui({.use_color=true, .quiet=false});
//      ui.print_banner(opts);
//      auto result = engine.DeepScan(opts, [&](const ProgressInfo& p){ ui.render(p); });
//      ui.finish_progress();
//      ui.print_summary(result);
// =============================================================================
#pragma once

#include "DataRecovery/core/DeepScanEngine.h"
#include "DataRecovery/recovery/ProgressReporter.h"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <ostream>
#include <string>

namespace DataRecovery::app {

class ConsoleUI {
public:
    struct Options {
        bool          use_color    = true;
        bool          quiet        = false;     // suppress periodic progress lines
        std::size_t   bar_width    = 32;        // characters in [###----] section
    };

    explicit ConsoleUI(Options opt = {});

    // Called before DeepScan() so the user sees what's about to happen.
    void print_banner(const DeepScanOptions& opts);

    // Periodic in-place update. Thread-safe; safe to call from the
    // ProgressReporter callback (which fires on a dedicated thread).
    void render(const ProgressInfo& info);

    // Caps the progress line off with a newline so subsequent stdout writes
    // start cleanly. Idempotent.
    void finish_progress();

    // Multi-line summary printed once after DeepScan() returns.
    void print_summary(const DeepScanResult& res);

    // Prints to stderr, with optional red colouring.
    void print_error(const std::string& msg);

private:
    static std::string format_eta(double seconds);
    static std::string format_rate(double blocks_per_second, std::uint32_t block_size);
    static std::string format_bytes(std::uint64_t bytes);
    static std::string format_duration(std::chrono::milliseconds ms);

    void enable_vt_processing();          // Windows ANSI passthrough
    void write_progress_locked(const std::string& payload);

    Options             opt_;
    std::mutex          mutex_;
    std::size_t         last_line_len_   = 0;
    bool                progress_active_ = false;
    bool                vt_enabled_      = false;
    std::uint32_t       block_size_hint_ = 0;     // captured from print_banner
};

} // namespace DataRecovery::app
