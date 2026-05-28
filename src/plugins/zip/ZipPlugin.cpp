// =============================================================================
//  DataRecovery/plugins/zip/ZipPlugin.cpp
//
//  Generic ZIP carver. Confidence is intentionally lower than docx/xlsx/pptx
//  so that those more-specific OOXML carvers win when their content paths
//  are present. If none of them claims it, this plugin recovers the file as
//  a plain .zip.
// =============================================================================
#include "DataRecovery/plugins/zip/ZipPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/ZipWalker.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::zip {

namespace {
using shared::ZipWalker;
std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}
} // namespace

class ZipContext final : public ParserContext {
public:
    bool eocd_seen = false; std::uint64_t lfh_count = 0;
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class ZipCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 30; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "zip";
        if (!ZipWalker::is_lfh(buf)) return r;
        const auto info = ZipWalker::parse_lfh(buf);
        if (!info.ok) {
            r.hit = true; r.confidence = 0.55; r.consumed = 30;
            return r;
        }
        // Drop confidence if ANY LFH in this header buffer has an OOXML
        // tree prefix - the more-specific docx / xlsx / pptx carvers
        // should claim the file in that case. We scan the whole buffer
        // because OOXML files always start with [Content_Types].xml,
        // [_rels/.rels], etc., and the ppt/word/xl entries come further in.
        constexpr std::string_view kOoxml[] = {"word/", "xl/", "ppt/"};
        for (auto& p : kOoxml) {
            if (ZipWalker::any_lfh_with_path_prefix(buf, p)) {
                r.hit = true; r.confidence = 0.40; r.consumed = info.header_bytes;
                return r;
            }
        }
        r.hit = true; r.confidence = 0.80; r.consumed = info.header_bytes;
        return r;
    }
    std::optional<std::uint64_t> predict_size(ByteView b) noexcept override {
        auto s = ZipWalker::predict_size_via_eocd(b);
        return s ? std::optional<std::uint64_t>(s) : std::nullopt;
    }
};

class ZipParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<ZipContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (!ZipWalker::is_lfh(hdr)) return Status::InvalidArgument;
        auto& c = static_cast<ZipContext&>(base);
        c.add_accepted(hdr.size()); ++c.lfh_count;
        if (ZipWalker::predict_size_via_eocd(hdr) > 0) { c.eocd_seen = true; c.mark_complete(); }
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<ZipContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();

        if (const auto eocd_end = ZipWalker::predict_size_via_eocd(buf); eocd_end > 0) {
            v.status = ValidationStatus::Accept; v.confidence = 0.95;
            v.consumed = static_cast<std::size_t>(eocd_end);
            v.reason = "EOCD"; c.eocd_seen = true; c.add_accepted(eocd_end); c.mark_complete();
            return v;
        }
        if (ZipWalker::is_lfh(buf))    { ++c.lfh_count;
            v.status = ValidationStatus::Accept; v.confidence = 0.80;
            v.reason = "LFH"; c.add_accepted(buf.size()); return v; }
        if (ZipWalker::is_central(buf)) {
            v.status = ValidationStatus::Accept; v.confidence = 0.85;
            v.reason = "central directory"; c.add_accepted(buf.size()); return v; }
        v.status = ValidationStatus::Maybe; v.confidence = 0.30;
        v.reason = "opaque (deflate payload?)";
        return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& ZipPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h; h.pattern = str_to_bytes("PK\x03\x04"); h.label="PK_LFH";
        sig.headers.push_back(std::move(h));
        Signature f; f.pattern = str_to_bytes("PK\x05\x06"); f.label="PK_EOCD";
        sig.footers.push_back(std::move(f));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> ZipPlugin::make_carver() { return std::make_unique<ZipCarver>(); }
std::unique_ptr<IFileParser> ZipPlugin::make_parser() { return std::make_unique<ZipParser>(); }

} // namespace DataRecovery::plugins::zip

namespace DataRecovery::plugins::zip {
DATARECOVERY_REGISTER_PLUGIN(ZipPlugin)
} // namespace
