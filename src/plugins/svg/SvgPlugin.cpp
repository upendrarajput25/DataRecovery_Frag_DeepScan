// =============================================================================
//  DataRecovery/plugins/svg/SvgPlugin.cpp
//
//  SVG: an XML document whose root is <svg>. Detection trades off:
//   - "<?xml" + later "<svg" within the first ~512 bytes  -> high confidence
//   - direct "<svg" at offset 0                            -> high confidence
//   - "<?xml" only                                          -> medium (could be other XML)
//  Completion: presence of "</svg>" in a fragment.
// =============================================================================
#include "DataRecovery/plugins/svg/SvgPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <cstring>

namespace DataRecovery::plugins::svg {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

bool contains(ByteView buf, std::string_view s) noexcept {
    if (buf.size() < s.size()) return false;
    const auto* bp = reinterpret_cast<const char*>(buf.data());
    return std::search(bp, bp + buf.size(), s.begin(), s.end()) != (bp + buf.size());
}

bool starts_with_ci(ByteView buf, std::string_view s) noexcept {
    if (buf.size() < s.size()) return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const auto a = static_cast<char>(buf[i]);
        const auto la = (a >= 'A' && a <= 'Z') ? char(a - 'A' + 'a') : a;
        const auto lb = (s[i] >= 'A' && s[i] <= 'Z') ? char(s[i] - 'A' + 'a') : s[i];
        if (la != lb) return false;
    }
    return true;
}

} // namespace

class SvgContext final : public ParserContext {
public:
    bool close_seen = false;
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class SvgCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 8; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "svg";
        if (starts_with_ci(buf, "<svg")) {
            r.hit = true; r.confidence = 0.92; r.consumed = 4;
            r.detected_subtype = "svg:bare"; return r;
        }
        if (starts_with_ci(buf, "<?xml")) {
            // Only confident if "<svg" appears in the early window.
            const std::size_t window = std::min<std::size_t>(buf.size(), 1024);
            if (contains(ByteView(buf.data(), window), "<svg")) {
                r.hit = true; r.confidence = 0.90; r.consumed = 5;
                r.detected_subtype = "svg:xml-prolog"; return r;
            }
        }
        return r;
    }
};

class SvgParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<SvgContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        const bool ok = starts_with_ci(hdr, "<svg") || starts_with_ci(hdr, "<?xml");
        if (!ok) return Status::InvalidArgument;
        auto& c = static_cast<SvgContext&>(base);
        c.add_accepted(hdr.size());
        if (contains(hdr, "</svg>")) { c.close_seen = true; c.mark_complete(); }
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<SvgContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        if (contains(buf, "</svg>")) {
            v.status = ValidationStatus::Accept; v.confidence = 0.95;
            v.reason = "</svg> tail"; c.close_seen = true; c.add_accepted(buf.size()); c.mark_complete();
            return v;
        }
        // Mostly printable text + at least one tag-like pattern -> ACCEPT.
        std::size_t printable = 0; std::size_t lt = 0;
        for (auto b : buf) {
            const auto u = static_cast<unsigned char>(b);
            if ((u >= 0x20 && u <= 0x7E) || u == '\r' || u == '\n' || u == '\t') ++printable;
            if (u == '<') ++lt;
        }
        const double pr = buf.empty() ? 0.0 : double(printable) / double(buf.size());
        if (pr >= 0.85 && lt > 0) {
            v.status = ValidationStatus::Accept; v.confidence = 0.72;
            v.reason = "XML-shaped text"; c.add_accepted(buf.size());
            return v;
        }
        if (pr >= 0.85) {
            v.status = ValidationStatus::Maybe; v.confidence = 0.45;
            v.reason = "text with no tags"; return v;
        }
        v.status = ValidationStatus::Reject; v.confidence = 0.0;
        v.reason = "non-text fragment"; return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& SvgPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h1; h1.pattern = str_to_bytes("<svg"); h1.label = "<svg";
        sig.headers.push_back(std::move(h1));
        Signature h2; h2.pattern = str_to_bytes("<?xml"); h2.label = "<?xml";
        sig.headers.push_back(std::move(h2));
        Signature f; f.pattern = str_to_bytes("</svg>"); f.label = "</svg>";
        sig.footers.push_back(std::move(f));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> SvgPlugin::make_carver() { return std::make_unique<SvgCarver>(); }
std::unique_ptr<IFileParser> SvgPlugin::make_parser() { return std::make_unique<SvgParser>(); }

} // namespace DataRecovery::plugins::svg

namespace DataRecovery::plugins::svg {
DATARECOVERY_REGISTER_PLUGIN(SvgPlugin)
} // namespace
