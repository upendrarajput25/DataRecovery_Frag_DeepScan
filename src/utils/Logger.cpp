// =============================================================================
//  DataRecovery/utils/Logger.cpp
// =============================================================================
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <iostream>
#include <vector>

namespace DataRecovery {

// -----------------------------------------------------------------------------
//  Free helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

const char* basename_only(const char* path) noexcept {
    const char* b = path;
    if (!path) return "";
    for (const char* p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') b = p + 1;
    }
    return b;
}

std::string filename_timestamp(std::chrono::system_clock::time_point tp) {
    const auto t = std::chrono::system_clock::to_time_t(tp);
    std::tm lt{};
#if defined(_WIN32)
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d",
                  lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                  lt.tm_hour, lt.tm_min, lt.tm_sec);
    return std::string(buf);
}

std::string record_timestamp(std::chrono::system_clock::time_point tp) {
    using namespace std::chrono;
    const auto t  = system_clock::to_time_t(tp);
    const auto ms = duration_cast<milliseconds>(tp.time_since_epoch()) % 1000;
    std::tm lt{};
#if defined(_WIN32)
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    char buf[40];
    std::snprintf(buf, sizeof(buf),
                  "%04d-%02d-%02d %02d:%02d:%02d.%03lld",
                  lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                  lt.tm_hour, lt.tm_min, lt.tm_sec,
                  static_cast<long long>(ms.count()));
    return std::string(buf);
}

} // namespace

// -----------------------------------------------------------------------------
//  to_string(LogLevel)
// -----------------------------------------------------------------------------
const char* to_string(LogLevel lvl) noexcept {
    switch (lvl) {
        case LogLevel::Trace:    return "TRACE";
        case LogLevel::Debug:    return "DEBUG";
        case LogLevel::Info:     return "INFO ";
        case LogLevel::Warn:     return "WARN ";
        case LogLevel::Error:    return "ERROR";
        case LogLevel::Critical: return "CRIT ";
        case LogLevel::Off:      return "OFF  ";
    }
    return "?????";
}

// -----------------------------------------------------------------------------
//  Logger - construction / destruction
// -----------------------------------------------------------------------------
Logger& Logger::instance() noexcept {
    static Logger inst;
    return inst;
}

Logger::Logger() noexcept = default;

Logger::~Logger() {
    shutdown();
}

// -----------------------------------------------------------------------------
//  init / shutdown
// -----------------------------------------------------------------------------
void Logger::init(const LoggerConfig& cfg) {
    bool expected = false;
    if (!initialized_.compare_exchange_strong(expected, true,
                                              std::memory_order_acq_rel)) {
        return; // already initialised - idempotent
    }

    log_dir_         = cfg.log_dir;
    max_file_bytes_  = cfg.max_file_bytes ? cfg.max_file_bytes : (5ull * 1024ull * 1024ull);
    max_files_       = cfg.max_files ? cfg.max_files : 1;
    min_level_.store(static_cast<int>(cfg.min_level), std::memory_order_relaxed);
    also_to_console_.store(cfg.also_to_console, std::memory_order_relaxed);

    std::error_code ec;
    std::filesystem::create_directories(log_dir_, ec);
    // Failure to create directory is not fatal; we'll log to console only.

    {
        std::lock_guard<std::mutex> lock(file_mutex_);
        open_new_file_locked();
        enforce_file_count_locked();
    }

    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&Logger::worker_loop, this);
}

void Logger::shutdown() noexcept {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        try { worker_.join(); } catch (...) {}
    }
    try {
        std::lock_guard<std::mutex> lock(file_mutex_);
        if (current_.is_open()) {
            current_.flush();
            current_.close();
        }
    } catch (...) {}
}

// -----------------------------------------------------------------------------
//  Producer side
// -----------------------------------------------------------------------------
void Logger::log(LogLevel lvl, const char* file, int line, const char* func, std::string msg) {
    if (!enabled(lvl)) return;

    Record r;
    r.ts    = std::chrono::system_clock::now();
    r.level = lvl;
    r.tid   = std::this_thread::get_id();
    r.file  = file ? file : "?";
    r.line  = line;
    r.func  = func ? func : "?";
    r.msg   = std::move(msg);

    if (!running_.load(std::memory_order_acquire)) {
        // Logger not yet initialised. Drop the record silently rather than
        // splattering stderr - this mostly fires during static initialisation
        // (plugin auto-registration) and is not actionable to the user.
        // Critical-level pre-init records are still surfaced so a true crash
        // path stays visible.
        if (lvl >= LogLevel::Critical) {
            std::cerr << record_timestamp(r.ts) << " [" << to_string(lvl) << "] "
                      << r.msg << "\n";
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        queue_.push(std::move(r));
    }
    cv_.notify_one();
}

std::filesystem::path Logger::current_path() const {
    std::lock_guard<std::mutex> lock(file_mutex_);
    return current_path_;
}

// -----------------------------------------------------------------------------
//  Worker loop
// -----------------------------------------------------------------------------
void Logger::worker_loop() {
    std::vector<Record> batch;
    while (true) {
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            cv_.wait(lock, [this] {
                return !queue_.empty() || !running_.load(std::memory_order_acquire);
            });

            batch.clear();
            batch.reserve(queue_.size());
            while (!queue_.empty()) {
                batch.push_back(std::move(queue_.front()));
                queue_.pop();
            }
        }

        if (!batch.empty()) {
            std::lock_guard<std::mutex> flock(file_mutex_);
            for (const auto& r : batch) {
                write_record_locked(r);
            }
            if (current_.is_open()) current_.flush();
        }

        if (!running_.load(std::memory_order_acquire)) {
            // Drain anything that arrived between the wait and the flag flip.
            std::queue<Record> remaining;
            {
                std::lock_guard<std::mutex> lock(queue_mutex_);
                remaining.swap(queue_);
            }
            if (!remaining.empty()) {
                std::lock_guard<std::mutex> flock(file_mutex_);
                while (!remaining.empty()) {
                    write_record_locked(remaining.front());
                    remaining.pop();
                }
                if (current_.is_open()) current_.flush();
            }
            break;
        }
    }
}

// -----------------------------------------------------------------------------
//  File management (must hold file_mutex_)
// -----------------------------------------------------------------------------
void Logger::write_record_locked(const Record& r) {
    std::ostringstream oss;
    oss << record_timestamp(r.ts)
        << " [" << to_string(r.level) << "]"
        << " [T:" << r.tid << "]"
        << " [" << basename_only(r.file) << ':' << r.line << ' ' << r.func << "] "
        << r.msg << '\n';
    const std::string line = oss.str();

    if (current_.is_open()) {
        current_.write(line.data(), static_cast<std::streamsize>(line.size()));
        current_bytes_ += line.size();
        records_written_.fetch_add(1, std::memory_order_relaxed);

        // ROTATION: hard cap at max_file_bytes_. Open a new file, then prune.
        if (current_bytes_ >= max_file_bytes_) {
            current_.flush();
            current_.close();
            open_new_file_locked();
            enforce_file_count_locked();
        }
    }

    if (also_to_console_.load(std::memory_order_relaxed)) {
        auto& sink = (r.level >= LogLevel::Warn) ? std::cerr : std::cout;
        sink.write(line.data(), static_cast<std::streamsize>(line.size()));
    }
}

void Logger::open_new_file_locked() {
    auto stamp = filename_timestamp(std::chrono::system_clock::now());
    std::filesystem::path path = log_dir_ / ("LOG_" + stamp + ".log");

    // Disambiguate sub-second rotations with a counter suffix.
    int counter = 0;
    std::error_code ec;
    while (std::filesystem::exists(path, ec)) {
        ++counter;
        path = log_dir_ / ("LOG_" + stamp + "_" + std::to_string(counter) + ".log");
    }
    current_path_  = path;
    current_bytes_ = 0;
    current_.open(path, std::ios::out | std::ios::app | std::ios::binary);
}

void Logger::enforce_file_count_locked() {
    // Scan log_dir_ for "LOG_*.log", sort by mtime descending, prune the tail.
    std::vector<std::filesystem::directory_entry> entries;
    std::error_code ec;
    if (!std::filesystem::exists(log_dir_, ec)) return;

    for (auto& e : std::filesystem::directory_iterator(log_dir_, ec)) {
        if (ec) break;
        if (!e.is_regular_file(ec)) continue;
        const auto name = e.path().filename().string();
        if (name.size() >= 4 && name.compare(0, 4, "LOG_") == 0
            && e.path().extension() == ".log") {
            entries.push_back(e);
        }
    }

    std::sort(entries.begin(), entries.end(),
              [](const auto& a, const auto& b) {
                  std::error_code e1, e2;
                  const auto ta = std::filesystem::last_write_time(a, e1);
                  const auto tb = std::filesystem::last_write_time(b, e2);
                  return ta > tb;
              });

    for (std::size_t i = max_files_; i < entries.size(); ++i) {
        if (entries[i].path() == current_path_) continue;     // never delete the active file
        std::error_code dec;
        std::filesystem::remove(entries[i].path(), dec);
    }
}

} // namespace DataRecovery
