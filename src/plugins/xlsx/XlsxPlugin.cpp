// =============================================================================
//  DataRecovery/plugins/xlsx/XlsxPlugin.cpp
//  XLSX = ZIP container with an "xl/" content tree.
// =============================================================================
#include "DataRecovery/plugins/xlsx/XlsxPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/ZipWalker.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::xlsx {

namespace {
using shared::ZipWalker;
std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}
constexpr std::string_view kPathPrefix = "xl/";
} // namespace

class XlsxContext final : public ParserContext {
public:
    bool eocd_seen = false; bool xl_seen = false;
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class XlsxCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 32; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "xlsx";
        if (!ZipWalker::is_lfh(buf)) return r;
        const auto info = ZipWalker::parse_lfh(buf);
        if (info.ok && info.fname.size() >= kPathPrefix.size()
            && std::memcmp(info.fname.data(), kPathPrefix.data(), kPathPrefix.size()) == 0) {
            r.hit = true; r.confidence = 0.92; r.consumed = info.header_bytes;
            return r;
        }
        if (ZipWalker::any_lfh_with_path_prefix(buf, kPathPrefix)) {
            r.hit = true; r.confidence = 0.78; r.consumed = 30;
            return r;
        }
        return r;
    }
    std::optional<std::uint64_t> predict_size(ByteView b) noexcept override {
        auto s = ZipWalker::predict_size_via_eocd(b);
        return s ? std::optional<std::uint64_t>(s) : std::nullopt;
    }
};

class XlsxParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<XlsxContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (!ZipWalker::is_lfh(hdr)) return Status::InvalidArgument;
        auto& c = static_cast<XlsxContext&>(base);
        c.add_accepted(hdr.size());
        if (ZipWalker::any_lfh_with_path_prefix(hdr, kPathPrefix)) c.xl_seen = true;
        if (ZipWalker::predict_size_via_eocd(hdr) > 0) { c.eocd_seen = true; c.mark_complete(); }
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<XlsxContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        if (const auto eocd_end = ZipWalker::predict_size_via_eocd(buf); eocd_end > 0) {
            v.status = ValidationStatus::Accept; v.confidence = 0.95;
            v.consumed = static_cast<std::size_t>(eocd_end);
            v.reason = "EOCD"; c.eocd_seen = true; c.add_accepted(eocd_end); c.mark_complete();
            return v;
        }
        if (ZipWalker::any_lfh_with_path_prefix(buf, kPathPrefix)) {
            v.status = ValidationStatus::Accept; v.confidence = 0.85;
            v.reason = "xl/ LFH"; c.xl_seen = true; c.add_accepted(buf.size());
            return v;
        }
        if (ZipWalker::is_lfh(buf) || ZipWalker::is_central(buf)) {
            v.status = ValidationStatus::Accept; v.confidence = 0.70;
            v.reason = "LFH or CDFH"; c.add_accepted(buf.size());
            return v;
        }
        v.status = ValidationStatus::Maybe; v.confidence = 0.30;
        v.reason = "opaque (compressed payload?)";
        return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& XlsxPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h; h.pattern = str_to_bytes("PK\x03\x04"); h.label="PK_LFH";
        sig.headers.push_back(std::move(h));
        Signature f; f.pattern = str_to_bytes("PK\x05\x06"); f.label="PK_EOCD";
        sig.footers.push_back(std::move(f));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> XlsxPlugin::make_carver() { return std::make_unique<XlsxCarver>(); }
std::unique_ptr<IFileParser> XlsxPlugin::make_parser() { return std::make_unique<XlsxParser>(); }

} // namespace DataRecovery::plugins::xlsx

namespace DataRecovery::plugins::xlsx {
DATARECOVERY_REGISTER_PLUGIN(XlsxPlugin)
} // namespace
