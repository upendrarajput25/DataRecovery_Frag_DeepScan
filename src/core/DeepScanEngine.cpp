// =============================================================================
//  DataRecovery/core/DeepScanEngine.cpp
// =============================================================================
#include "DataRecovery/core/DeepScanEngine.h"

#include "DataRecovery/io/BlockSizeDetector.h"
#include "DataRecovery/io/DiskReader.h"
#include "DataRecovery/io/LRUCache.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/recovery/BlockTracker.h"
#include "DataRecovery/recovery/CarverStage1.h"
#include "DataRecovery/recovery/FragmentAssemblerStage2.h"
#include "DataRecovery/recovery/FragmentedFilesList.h"
#include "DataRecovery/recovery/OutputWriter.h"

#include <chrono>

namespace DataRecovery {

DeepScanResult DeepScanEngine::DeepScan(const DeepScanOptions& opts,
                                        ProgressCallback       cb) {
    using clock = std::chrono::steady_clock;
    const auto t_start = clock::now();

    DeepScanResult result;

    // --- 1) Logger ---------------------------------------------------------
    LoggerConfig lcfg;
    lcfg.log_dir         = opts.log_dir;
    lcfg.min_level       = opts.log_level;
    lcfg.also_to_console = opts.log_to_console;
    Logger::instance().init(lcfg);

    DATARECOVERY_LOG_INFO("DeepScan: input='" << opts.input_path.string()
        << "' output='" << opts.output_dir.string()
        << "' cache=" << opts.cache_capacity_bytes
        << " stage1=" << opts.enable_stage1
        << " stage2=" << opts.enable_stage2);

    // --- 2) DiskReader -----------------------------------------------------
    DiskReader disk;
    Status st = disk.open(opts.input_path);
    if (st != Status::Ok) {
        DATARECOVERY_LOG_CRITICAL("DeepScan: cannot open '"
            << opts.input_path.string() << "': " << to_string(st));
        result.status = st;
        return result;
    }

    // --- 3) Block-size detection ------------------------------------------
    PluginManager& pm = PluginManager::instance();
    DATARECOVERY_LOG_INFO("DeepScan: " << pm.size() << " plugins registered");

    std::uint32_t block_size = 0;
    if (opts.block_size.has_value() && *opts.block_size > 0) {
        block_size = *opts.block_size;
        DATARECOVERY_LOG_INFO("DeepScan: block_size override = " << block_size);
    } else {
        BlockSizeDetector::Options bopt;
        const auto bres = BlockSizeDetector::detect(disk, pm, bopt);
        block_size = bres.block_size;
        DATARECOVERY_LOG_INFO("DeepScan: auto block_size=" << block_size
            << " sector_floor=" << bres.sector_size_floor
            << " sampled=" << bres.bytes_sampled
            << " hits=" << bres.header_hits
            << " conf=" << bres.confidence
            << (bres.fell_back_to_default ? " (default fallback)" : ""));
    }
    if (block_size == 0) block_size = 4096;
    result.block_size_used = block_size;

    // --- 4) State containers ---------------------------------------------
    const std::uint64_t total_blocks =
        disk.total_size() / static_cast<std::uint64_t>(block_size);
    result.total_blocks = total_blocks;

    BlockLruCache       cache(opts.cache_capacity_bytes);
    BlockTracker        tracker(total_blocks);
    FragmentedFilesList frag_list;

    OutputWriter output(opts.output_dir);
    if ((st = output.init()) != Status::Ok) {
        DATARECOVERY_LOG_CRITICAL("DeepScan: cannot prepare output dir: "
            << to_string(st));
        result.status = st;
        return result;
    }

    ProgressReporter progress(total_blocks, cb, opts.progress_hz);
    progress.set_phase(ProgressInfo::Phase::Detect);
    progress.set_status("Initialised");
    progress.start();

    // --- 5) Stage 1 -------------------------------------------------------
    if (opts.enable_stage1) {
        CarverStage1::Config c1{};
        c1.block_size              = block_size;
        c1.enable_zero_elimination = opts.enable_zero_elimination;
        c1.worker_count            = opts.worker_threads;   // 0 = auto

        CarverStage1 stage1(disk, cache, tracker, frag_list,
                            pm, output, progress, c1);
        stage1.run();
        result.stage1 = stage1.stats();
    }

    // --- 6) Stage 2 -------------------------------------------------------
    if (opts.enable_stage2) {
        FragmentAssemblerStage2::Config c2{};
        c2.block_size           = block_size;
        c2.worker_count         = opts.worker_threads;

        FragmentAssemblerStage2 stage2(disk, cache, tracker, frag_list,
                                       pm, output, progress, c2);
        stage2.run();
        result.stage2 = stage2.stats();
    }

    // --- 7) Finalise ------------------------------------------------------
    progress.set_phase(ProgressInfo::Phase::Finalise);
    progress.set_status("Finalising");
    output.shutdown();

    // Mandatory final 100% callback.
    progress.force_complete();

    const auto t_end = clock::now();
    result.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        t_end - t_start);

    result.files_complete  = result.stage1.files_continuous + result.stage2.files_completed;
    result.files_partial   = result.stage2.files_partial;
    result.bytes_recovered = result.stage1.bytes_recovered_continuous
                           + result.stage1.bytes_streamed_fragmented
                           + result.stage2.bytes_recovered;

    DATARECOVERY_LOG_INFO("DeepScan: complete in " << result.elapsed.count() << " ms"
        << " files_complete=" << result.files_complete
        << " files_partial="  << result.files_partial
        << " bytes="          << result.bytes_recovered
        << " block_size="     << result.block_size_used
        << " total_blocks="   << result.total_blocks);
    result.status = Status::Ok;
    return result;
}

} // namespace DataRecovery
