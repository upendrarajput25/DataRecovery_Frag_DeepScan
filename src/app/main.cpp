// =============================================================================
//  src/app/main.cpp
//
//  Entry point for DataRecoveryDeepScan.exe. Pure glue: parse the CLI, build
//  DeepScanOptions, hand over to DeepScanEngine::DeepScan(), then print a
//  summary. The console UI runs on the ProgressReporter's callback thread.
// =============================================================================
#include "DataRecovery/app/ArgParser.h"
#include "DataRecovery/app/ConsoleUI.h"
#include "DataRecovery/core/DeepScanEngine.h"

#include <exception>
#include <iostream>

int main(int argc, char** argv) {
    using namespace DataRecovery;
    using namespace DataRecovery::app;

    const char* program = (argc > 0 && argv[0]) ? argv[0] : "DataRecoveryDeepScan";

    ParsedArgs args = ArgParser::parse(argc, argv);

    if (args.parse_failed) {
        std::cerr << "error: " << args.parse_error << "\n";
        std::cerr << "Run '" << program << " --help' for usage.\n";
        return 2;
    }
    if (args.show_help) {
        ArgParser::print_help(std::cout, program);
        return 0;
    }
    if (args.show_version) {
        ArgParser::print_version(std::cout);
        return 0;
    }

    // ---- Build engine options ---------------------------------------------
    DeepScanOptions opts;
    opts.input_path             = args.input_path;
    opts.output_dir             = args.output_dir;
    opts.log_dir                = args.log_dir;
    opts.block_size             = args.block_size;
    opts.cache_capacity_bytes   = args.cache_mb * 1024ull * 1024ull;
    opts.worker_threads         = args.worker_threads;
    opts.enable_stage1          = args.enable_stage1;
    opts.enable_stage2          = args.enable_stage2;
    opts.enable_zero_elimination = args.zero_elimination;
    opts.progress_hz            = args.quiet ? 0 : args.progress_hz;
    opts.log_level              = args.log_level;
    opts.log_to_console         = args.log_to_console;

    // ---- Build the UI -----------------------------------------------------
    ConsoleUI::Options ui_opt;
    ui_opt.use_color = !args.no_color;
    ui_opt.quiet     = args.quiet;
    ConsoleUI ui(ui_opt);

    ui.print_banner(opts);

    // ---- Run --------------------------------------------------------------
    DeepScanResult result;
    try {
        DeepScanEngine engine;
        result = engine.DeepScan(opts, [&ui](const ProgressInfo& info) {
            ui.render(info);
        });
    } catch (const std::exception& e) {
        ui.finish_progress();
        ui.print_error(std::string("DeepScan threw: ") + e.what());
        return 1;
    } catch (...) {
        ui.finish_progress();
        ui.print_error("DeepScan threw an unknown exception");
        return 1;
    }

    ui.finish_progress();
    ui.print_summary(result);

    return result.status == Status::Ok ? 0 : 1;
}
