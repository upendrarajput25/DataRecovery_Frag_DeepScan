// =============================================================================
//  DataRecovery/plugins/json/JsonPlugin.cpp
//
//  JSON detection: '{' or '[' as the first non-whitespace byte. Confidence
//  is intentionally low because '{' and '[' are common in many other
//  formats; the parser checks printable-text ratio + bracket balance to
//  weed out false positives.
// =============================================================================
#include "DataRecovery/plugins/json/JsonPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

namespace DataRecovery::plugins::json {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

bool first_nonspace_is_open_bracket(ByteView buf, char& out_kind) noexcept {
    for (auto b : buf) {
        const auto c = static_cast<unsigned char>(b);
        if (c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        if (c == '{') { out_kind = '{'; return true; }
        if (c == '[') { out_kind = '['; return true; }
        return false;
    }
    return false;
}

struct JsonScore { double printable_ratio = 0.0; int bracket_balance = 0; std::size_t quotes = 0; };

JsonScore score_buffer(ByteView buf) noexcept {
    JsonScore s;
    if (buf.empty()) return s;
    std::size_t printable = 0;
    int balance = 0;
    for (auto b : buf) {
        const auto c = static_cast<unsigned char>(b);
        if ((c >= 0x20 && c <= 0x7E) || c == '\r' || c == '\n' || c == '\t') ++printable;
        if (c == '{' || c == '[') ++balance;
        else if (c == '}' || c == ']') --balance;
        if (c == '"') ++s.quotes;
    }
    s.printable_ratio = double(printable) / double(buf.size());
    s.bracket_balance = balance;
    return s;
}

} // namespace

class JsonContext final : public ParserContext {
public:
    char  root_kind = '\0';        // '{' or '['
    int   running_balance = 0;
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class JsonCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 8; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "json";
        char kind = 0;
        if (!first_nonspace_is_open_bracket(buf, kind)) return r;
        const JsonScore s = score_buffer(buf);
        if (s.printable_ratio < 0.90) return r;
        r.hit = true; r.confidence = 0.55;
        r.consumed = 1; r.detected_subtype = (kind == '{') ? "json:object" : "json:array";
        return r;
    }
};

class JsonParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<JsonContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        char kind = 0;
        if (!first_nonspace_is_open_bracket(hdr, kind)) return Status::InvalidArgument;
        auto& c = static_cast<JsonContext&>(base);
        c.root_kind = kind;
        const JsonScore s = score_buffer(hdr);
        c.running_balance += s.bracket_balance;
        c.add_accepted(hdr.size());
        if (c.running_balance == 0 && s.bracket_balance != 0) c.mark_complete();
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<JsonContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        const JsonScore s = score_buffer(buf);
        if (s.printable_ratio < 0.85) {
            v.status = ValidationStatus::Reject; v.reason = "non-text"; return v;
        }
        c.running_balance += s.bracket_balance;
        v.status = ValidationStatus::Accept; v.confidence = 0.65;
        v.reason = "printable-text fragment with brackets/quotes";
        c.add_accepted(buf.size());
        if (c.running_balance == 0) c.mark_complete();
        return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& JsonPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h1; h1.pattern = str_to_bytes("{"); h1.label = "json-object";
        sig.headers.push_back(std::move(h1));
        Signature h2; h2.pattern = str_to_bytes("["); h2.label = "json-array";
        sig.headers.push_back(std::move(h2));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> JsonPlugin::make_carver() { return std::make_unique<JsonCarver>(); }
std::unique_ptr<IFileParser> JsonPlugin::make_parser() { return std::make_unique<JsonParser>(); }

} // namespace DataRecovery::plugins::json

namespace DataRecovery::plugins::json {
DATARECOVERY_REGISTER_PLUGIN(JsonPlugin)
} // namespace
