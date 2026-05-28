// =============================================================================
//  DataRecovery/app/ArgParser.h
//
//  Hand-rolled command-line parser for DataRecoveryDeepScan.exe. Avoids any
//  third-party CLI dep so the executable stays self-contained.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"
#include "DataRecovery/utils/Logger.h"

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>

namespace DataRecovery::app {

struct ParsedArgs {
    bool                            show_help        = false;
    bool                            show_version     = false;
    bool                            parse_failed     = false;
    std::string                     parse_error;

    std::filesystem::path           input_path;
    std::filesystem::path           output_dir       = "recovered";
    std::filesystem::path           log_dir          = "logs";

    std::optional<std::uint32_t>    block_size;          // bytes; nullopt = auto-detect
    std::uint64_t                   cache_mb         = 256;
    std::size_t                     worker_threads   = 0;     // 0 = hardware_concurrency
    int                             progress_hz      = 4;

    bool                            enable_stage1    = true;
    bool                            enable_stage2    = true;
    bool                            zero_elimination = true;

    LogLevel                        log_level        = LogLevel::Info;
    bool                            log_to_console   = false;        // default off so progress bar isn't shredded
    bool                            no_color         = false;
    bool                            quiet            = false;        // suppress periodic UI
};

class ArgParser {
public:
    static ParsedArgs parse(int argc, char** argv);

    static void print_help(std::ostream& out, const char* program_name);
    static void print_version(std::ostream& out);
};

} // namespace DataRecovery::app
