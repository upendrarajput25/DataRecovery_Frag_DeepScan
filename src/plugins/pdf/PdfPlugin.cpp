// =============================================================================
//  DataRecovery/plugins/pdf/PdfPlugin.cpp
//
//  Reference impl for the simple end of the file-type spectrum. PDFs are
//  largely text streams (with embedded binary blobs in `stream..endstream`
//  blocks) and are bracketed by "%PDF-1.x" and "%%EOF". This Phase-2
//  parser uses lightweight token heuristics; later phases can layer on a
//  proper xref-table walker.
// =============================================================================
#include "DataRecovery/plugins/pdf/PdfPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::pdf {

// -----------------------------------------------------------------------------
//  Helpers
// -----------------------------------------------------------------------------
namespace {

constexpr std::string_view kHeaderTag = "%PDF-";
constexpr std::string_view kEofTag    = "%%EOF";

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

bool starts_with(ByteView buf, std::string_view s) noexcept {
    if (buf.size() < s.size()) return false;
    return std::memcmp(buf.data(), s.data(), s.size()) == 0;
}

bool contains(ByteView buf, std::string_view s) noexcept {
    if (buf.size() < s.size()) return false;
    const auto bp = reinterpret_cast<const char*>(buf.data());
    return std::search(bp, bp + buf.size(), s.begin(), s.end()) != (bp + buf.size());
}

// Returns the offset *past* the LAST %%EOF in the buffer, plus any
// whitespace / newline characters that immediately follow it (PDFs often
// terminate with "%%EOF\r\n" or "%%EOF\n").
std::optional<std::size_t> find_eof_end(ByteView buf) noexcept {
    if (buf.size() < kEofTag.size()) return std::nullopt;
    const auto bp  = reinterpret_cast<const char*>(buf.data());
    const auto end = bp + buf.size();
    std::size_t last = std::string_view::npos;
    auto cursor = bp;
    while (true) {
        auto hit = std::search(cursor, end, kEofTag.begin(), kEofTag.end());
        if (hit == end) break;
        last = static_cast<std::size_t>(hit - bp);
        cursor = hit + 1;
    }
    if (last == std::string_view::npos) return std::nullopt;
    std::size_t off = last + kEofTag.size();
    while (off < buf.size()) {
        const auto c = static_cast<unsigned char>(buf[off]);
        if (c == '\r' || c == '\n' || c == ' ' || c == '\t') ++off;
        else break;
    }
    return off;
}

// Returns true if `tail` contains any non-whitespace / non-null byte.
// Used to distinguish a "real" %%EOF (clean trailing whitespace only - the
// genuine end of the file) from a linearization-table %%EOF or an
// incremental-update %%EOF (more PDF objects/streams follow it).
bool has_more_pdf_content(ByteView tail) noexcept {
    for (auto b : tail) {
        const auto c = static_cast<unsigned char>(b);
        if (c == ' ' || c == '\r' || c == '\n' || c == '\t' || c == 0) continue;
        return true;
    }
    return false;
}

std::size_t count_printable_ascii(ByteView buf) noexcept {
    std::size_t n = 0;
    for (auto b : buf) {
        const auto c = static_cast<unsigned char>(b);
        if ((c >= 0x20 && c <= 0x7E) || c == '\r' || c == '\n' || c == '\t') ++n;
    }
    return n;
}

} // namespace

// -----------------------------------------------------------------------------
//  PdfContext
// -----------------------------------------------------------------------------
class PdfContext final : public ParserContext {
public:
    bool eof_seen   = false;
    bool xref_seen  = false;
    bool obj_seen   = false;

    void add_accepted(std::uint64_t b)         noexcept { accepted_bytes_ += b; }
    void mark_complete()                        noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t sz)    noexcept { expected_size_ = sz; }
};

// -----------------------------------------------------------------------------
//  PdfCarver
// -----------------------------------------------------------------------------
class PdfCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 8; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "pdf";
        if (!starts_with(buf, kHeaderTag)) return r;

        r.hit = true;
        r.consumed = kHeaderTag.size();

        // Examine the version digits ("1.x" typically; PDF 2.x exists).
        if (buf.size() >= 8) {
            const auto a = static_cast<unsigned char>(buf[5]);
            const auto b = static_cast<unsigned char>(buf[6]);
            const auto c = static_cast<unsigned char>(buf[7]);
            if ((a >= '1' && a <= '2') && b == '.' && (c >= '0' && c <= '9')) {
                r.confidence = 0.95;
                std::string sub = "pdf-";
                sub.push_back(static_cast<char>(a));
                sub.push_back(static_cast<char>(b));
                sub.push_back(static_cast<char>(c));
                r.detected_subtype = std::move(sub);
            } else {
                r.confidence = 0.6; // unusual version
            }
        } else {
            r.confidence = 0.7;
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  PdfParser
// -----------------------------------------------------------------------------
class PdfParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<PdfContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (!starts_with(header_bytes, kHeaderTag)) return Status::InvalidArgument;
        auto& ctx = static_cast<PdfContext&>(base);
        ctx.add_accepted(header_bytes.size());
        // Only treat the block's %%EOF as "file end" if there's nothing but
        // whitespace / nulls after it. Linearized PDFs have %%EOF right
        // after their linearization dictionary (typically within the first
        // 1 KB) but the file continues for many more blocks; we must not
        // mark complete in that case.
        if (auto eof = find_eof_end(header_bytes)) {
            ByteView tail(header_bytes.data() + *eof,
                          header_bytes.size() - *eof);
            if (!has_more_pdf_content(tail)) {
                ctx.eof_seen = true;
                ctx.mark_complete();
            }
        }
        if (contains(header_bytes, "xref"))   ctx.xref_seen = true;
        if (contains(header_bytes, "obj"))    ctx.obj_seen  = true;
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<PdfContext&>(base);
        Validation v;
        v.consumed       = candidate.size();
        v.logical_offset = ctx.accepted_bytes();

        // Strongest signal: %%EOF (last occurrence wins, since some PDFs
        // contain incremental updates with multiple xref tables).
        if (auto eof = find_eof_end(candidate)) {
            ByteView tail(candidate.data() + *eof, candidate.size() - *eof);
            if (!has_more_pdf_content(tail)) {
                // Real file end: %%EOF + only whitespace/null padding.
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.95;
                v.consumed   = *eof;
                v.reason     = "%%EOF + clean tail @ +" + std::to_string(*eof);
                ctx.eof_seen = true;
                ctx.add_accepted(*eof);
                ctx.mark_complete();
                return v;
            }
            // Incremental-update / linearization-table %%EOF: there's more
            // PDF content after it. Accept the whole block and let the
            // continuous extension keep going until the real EOF.
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.85;
            v.consumed   = candidate.size();
            v.reason     = "%%EOF (incremental, more content follows)";
            ctx.add_accepted(candidate.size());
            return v;
        }

        const auto printable = count_printable_ascii(candidate);
        const double ratio   = candidate.empty()
            ? 0.0
            : static_cast<double>(printable) / static_cast<double>(candidate.size());

        const bool has_xref   = contains(candidate, "xref");
        const bool has_obj    = contains(candidate, "obj") || contains(candidate, "endobj");
        const bool has_stream = contains(candidate, "stream") || contains(candidate, "endstream");
        const bool has_trailer = contains(candidate, "trailer");

        if (has_xref || has_trailer) {
            ctx.xref_seen = true;
            v.status      = ValidationStatus::Accept;
            v.confidence  = 0.88;
            v.reason      = "contains xref/trailer";
            ctx.add_accepted(candidate.size());
        } else if (has_obj || has_stream) {
            ctx.obj_seen = true;
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.78;
            v.reason     = "contains PDF object/stream tokens";
            ctx.add_accepted(candidate.size());
        } else if (ratio >= 0.85) {
            // Mostly text: could be content stream / metadata.
            v.status     = ValidationStatus::Maybe;
            v.confidence = 0.45;
            v.reason     = "high printable-ASCII ratio, no PDF tokens";
        } else {
            // Could be the inside of a binary stream (image, font).
            // PDFs do contain such blobs, so we don't outright reject.
            v.status     = ValidationStatus::Maybe;
            v.confidence = 0.30;
            v.reason     = "binary fragment (possible embedded stream)";
        }
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const PdfContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        h.note = ctx.xref_seen
            ? "expecting trailer / %%EOF"
            : (ctx.obj_seen ? "expecting more objects or xref" : "expecting first object");
        return h;
    }
};

// -----------------------------------------------------------------------------
//  PdfPlugin glue
// -----------------------------------------------------------------------------
const Signatures& PdfPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;

        Signature h;
        h.pattern           = str_to_bytes(kHeaderTag);
        h.offset_from_start = 0;
        h.label             = "%PDF-";
        sig.headers.push_back(std::move(h));

        Signature f;
        f.pattern = str_to_bytes(kEofTag);
        f.label   = "%%EOF";
        sig.footers.push_back(std::move(f));

        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> PdfPlugin::make_carver() {
    return std::make_unique<PdfCarver>();
}

std::unique_ptr<IFileParser> PdfPlugin::make_parser() {
    return std::make_unique<PdfParser>();
}

} // namespace DataRecovery::plugins::pdf

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so PdfPlugin resolves
//  unqualified inside the macro's token-pasted name.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::pdf {
DATARECOVERY_REGISTER_PLUGIN(PdfPlugin)
} // namespace DataRecovery::plugins::pdf
