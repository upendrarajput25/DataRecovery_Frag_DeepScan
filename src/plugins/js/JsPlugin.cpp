// =============================================================================
//  DataRecovery/plugins/js/JsPlugin.cpp
// =============================================================================
#include "DataRecovery/plugins/js/JsPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::js {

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

struct JsScore {
    double printable_ratio = 0.0;
    std::size_t braces = 0;
    std::size_t parens = 0;
    std::size_t semis  = 0;
};

JsScore score_buffer(ByteView buf) noexcept {
    JsScore s;
    if (buf.empty()) return s;
    std::size_t printable = 0;
    for (auto b : buf) {
        const auto c = static_cast<unsigned char>(b);
        if ((c >= 0x20 && c <= 0x7E) || c == '\r' || c == '\n' || c == '\t') ++printable;
        if (c == '{' || c == '}') ++s.braces;
        if (c == '(' || c == ')') ++s.parens;
        if (c == ';') ++s.semis;
    }
    s.printable_ratio = double(printable) / double(buf.size());
    return s;
}

} // namespace

class JsContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class JsCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "js";
        if (starts_with(buf, "\"use strict\"") || starts_with(buf, "'use strict'")
         || starts_with(buf, "import ")        || starts_with(buf, "export ")
         || starts_with(buf, "function ")      || starts_with(buf, "const ")
         || starts_with(buf, "let ")           || starts_with(buf, "var ")
         || starts_with(buf, "(function")      || starts_with(buf, "// ")
         || starts_with(buf, "/*")) {
            const JsScore s = score_buffer(buf);
            if (s.printable_ratio < 0.85) return r;
            r.hit = true; r.confidence = 0.50; r.consumed = 8;
            return r;
        }
        return r;
    }
};

class JsParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<JsContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        const JsScore s = score_buffer(hdr);
        if (s.printable_ratio < 0.85) return Status::InvalidArgument;
        auto& c = static_cast<JsContext&>(base);
        c.add_accepted(hdr.size());
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<JsContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        const JsScore s = score_buffer(buf);
        if (s.printable_ratio < 0.80) {
            v.status = ValidationStatus::Reject; v.reason = "low printable ratio"; return v;
        }
        if (s.braces + s.parens + s.semis == 0) {
            v.status = ValidationStatus::Maybe; v.confidence = 0.40;
            v.reason = "text without JS tokens"; return v;
        }
        v.status = ValidationStatus::Accept; v.confidence = 0.65;
        v.reason = "js-shaped text"; c.add_accepted(buf.size());
        return v;
    }
    bool is_complete(const ParserContext& /*base*/) noexcept override { return false; }
};

const Signatures& JsPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        // A handful of weak header anchors at offset 0.
        for (auto kw : { "\"use strict\"", "'use strict'", "import ", "export ",
                         "function ", "const ", "let ", "var ", "(function" }) {
            Signature h; h.pattern = str_to_bytes(kw); h.label = kw;
            sig.headers.push_back(std::move(h));
        }
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> JsPlugin::make_carver() { return std::make_unique<JsCarver>(); }
std::unique_ptr<IFileParser> JsPlugin::make_parser() { return std::make_unique<JsParser>(); }

} // namespace DataRecovery::plugins::js

namespace DataRecovery::plugins::js {
DATARECOVERY_REGISTER_PLUGIN(JsPlugin)
} // namespace
