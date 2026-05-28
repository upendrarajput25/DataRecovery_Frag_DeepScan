// =============================================================================
//  DataRecovery/plugins/avi/AviPlugin.cpp
//  AVI = RIFF container with form-type "AVI " (note trailing space).
// =============================================================================
#include "DataRecovery/plugins/avi/AviPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/RiffWalker.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>

namespace DataRecovery::plugins::avi {

namespace {
using shared::RiffWalker;
std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}
} // namespace

class AviContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
    void set_expected(std::uint64_t s) noexcept { expected_size_ = s; }
};

class AviCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 12; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "avi";
        if (!RiffWalker::is_form(buf, "AVI ")) return r;
        r.hit = true; r.confidence = 0.95; r.consumed = 12;
        const auto h = RiffWalker::parse_header(buf);
        if (h.ok) r.predicted_size = h.total_file_size;
        return r;
    }
    std::optional<std::uint64_t> predict_size(ByteView b) noexcept override {
        const auto h = RiffWalker::parse_header(b);
        return h.ok ? std::optional<std::uint64_t>(h.total_file_size) : std::nullopt;
    }
};

class AviParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<AviContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (!RiffWalker::is_form(hdr, "AVI ")) return Status::InvalidArgument;
        auto& c = static_cast<AviContext&>(base);
        const auto h = RiffWalker::parse_header(hdr);
        if (h.ok) c.set_expected(h.total_file_size);
        c.add_accepted(hdr.size());
        if (h.ok && hdr.size() >= h.total_file_size) c.mark_complete();
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<AviContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        const std::uint64_t exp = c.expected_size();
        if (exp > 0) {
            const std::uint64_t need = (exp > c.accepted_bytes()) ? exp - c.accepted_bytes() : 0;
            const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(buf.size(), need));
            if (take == 0) {
                v.status = ValidationStatus::Maybe; v.confidence = 0.30;
                v.reason = "size already satisfied"; return v;
            }
            v.status = ValidationStatus::Accept; v.confidence = 0.70;
            v.consumed = take; v.reason = "RIFF byte-count";
            c.add_accepted(take);
            if (c.accepted_bytes() >= exp) c.mark_complete();
            return v;
        }
        v.status = ValidationStatus::Maybe; v.confidence = 0.30;
        v.reason = "no declared size"; return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& AviPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h1; h1.pattern = str_to_bytes("RIFF"); h1.label = "RIFF";
        sig.headers.push_back(std::move(h1));
        Signature h2; h2.pattern = str_to_bytes("AVI "); h2.offset_from_start = 8; h2.label = "AVI@+8";
        sig.headers.push_back(std::move(h2));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> AviPlugin::make_carver() { return std::make_unique<AviCarver>(); }
std::unique_ptr<IFileParser> AviPlugin::make_parser() { return std::make_unique<AviParser>(); }

} // namespace DataRecovery::plugins::avi

namespace DataRecovery::plugins::avi {
DATARECOVERY_REGISTER_PLUGIN(AviPlugin)
} // namespace
