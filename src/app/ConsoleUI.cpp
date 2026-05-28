// =============================================================================
//  DataRecovery/app/ConsoleUI.cpp
// =============================================================================
#include "DataRecovery/app/ConsoleUI.h"

#include <Windows.h>

#include <cstdio>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace DataRecovery::app {

// -----------------------------------------------------------------------------
//  ANSI helpers
// -----------------------------------------------------------------------------
namespace {

constexpr const char* kReset   = "\x1B[0m";
constexpr const char* kCyan    = "\x1B[36m";
constexpr const char* kGreen   = "\x1B[32m";
constexpr const char* kYellow  = "\x1B[33m";
constexpr const char* kRed     = "\x1B[31m";
constexpr const char* kBold    = "\x1B[1m";

const char* phase_name(ProgressInfo::Phase p) noexcept {
    switch (p) {
        case ProgressInfo::Phase::Detect:   return "Detect  ";
        case ProgressInfo::Phase::Stage1:   return "Stage 1 ";
        case ProgressInfo::Phase::Stage2:   return "Stage 2 ";
        case ProgressInfo::Phase::Finalise: return "Finalise";
    }
    return "?       ";
}

std::string make_bar(double pct, std::size_t width, bool color) {
    if (width < 4) width = 4;
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    const std::size_t fill = static_cast<std::size_t>((pct / 100.0) * static_cast<double>(width));
    std::string out;
    out.reserve(width + 8);
    out.push_back('[');
    if (color) out += kGreen;
    for (std::size_t i = 0; i < fill; ++i) out.push_back('#');
    if (color) out += kReset;
    for (std::size_t i = fill; i < width; ++i) out.push_back('-');
    out.push_back(']');
    return out;
}

} // namespace

// -----------------------------------------------------------------------------
//  ctor
// -----------------------------------------------------------------------------
ConsoleUI::ConsoleUI(Options opt) : opt_(opt) {
    enable_vt_processing();
    // If VT failed and color was requested, silently downgrade.
    if (opt_.use_color && !vt_enabled_) {
        opt_.use_color = false;
    }
}

void ConsoleUI::enable_vt_processing() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h == INVALID_HANDLE_VALUE || !h) return;
    DWORD mode = 0;
    if (!GetConsoleMode(h, &mode)) return;
    if (SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING
                              | ENABLE_PROCESSED_OUTPUT)) {
        vt_enabled_ = true;
    }
}

// -----------------------------------------------------------------------------
//  banner
// -----------------------------------------------------------------------------
void ConsoleUI::print_banner(const DeepScanOptions& opts) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (opts.block_size.has_value()) block_size_hint_ = *opts.block_size;

    std::cout << "DataRecoveryDeepScan\n"
              << "  input        : " << opts.input_path.string() << "\n"
              << "  output       : " << opts.output_dir.string() << "\n"
              << "  log dir      : " << opts.log_dir.string() << "\n"
              << "  block size   : " << (opts.block_size
                                            ? std::to_string(*opts.block_size) + " (override)"
                                            : std::string("auto-detect"))
              << "\n"
              << "  cache budget : " << (opts.cache_capacity_bytes / (1024u * 1024u)) << " MB\n"
              << "  workers      : " << (opts.worker_threads == 0
                                            ? std::string("auto")
                                            : std::to_string(opts.worker_threads))
              << "\n"
              << "  stages       : "
              << (opts.enable_stage1 ? "1" : "-")
              << (opts.enable_stage2 ? "2" : "-")
              << "\n\n";
    std::cout.flush();
}

// -----------------------------------------------------------------------------
//  render - the per-tick callback
// -----------------------------------------------------------------------------
void ConsoleUI::render(const ProgressInfo& info) {
    if (opt_.quiet) return;

    std::ostringstream oss;
    oss << phase_name(info.phase) << " "
        << make_bar(info.percent, opt_.bar_width, opt_.use_color) << " "
        << std::fixed << std::setprecision(1) << std::setw(5) << info.percent << "% "
        << "| files " << info.files_complete;
    if (info.files_partial > 0) {
        oss << " (+" << info.files_partial << " partial)";
    }
    oss << " | ";
    if (info.zero_blocks > 0) oss << "zero " << info.zero_blocks << " | ";

    oss << format_rate(info.blocks_per_second, block_size_hint_) << " | "
        << "ETA " << format_eta(info.eta_seconds);

    if (!info.status.empty()) {
        oss << " | " << info.status;
    }

    std::lock_guard<std::mutex> lk(mutex_);
    write_progress_locked(oss.str());
}

void ConsoleUI::write_progress_locked(const std::string& payload) {
    progress_active_ = true;
    // Pad with spaces to overwrite the tail of the previous line (which
    // might have been longer).
    std::string out;
    out.reserve(payload.size() + last_line_len_ + 4);
    out.push_back('\r');
    out += payload;
    if (last_line_len_ > payload.size()) {
        out.append(last_line_len_ - payload.size(), ' ');
    }
    last_line_len_ = payload.size();
    std::fwrite(out.data(), 1, out.size(), stdout);
    std::fflush(stdout);
}

void ConsoleUI::finish_progress() {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!progress_active_) return;
    std::fputc('\n', stdout);
    std::fflush(stdout);
    progress_active_ = false;
    last_line_len_   = 0;
}

// -----------------------------------------------------------------------------
//  summary
// -----------------------------------------------------------------------------
void ConsoleUI::print_summary(const DeepScanResult& res) {
    std::lock_guard<std::mutex> lk(mutex_);

    const char* head_color = opt_.use_color ? kBold : "";
    const char* reset      = opt_.use_color ? kReset : "";
    const char* ok_color   = opt_.use_color ? kGreen : "";
    const char* warn_color = opt_.use_color ? kYellow : "";
    const char* err_color  = opt_.use_color ? kRed : "";

    std::cout << "\n" << head_color << "=== DeepScan summary ===" << reset << "\n";
    std::cout << "  status            : ";
    if (res.status == Status::Ok) std::cout << ok_color << "Ok" << reset;
    else                          std::cout << err_color << to_string(res.status) << reset;
    std::cout << "\n";
    std::cout << "  block size used   : " << res.block_size_used << "\n";
    std::cout << "  total blocks      : " << res.total_blocks << "\n";
    std::cout << "  elapsed           : " << format_duration(res.elapsed) << "\n";

    std::cout << "\n  Stage 1\n";
    std::cout << "    blocks visited       : " << res.stage1.blocks_visited << "\n";
    std::cout << "    zero blocks          : " << res.stage1.blocks_zero << "\n";
    std::cout << "    already-used skipped : " << res.stage1.blocks_already_used_skipped << "\n";
    std::cout << "    signature hits       : " << res.stage1.blocks_signature_hit << "\n";
    std::cout << "    files continuous     : " << ok_color << res.stage1.files_continuous << reset << "\n";
    std::cout << "    files fragmented     : " << warn_color << res.stage1.files_fragmented << reset << "\n";
    std::cout << "    bytes (continuous)   : " << format_bytes(res.stage1.bytes_recovered_continuous) << "\n";
    std::cout << "    bytes (fragmented)   : " << format_bytes(res.stage1.bytes_streamed_fragmented) << "\n";

    std::cout << "\n  Stage 2\n";
    std::cout << "    files processed      : " << res.stage2.files_processed << "\n";
    std::cout << "    files completed      : " << ok_color << res.stage2.files_completed << reset << "\n";
    std::cout << "    files partial        : " << warn_color << res.stage2.files_partial << reset << "\n";
    std::cout << "    fragments accepted   : " << res.stage2.fragments_accepted << "\n";
    std::cout << "    fragments maybe      : " << res.stage2.fragments_maybe << "\n";
    std::cout << "    fragments rejected   : " << res.stage2.fragments_rejected << "\n";
    std::cout << "    blocks examined      : " << res.stage2.blocks_examined << "\n";
    std::cout << "    bytes recovered      : " << format_bytes(res.stage2.bytes_recovered) << "\n";

    std::cout << "\n  TOTALS\n";
    std::cout << "    files complete   : " << ok_color   << res.files_complete  << reset << "\n";
    std::cout << "    files partial    : " << warn_color << res.files_partial   << reset << "\n";
    std::cout << "    bytes recovered  : " << ok_color   << format_bytes(res.bytes_recovered) << reset << "\n";
    std::cout.flush();
}

// -----------------------------------------------------------------------------
//  print_error
// -----------------------------------------------------------------------------
void ConsoleUI::print_error(const std::string& msg) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (progress_active_) {
        std::fputc('\n', stdout);
        progress_active_ = false;
        last_line_len_   = 0;
    }
    if (opt_.use_color) std::cerr << kRed << "error: " << kReset << msg << "\n";
    else                std::cerr << "error: " << msg << "\n";
    std::cerr.flush();
}

// -----------------------------------------------------------------------------
//  formatting helpers
// -----------------------------------------------------------------------------
std::string ConsoleUI::format_eta(double seconds) {
    if (seconds < 0 || seconds > 99 * 3600.0) return "  --:--";
    if (seconds < 1.0) return "  00:00";
    const long long s = static_cast<long long>(seconds + 0.5);
    const long long h = s / 3600;
    const long long m = (s % 3600) / 60;
    const long long sec = s % 60;
    char buf[32];
    if (h > 0) {
        std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld", h, m, sec);
    } else {
        std::snprintf(buf, sizeof(buf), "  %02lld:%02lld", m, sec);
    }
    return std::string(buf);
}

std::string ConsoleUI::format_rate(double blocks_per_second, std::uint32_t block_size) {
    if (blocks_per_second <= 0.0) return "  0.0  B/s";
    if (block_size == 0) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%6.1f blk/s", blocks_per_second);
        return std::string(buf);
    }
    const double bytes_per_sec = blocks_per_second * static_cast<double>(block_size);
    const char* unit = "B/s";
    double v = bytes_per_sec;
    if (v >= 1024.0)        { v /= 1024.0; unit = "KB/s"; }
    if (v >= 1024.0)        { v /= 1024.0; unit = "MB/s"; }
    if (v >= 1024.0)        { v /= 1024.0; unit = "GB/s"; }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%6.1f %s", v, unit);
    return std::string(buf);
}

std::string ConsoleUI::format_bytes(std::uint64_t bytes) {
    double v = static_cast<double>(bytes);
    const char* unit = "B";
    if (v >= 1024.0) { v /= 1024.0; unit = "KB"; }
    if (v >= 1024.0) { v /= 1024.0; unit = "MB"; }
    if (v >= 1024.0) { v /= 1024.0; unit = "GB"; }
    if (v >= 1024.0) { v /= 1024.0; unit = "TB"; }
    char buf[32];
    if (v < 10.0)  std::snprintf(buf, sizeof(buf), "%.2f %s", v, unit);
    else           std::snprintf(buf, sizeof(buf), "%.1f %s", v, unit);
    return std::string(buf);
}

std::string ConsoleUI::format_duration(std::chrono::milliseconds ms) {
    const long long total_s  = ms.count() / 1000;
    const long long h        = total_s / 3600;
    const long long m        = (total_s % 3600) / 60;
    const long long s        = total_s % 60;
    const long long fraction = ms.count() % 1000;
    char buf[64];
    if (h > 0) {
        std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld.%03lld", h, m, s, fraction);
    } else {
        std::snprintf(buf, sizeof(buf), "%lld:%02lld.%03lld", m, s, fraction);
    }
    return std::string(buf);
}

} // namespace DataRecovery::app
