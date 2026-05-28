// =============================================================================
//  DataRecovery/plugins/webp/WebpPlugin.cpp
//  WebP = RIFF container with form-type "WEBP".
// =============================================================================
#include "DataRecovery/plugins/webp/WebpPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/RiffWalker.h"
#include "DataRecovery/utils/Logger.h"

namespace DataRecovery::plugins::webp {

namespace {
using shared::RiffWalker;
std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}
} // namespace

class WebpContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
    void set_expected(std::uint64_t s) noexcept { expected_size_ = s; }
};

class WebpCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 12; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "webp";
        if (!RiffWalker::is_form(buf, "WEBP")) return r;
        r.hit = true; r.confidence = 0.96; r.consumed = 12;
        const auto h = RiffWalker::parse_header(buf);
        if (h.ok) r.predicted_size = h.total_file_size;
        return r;
    }
    std::optional<std::uint64_t> predict_size(ByteView b) noexcept override {
        const auto h = RiffWalker::parse_header(b);
        return h.ok ? std::optional<std::uint64_t>(h.total_file_size) : std::nullopt;
    }
};

class WebpParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<WebpContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (!RiffWalker::is_form(hdr, "WEBP")) return Status::InvalidArgument;
        auto& c = static_cast<WebpContext&>(base);
        const auto h = RiffWalker::parse_header(hdr);
        if (h.ok) c.set_expected(h.total_file_size);
        c.add_accepted(hdr.size());
        if (h.ok && hdr.size() >= h.total_file_size) c.mark_complete();
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<WebpContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        // For RIFF, we follow declared size. Accept blocks that bring us closer.
        const std::uint64_t exp = c.expected_size();
        if (exp > 0) {
            const std::uint64_t need = (exp > c.accepted_bytes()) ? exp - c.accepted_bytes() : 0;
            const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(buf.size(), need));
            if (take == 0) {
                v.status = ValidationStatus::Maybe; v.confidence = 0.30;
                v.reason = "size already satisfied";
                return v;
            }
            v.status = ValidationStatus::Accept; v.confidence = 0.70;
            v.consumed = take; v.reason = "RIFF payload byte-count";
            c.add_accepted(take);
            if (c.accepted_bytes() >= exp) c.mark_complete();
            return v;
        }
        v.status = ValidationStatus::Maybe; v.confidence = 0.30;
        v.reason = "no declared size";
        return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& WebpPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        // RIFF + 4 bytes anything + "WEBP" - we use a RIFF marker at +0 and
        // a "WEBP" marker at +8. The plugin manager checks each independently
        // and a hit on EITHER is enough; the carver does the joint check.
        Signature h1; h1.pattern = str_to_bytes("RIFF"); h1.label = "RIFF";
        sig.headers.push_back(std::move(h1));
        Signature h2; h2.pattern = str_to_bytes("WEBP"); h2.offset_from_start = 8; h2.label = "WEBP@+8";
        sig.headers.push_back(std::move(h2));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> WebpPlugin::make_carver() { return std::make_unique<WebpCarver>(); }
std::unique_ptr<IFileParser> WebpPlugin::make_parser() { return std::make_unique<WebpParser>(); }

} // namespace DataRecovery::plugins::webp

namespace DataRecovery::plugins::webp {
DATARECOVERY_REGISTER_PLUGIN(WebpPlugin)
} // namespace
