// =============================================================================
//  DataRecovery/plugins/css/CssPlugin.cpp
//
//  CSS has no canonical magic bytes. We use a few "@" at-rules as low-
//  confidence header markers; the parser then validates by printable-text
//  ratio plus brace-density heuristics.
// =============================================================================
#include "DataRecovery/plugins/css/CssPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::css {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

bool starts_with(ByteView buf, std::string_view s) noexcept {
    if (buf.size() < s.size()) return false;
    return std::memcmp(buf.data(), s.data(), s.size()) == 0;
}

struct CssScore { double printable_ratio = 0.0; std::size_t braces = 0; std::size_t colons = 0; };

CssScore score_buffer(ByteView buf) noexcept {
    CssScore s;
    if (buf.empty()) return s;
    std::size_t printable = 0;
    for (auto b : buf) {
        const auto c = static_cast<unsigned char>(b);
        if ((c >= 0x20 && c <= 0x7E) || c == '\r' || c == '\n' || c == '\t') ++printable;
        if (c == '{' || c == '}') ++s.braces;
        if (c == ':') ++s.colons;
    }
    s.printable_ratio = double(printable) / double(buf.size());
    return s;
}

} // namespace

class CssContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class CssCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "css";
        // Weak anchors: @charset / @import / @media at offset 0.
        if (starts_with(buf, "@charset")
         || starts_with(buf, "@import")
         || starts_with(buf, "@media")
         || starts_with(buf, "@font-face")) {
            const CssScore s = score_buffer(buf);
            if (s.printable_ratio < 0.85) return r;
            r.hit = true; r.confidence = 0.55;
            r.consumed = 8; return r;
        }
        return r;
    }
};

class CssParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<CssContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        const CssScore s = score_buffer(hdr);
        if (s.printable_ratio < 0.85) return Status::InvalidArgument;
        auto& c = static_cast<CssContext&>(base);
        c.add_accepted(hdr.size());
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<CssContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        const CssScore s = score_buffer(buf);
        if (s.printable_ratio < 0.80) {
            v.status = ValidationStatus::Reject; v.reason = "low printable ratio"; return v;
        }
        if (s.braces == 0 && s.colons == 0) {
            v.status = ValidationStatus::Maybe; v.confidence = 0.40;
            v.reason = "text without CSS tokens"; return v;
        }
        v.status = ValidationStatus::Accept; v.confidence = 0.65;
        v.reason = "css-shaped text"; c.add_accepted(buf.size());
        return v;
    }
    bool is_complete(const ParserContext& /*base*/) noexcept override { return false; }
};

const Signatures& CssPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        // Low-confidence anchors. The carver re-checks via score_buffer.
        Signature h1; h1.pattern = str_to_bytes("@charset"); h1.label = "@charset";
        sig.headers.push_back(std::move(h1));
        Signature h2; h2.pattern = str_to_bytes("@import");  h2.label = "@import";
        sig.headers.push_back(std::move(h2));
        Signature h3; h3.pattern = str_to_bytes("@media");   h3.label = "@media";
        sig.headers.push_back(std::move(h3));
        Signature h4; h4.pattern = str_to_bytes("@font-face"); h4.label = "@font-face";
        sig.headers.push_back(std::move(h4));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> CssPlugin::make_carver() { return std::make_unique<CssCarver>(); }
std::unique_ptr<IFileParser> CssPlugin::make_parser() { return std::make_unique<CssParser>(); }

} // namespace DataRecovery::plugins::css

namespace DataRecovery::plugins::css {
DATARECOVERY_REGISTER_PLUGIN(CssPlugin)
} // namespace
