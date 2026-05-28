// =============================================================================
//  DataRecovery/app/ArgParser.cpp
// =============================================================================
#include "DataRecovery/app/ArgParser.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string_view>

namespace DataRecovery::app {

namespace {

bool starts_with(std::string_view s, std::string_view p) noexcept {
    return s.size() >= p.size() && std::memcmp(s.data(), p.data(), p.size()) == 0;
}

bool eq(std::string_view a, std::string_view b) noexcept {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size()) == 0;
}

std::string lower(std::string s) {
    for (auto& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool parse_uint64(std::string_view s, std::uint64_t& out) noexcept {
    if (s.empty()) return false;
    std::uint64_t v = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v, 10);
    if (ec != std::errc{} || p != s.data() + s.size()) return false;
    out = v; return true;
}

bool parse_uint32(std::string_view s, std::uint32_t& out) noexcept {
    std::uint64_t v = 0;
    if (!parse_uint64(s, v)) return false;
    if (v > 0xFFFFFFFFu) return false;
    out = static_cast<std::uint32_t>(v);
    return true;
}

bool parse_loglevel(std::string_view s, LogLevel& out) noexcept {
    const std::string lc = lower(std::string(s));
    if (lc == "trace")    { out = LogLevel::Trace;    return true; }
    if (lc == "debug")    { out = LogLevel::Debug;    return true; }
    if (lc == "info")     { out = LogLevel::Info;     return true; }
    if (lc == "warn"   || lc == "warning") { out = LogLevel::Warn; return true; }
    if (lc == "error")    { out = LogLevel::Error;    return true; }
    if (lc == "critical" || lc == "crit") { out = LogLevel::Critical; return true; }
    if (lc == "off")      { out = LogLevel::Off;      return true; }
    return false;
}

// Returns the next argv value for an option that needs one. Reports error if
// out of bounds or starts with '-'.
const char* next_value(int& i, int argc, char** argv,
                       std::string_view opt, ParsedArgs& out) {
    if (i + 1 >= argc) {
        out.parse_failed = true;
        out.parse_error = "option " + std::string(opt) + " expects a value";
        return nullptr;
    }
    return argv[++i];
}

void set_error(ParsedArgs& a, const std::string& msg) {
    a.parse_failed = true;
    a.parse_error  = msg;
}

} // namespace

// -----------------------------------------------------------------------------
//  parse
// -----------------------------------------------------------------------------
ParsedArgs ArgParser::parse(int argc, char** argv) {
    ParsedArgs a;

    if (argc <= 1) {
        a.show_help = true;
        return a;
    }

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);

        if (eq(arg, "-h") || eq(arg, "--help")) {
            a.show_help = true;
        } else if (eq(arg, "-V") || eq(arg, "--version")) {
            a.show_version = true;
        } else if (eq(arg, "-i") || eq(arg, "--input")) {
            const char* v = next_value(i, argc, argv, arg, a);
            if (!v) return a;
            a.input_path = v;
        } else if (eq(arg, "-o") || eq(arg, "--output")) {
            const char* v = next_value(i, argc, argv, arg, a);
            if (!v) return a;
            a.output_dir = v;
        } else if (eq(arg, "--log-dir")) {
            const char* v = next_value(i, argc, argv, arg, a);
            if (!v) return a;
            a.log_dir = v;
        } else if (eq(arg, "-b") || eq(arg, "--block-size")) {
            const char* v = next_value(i, argc, argv, arg, a);
            if (!v) return a;
            std::uint32_t bs = 0;
            if (!parse_uint32(v, bs) || bs == 0) {
                set_error(a, std::string("invalid --block-size '") + v + "'");
                return a;
            }
            a.block_size = bs;
        } else if (eq(arg, "-c") || eq(arg, "--cache-mb")) {
            const char* v = next_value(i, argc, argv, arg, a);
            if (!v) return a;
            std::uint64_t mb = 0;
            if (!parse_uint64(v, mb) || mb == 0) {
                set_error(a, std::string("invalid --cache-mb '") + v + "'");
                return a;
            }
            a.cache_mb = mb;
        } else if (eq(arg, "-t") || eq(arg, "--threads")) {
            const char* v = next_value(i, argc, argv, arg, a);
            if (!v) return a;
            std::uint64_t n = 0;
            if (!parse_uint64(v, n)) {
                set_error(a, std::string("invalid --threads '") + v + "'");
                return a;
            }
            a.worker_threads = static_cast<std::size_t>(n);
        } else if (eq(arg, "--hz")) {
            const char* v = next_value(i, argc, argv, arg, a);
            if (!v) return a;
            std::uint32_t hz = 0;
            if (!parse_uint32(v, hz)) {
                set_error(a, std::string("invalid --hz '") + v + "'");
                return a;
            }
            a.progress_hz = static_cast<int>(hz);
        } else if (eq(arg, "--no-stage1")) {
            a.enable_stage1 = false;
        } else if (eq(arg, "--no-stage2")) {
            a.enable_stage2 = false;
        } else if (eq(arg, "--no-zero-elimination")) {
            a.zero_elimination = false;
        } else if (eq(arg, "--log-level")) {
            const char* v = next_value(i, argc, argv, arg, a);
            if (!v) return a;
            LogLevel lvl;
            if (!parse_loglevel(v, lvl)) {
                set_error(a, std::string("invalid --log-level '") + v + "'");
                return a;
            }
            a.log_level = lvl;
        } else if (eq(arg, "--no-log-console") || eq(arg, "--no-log-stdout")) {
            a.log_to_console = false;
        } else if (eq(arg, "--log-console") || eq(arg, "--log-stdout")) {
            a.log_to_console = true;
        } else if (eq(arg, "--no-color")) {
            a.no_color = true;
        } else if (eq(arg, "--quiet") || eq(arg, "-q")) {
            a.quiet = true;
        } else if (starts_with(arg, "-")) {
            set_error(a, std::string("unknown option '") + std::string(arg) + "'");
            return a;
        } else {
            // Positional: treat as input path if not yet set.
            if (a.input_path.empty()) {
                a.input_path = std::string(arg);
            } else {
                set_error(a, std::string("unexpected positional argument '") + std::string(arg) + "'");
                return a;
            }
        }
    }

    if (!a.show_help && !a.show_version) {
        if (a.input_path.empty()) {
            set_error(a, "missing required input path (use -i / --input or pass it positionally)");
            return a;
        }
    }
    return a;
}

// -----------------------------------------------------------------------------
//  print_help
// -----------------------------------------------------------------------------
void ArgParser::print_help(std::ostream& out, const char* program_name) {
    const char* p = program_name && *program_name ? program_name : "DataRecoveryDeepScan";
    out <<
        "DataRecoveryDeepScan - Advanced Forensic Deep Scan & Data Recovery\n"
        "\n"
        "USAGE\n"
        "    " << p << " -i <input> [-o <dir>] [options]\n"
        "    " << p << " <input> [-o <dir>] [options]\n"
        "\n"
        "INPUT FORMS\n"
        "    \\\\.\\PhysicalDrive0       Raw physical drive\n"
        "    \\\\.\\C:                   Logical volume\n"
        "    D:\\path\\to\\image.dd       Disk image file\n"
        "\n"
        "REQUIRED\n"
        "    -i, --input <path>          Device or image path\n"
        "\n"
        "PATHS\n"
        "    -o, --output <dir>          Output directory for recovered files (default: recovered)\n"
        "        --log-dir <dir>         Log directory (default: logs)\n"
        "\n"
        "TUNING\n"
        "    -b, --block-size <bytes>    Override auto-detected block size\n"
        "    -c, --cache-mb <MB>         LRU cache budget in MB (default: 256)\n"
        "    -t, --threads <N>           Stage 2 worker threads (0 = auto, default 0)\n"
        "        --hz <N>                Progress update rate in Hz (default 4)\n"
        "\n"
        "STAGES\n"
        "        --no-stage1             Skip continuous-recovery Stage 1\n"
        "        --no-stage2             Skip fragmented Stage 2\n"
        "        --no-zero-elimination   Don't fast-skip all-zero blocks\n"
        "\n"
        "LOGGING / UI\n"
        "        --log-level <lvl>       trace|debug|info|warn|error|critical|off (default info)\n"
        "        --log-console           Echo log records to stdout/stderr (default: file-only)\n"
        "        --no-color              Disable ANSI colour in the progress bar\n"
        "    -q, --quiet                 Suppress periodic progress (final summary still prints)\n"
        "\n"
        "MISC\n"
        "    -h, --help                  Show this help and exit\n"
        "    -V, --version               Show version and exit\n"
        "\n"
        "EXAMPLES\n"
        "    " << p << " -i \\\\.\\PhysicalDrive0 -o D:\\out\n"
        "    " << p << " D:\\image.dd -o D:\\out --threads 8 --cache-mb 512\n"
        "    " << p << " -i \\\\.\\E: -o D:\\out --no-stage2 --log-level debug\n";
}

void ArgParser::print_version(std::ostream& out) {
    out << "DataRecoveryDeepScan 0.1.0 (built " << __DATE__ << " " << __TIME__ << ")\n";
}

} // namespace DataRecovery::app
