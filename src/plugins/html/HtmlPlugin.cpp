// =============================================================================
//  DataRecovery/plugins/html/HtmlPlugin.cpp
// =============================================================================
#include "DataRecovery/plugins/html/HtmlPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <cstring>

namespace DataRecovery::plugins::html {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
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

bool contains(ByteView buf, std::string_view s) noexcept {
    if (buf.size() < s.size()) return false;
    const auto* bp = reinterpret_cast<const char*>(buf.data());
    return std::search(bp, bp + buf.size(), s.begin(), s.end()) != (bp + buf.size());
}

bool contains_ci(ByteView buf, std::string_view s) noexcept {
    if (buf.size() < s.size()) return false;
    for (std::size_t i = 0; i + s.size() <= buf.size(); ++i) {
        bool ok = true;
        for (std::size_t k = 0; k < s.size(); ++k) {
            char a = static_cast<char>(buf[i + k]);
            if (a >= 'A' && a <= 'Z') a = char(a - 'A' + 'a');
            char b = s[k];
            if (b >= 'A' && b <= 'Z') b = char(b - 'A' + 'a');
            if (a != b) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

} // namespace

class HtmlContext final : public ParserContext {
public:
    bool close_seen = false;
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class HtmlCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 8; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "html";
        if (starts_with_ci(buf, "<!DOCTYPE html")) {
            r.hit = true; r.confidence = 0.93; r.consumed = 14;
            r.detected_subtype = "html:doctype"; return r;
        }
        if (starts_with_ci(buf, "<html")) {
            r.hit = true; r.confidence = 0.88; r.consumed = 5;
            r.detected_subtype = "html:bare"; return r;
        }
        return r;
    }
};

class HtmlParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<HtmlContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        const bool ok = starts_with_ci(hdr, "<!DOCTYPE html") || starts_with_ci(hdr, "<html");
        if (!ok) return Status::InvalidArgument;
        auto& c = static_cast<HtmlContext&>(base);
        c.add_accepted(hdr.size());
        if (contains_ci(hdr, "</html>")) { c.close_seen = true; c.mark_complete(); }
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<HtmlContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        if (contains_ci(buf, "</html>")) {
            v.status = ValidationStatus::Accept; v.confidence = 0.95;
            v.reason = "</html> tail"; c.close_seen = true; c.add_accepted(buf.size()); c.mark_complete();
            return v;
        }
        std::size_t printable = 0; std::size_t lt = 0;
        for (auto b : buf) {
            const auto u = static_cast<unsigned char>(b);
            if ((u >= 0x20 && u <= 0x7E) || u == '\r' || u == '\n' || u == '\t') ++printable;
            if (u == '<') ++lt;
        }
        const double pr = buf.empty() ? 0.0 : double(printable) / double(buf.size());
        if (pr >= 0.85 && lt > 0) {
            v.status = ValidationStatus::Accept; v.confidence = 0.72;
            v.reason = "tag-bearing text"; c.add_accepted(buf.size());
            return v;
        }
        if (pr >= 0.85) {
            v.status = ValidationStatus::Maybe; v.confidence = 0.45;
            v.reason = "text without tags"; return v;
        }
        v.status = ValidationStatus::Reject; v.confidence = 0.0;
        v.reason = "non-text fragment"; return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& HtmlPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h1; h1.pattern = str_to_bytes("<!DOCTYPE html"); h1.label = "doctype";
        sig.headers.push_back(std::move(h1));
        Signature h2; h2.pattern = str_to_bytes("<html"); h2.label = "<html";
        sig.headers.push_back(std::move(h2));
        Signature f; f.pattern = str_to_bytes("</html>"); f.label = "</html>";
        sig.footers.push_back(std::move(f));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> HtmlPlugin::make_carver() { return std::make_unique<HtmlCarver>(); }
std::unique_ptr<IFileParser> HtmlPlugin::make_parser() { return std::make_unique<HtmlParser>(); }

} // namespace DataRecovery::plugins::html

namespace DataRecovery::plugins::html {
DATARECOVERY_REGISTER_PLUGIN(HtmlPlugin)
} // namespace
