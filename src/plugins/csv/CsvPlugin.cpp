// =============================================================================
//  DataRecovery/plugins/csv/CsvPlugin.cpp
//
//  CSV has no magic bytes; we sniff for it. Heuristics:
//   - >= 90% printable ASCII / UTF-8 in the buffer
//   - At least N lines visible
//   - Lines have a consistent number of unquoted commas (or tabs / semicolons)
// =============================================================================
#include "DataRecovery/plugins/csv/CsvPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <vector>

namespace DataRecovery::plugins::csv {

namespace {

struct CsvScore {
    char    delim          = '\0';
    double  printable_ratio = 0.0;
    std::size_t lines       = 0;
    double  delim_consistency = 0.0;   // [0..1]
    double  total_score      = 0.0;
};

bool is_printable(unsigned char c) noexcept {
    return (c >= 0x20 && c <= 0x7E) || c == '\r' || c == '\n' || c == '\t';
}

CsvScore score_buffer(ByteView buf) noexcept {
    CsvScore best;
    if (buf.size() < 32) return best;

    std::size_t printable = 0;
    for (auto b : buf) if (is_printable(static_cast<unsigned char>(b))) ++printable;
    const double pr = double(printable) / double(buf.size());
    if (pr < 0.85) {
        best.printable_ratio = pr;
        return best;
    }

    // Count delimiter candidates per line.
    static constexpr char kDelims[] = {',', '\t', ';'};
    for (char d : kDelims) {
        std::vector<std::size_t> per_line;
        std::size_t cur = 0; std::size_t lines = 0;
        for (auto b : buf) {
            const unsigned char c = static_cast<unsigned char>(b);
            if (c == '\n') { per_line.push_back(cur); cur = 0; ++lines; }
            else if (static_cast<char>(c) == d) ++cur;
        }
        if (lines < 3) continue;

        // Prefer the delimiter that appears at least once on the median line
        // and whose per-line count varies least.
        std::vector<std::size_t> sorted = per_line;
        std::sort(sorted.begin(), sorted.end());
        const std::size_t median = sorted[sorted.size() / 2];
        if (median == 0) continue;

        std::size_t consistent = 0;
        for (auto v : per_line) if (v == median) ++consistent;
        const double cons = double(consistent) / double(per_line.size());
        const double score = pr * 0.5 + cons * 0.5;
        if (score > best.total_score) {
            best.delim = d;
            best.printable_ratio = pr;
            best.lines = lines;
            best.delim_consistency = cons;
            best.total_score = score;
        }
    }
    return best;
}

} // namespace

class CsvContext final : public ParserContext {
public:
    char  delim = '\0';
    bool  saw_eof_marker = false;
    void  add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void  mark_complete() noexcept { complete_ = true; }
};

class CsvCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 64; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "csv";
        const CsvScore s = score_buffer(buf);
        if (s.total_score < 0.70 || s.delim == '\0') return r;
        r.hit = true; r.confidence = s.total_score;
        r.consumed = std::min<std::size_t>(buf.size(), 256);
        std::string sub = "csv:delim=";
        sub.push_back(s.delim == '\t' ? 'T' : s.delim);
        r.detected_subtype = sub;
        return r;
    }
};

class CsvParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<CsvContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        const auto s = score_buffer(hdr);
        if (s.delim == '\0') return Status::InvalidArgument;
        auto& c = static_cast<CsvContext&>(base);
        c.delim = s.delim; c.add_accepted(hdr.size());
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<CsvContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        // Mostly-printable text with the same delimiter is acceptable.
        std::size_t printable = 0;
        std::size_t delims = 0;
        std::size_t newlines = 0;
        for (auto b : buf) {
            const auto u = static_cast<unsigned char>(b);
            if (is_printable(u)) ++printable;
            if (u == '\n') ++newlines;
            if (static_cast<char>(u) == c.delim) ++delims;
        }
        const double pr = buf.empty() ? 0.0 : double(printable) / double(buf.size());
        if (pr < 0.80) {
            v.status = ValidationStatus::Reject; v.confidence = 0.0;
            v.reason = "low printable ratio"; return v;
        }
        if (newlines == 0 && delims == 0) {
            v.status = ValidationStatus::Maybe; v.confidence = 0.40;
            v.reason = "text but no structure markers"; return v;
        }
        v.status = ValidationStatus::Accept; v.confidence = 0.75;
        v.reason = "csv-shaped text fragment";
        c.add_accepted(buf.size()); return v;
    }
    bool is_complete(const ParserContext& /*base*/) noexcept override {
        // CSV has no terminator; Stage 2 stops when proximity search exhausts.
        return false;
    }
};

const Signatures& CsvPlugin::signatures() const noexcept {
    static const Signatures s; return s;            // no fixed magic for CSV
}
std::unique_ptr<IFileCarver> CsvPlugin::make_carver() { return std::make_unique<CsvCarver>(); }
std::unique_ptr<IFileParser> CsvPlugin::make_parser() { return std::make_unique<CsvParser>(); }

} // namespace DataRecovery::plugins::csv

namespace DataRecovery::plugins::csv {
DATARECOVERY_REGISTER_PLUGIN(CsvPlugin)
} // namespace
