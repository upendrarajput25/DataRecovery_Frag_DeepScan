// =============================================================================
//  DataRecovery/utils/Logger.h
//
//  Thread-safe, always-on logger. Writes to LOG_<YYYYMMDD>_<HHMMSS>.log files,
//  rotates at 5 MiB, retains at most 2 files (oldest deleted automatically).
//  Producers (engine threads) are essentially wait-free: they enqueue a record
//  and return. A dedicated I/O thread drains the queue, formats, and writes.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <queue>
#include <sstream>
#include <string>
#include <thread>

namespace DataRecovery {

enum class LogLevel : int {
    Trace    = 0,
    Debug    = 1,
    Info     = 2,
    Warn     = 3,
    Error    = 4,
    Critical = 5,
    Off      = 6
};

const char* to_string(LogLevel lvl) noexcept;

struct LoggerConfig {
    std::filesystem::path log_dir          = "logs";
    std::size_t           max_file_bytes   = 5ull * 1024ull * 1024ull;  // 5 MiB
    std::size_t           max_files        = 2;                          // strict
    LogLevel              min_level        = LogLevel::Info;
    bool                  also_to_console  = true;
};

class Logger {
public:
    static Logger& instance() noexcept;

    // Idempotent. First caller wins; subsequent calls are no-ops.
    void init(const LoggerConfig& cfg);

    // Flushes the queue, joins the worker, closes the current file.
    // Safe to call multiple times. Called automatically by the destructor.
    void shutdown() noexcept;

    [[nodiscard]] bool enabled(LogLevel lvl) const noexcept {
        return static_cast<int>(lvl) >= min_level_.load(std::memory_order_relaxed);
    }

    void set_level(LogLevel lvl) noexcept {
        min_level_.store(static_cast<int>(lvl), std::memory_order_relaxed);
    }

    // Producer-side entry. Cheap if the level is filtered out.
    void log(LogLevel lvl, const char* file, int line, const char* func, std::string msg);

    // Number of records written since init (best-effort; relaxed atomic).
    std::uint64_t records_written() const noexcept {
        return records_written_.load(std::memory_order_relaxed);
    }

    // Path of the active log file (snapshot; may rotate after this returns).
    std::filesystem::path current_path() const;

private:
    Logger() noexcept;
    ~Logger();
    Logger(const Logger&)            = delete;
    Logger& operator=(const Logger&) = delete;

    struct Record {
        std::chrono::system_clock::time_point ts;
        LogLevel        level;
        std::thread::id tid;
        const char*     file;   // borrowed from __FILE__
        int             line;
        const char*     func;   // borrowed from __func__
        std::string     msg;
    };

    void worker_loop();
    void open_new_file_locked();
    void enforce_file_count_locked();
    void write_record_locked(const Record& r);

    std::atomic<int>           min_level_{static_cast<int>(LogLevel::Info)};
    std::atomic<bool>          initialized_{false};
    std::atomic<bool>          running_{false};
    std::atomic<bool>          also_to_console_{true};
    std::atomic<std::uint64_t> records_written_{0};

    std::filesystem::path log_dir_;
    std::size_t           max_file_bytes_{5ull * 1024ull * 1024ull};
    std::size_t           max_files_{2};

    // Protected by file_mutex_:
    mutable std::mutex     file_mutex_;
    std::ofstream          current_;
    std::filesystem::path  current_path_;
    std::size_t            current_bytes_{0};

    // Producer/consumer queue:
    std::mutex                queue_mutex_;
    std::condition_variable   cv_;
    std::queue<Record>        queue_;
    std::thread               worker_;
};

// -----------------------------------------------------------------------------
//  Convenience macros. Lazy formatting: nothing runs if the level is disabled.
// -----------------------------------------------------------------------------
#define DATARECOVERY_LOG(level_, ...)                                                  \
    do {                                                                               \
        auto& _dr_logger = ::DataRecovery::Logger::instance();                         \
        if (_dr_logger.enabled(level_)) {                                              \
            std::ostringstream _dr_oss;                                                \
            _dr_oss << __VA_ARGS__;                                                    \
            _dr_logger.log(level_, __FILE__, __LINE__, __func__, _dr_oss.str());       \
        }                                                                              \
    } while (0)

#define DATARECOVERY_LOG_TRACE(...)    DATARECOVERY_LOG(::DataRecovery::LogLevel::Trace,    __VA_ARGS__)
#define DATARECOVERY_LOG_DEBUG(...)    DATARECOVERY_LOG(::DataRecovery::LogLevel::Debug,    __VA_ARGS__)
#define DATARECOVERY_LOG_INFO(...)     DATARECOVERY_LOG(::DataRecovery::LogLevel::Info,     __VA_ARGS__)
#define DATARECOVERY_LOG_WARN(...)     DATARECOVERY_LOG(::DataRecovery::LogLevel::Warn,     __VA_ARGS__)
#define DATARECOVERY_LOG_ERROR(...)    DATARECOVERY_LOG(::DataRecovery::LogLevel::Error,    __VA_ARGS__)
#define DATARECOVERY_LOG_CRITICAL(...) DATARECOVERY_LOG(::DataRecovery::LogLevel::Critical, __VA_ARGS__)

} // namespace DataRecovery
