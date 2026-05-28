// =============================================================================
//  DataRecovery/core/DeepScanEngine.h
//
//  The unified DeepScan() entry point. Orchestrates:
//     - Logger init
//     - DiskReader open + geometry
//     - BlockSizeDetector (or user-supplied override)
//     - LRUCache, BlockTracker, FragmentedFilesList, OutputWriter
//     - ProgressReporter (with mandatory final 100% callback)
//     - CarverStage1
//     - FragmentAssemblerStage2
//
//  This is the single API the application layer (main.cpp / ConsoleUI in
//  Phase 5) calls. Tests can also drive it directly with a synthetic
//  DiskReader and PluginManager.
// =============================================================================
#pragma once

#include "DataRecovery/recovery/CarverStage1.h"
#include "DataRecovery/recovery/FragmentAssemblerStage2.h"
#include "DataRecovery/recovery/ProgressReporter.h"
#include "DataRecovery/utils/Common.h"
#include "DataRecovery/utils/Logger.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace DataRecovery {

struct DeepScanOptions {
    std::filesystem::path        input_path;                  // \\.\PhysicalDrive0, \\.\C:, or image path
    std::filesystem::path        output_dir = "recovered";
    std::filesystem::path        log_dir    = "logs";

    // Override the auto-detected block size. nullopt = auto.
    std::optional<std::uint32_t> block_size;

    // LRU cache budget in bytes. Default: 256 MiB.
    std::uint64_t                cache_capacity_bytes = 256ull * 1024 * 1024;

    // Worker count for Stage 2. 0 = hardware_concurrency.
    std::size_t                  worker_threads = 0;

    // Stage toggles - mostly for tests / partial scans.
    bool                         enable_stage1            = true;
    bool                         enable_stage2            = true;
    bool                         enable_zero_elimination  = true;

    // Progress reporting rate. 0 = no periodic emissions; force_complete()
    // still fires once at the very end.
    int                          progress_hz = 4;

    // Logger configuration.
    LogLevel                     log_level         = LogLevel::Info;
    bool                         log_to_console    = true;
};

struct DeepScanResult {
    Status                                      status = Status::Ok;
    std::uint32_t                               block_size_used = 0;
    std::uint64_t                               total_blocks    = 0;
    CarverStage1::Stats                         stage1{};
    FragmentAssemblerStage2::Stats              stage2{};
    std::uint64_t                               files_complete  = 0;
    std::uint64_t                               files_partial   = 0;
    std::uint64_t                               bytes_recovered = 0;
    std::chrono::milliseconds                   elapsed{0};
};

class DeepScanEngine {
public:
    DeepScanEngine()  = default;
    ~DeepScanEngine() = default;

    DeepScanEngine(const DeepScanEngine&)            = delete;
    DeepScanEngine& operator=(const DeepScanEngine&) = delete;

    // The single, unified entry point. Per the architecture document this is
    // the only function the application layer needs. Returns when both
    // stages have finished and the progress callback has fired its mandatory
    // final 100% snapshot.
    DeepScanResult DeepScan(const DeepScanOptions& opts,
                            ProgressCallback       cb = {});
};

} // namespace DataRecovery
