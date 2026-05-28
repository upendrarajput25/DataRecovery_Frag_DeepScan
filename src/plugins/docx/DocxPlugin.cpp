// =============================================================================
//  DataRecovery/plugins/docx/DocxPlugin.cpp
//
//  DOCX = ZIP container with a "word/" content tree. We share the ZIP
//  scanning logic with the xlsx and pptx plugins (and the raw zip plugin)
//  via DataRecovery::plugins::shared::ZipWalker.
// =============================================================================
#include "DataRecovery/plugins/docx/DocxPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/ZipWalker.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <cstring>

namespace DataRecovery::plugins::docx {

namespace {

using shared::ZipWalker;

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

constexpr std::string_view kPathPrefix = "word/";

} // namespace

class DocxContext final : public ParserContext {
public:
    bool   eocd_seen   = false;
    bool   word_seen   = false;
    void   add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void   mark_complete() noexcept { complete_ = true; }
    void   set_expected(std::uint64_t s) noexcept { expected_size_ = s; }
};

class DocxCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 32; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "docx";
        if (!ZipWalker::is_lfh(buf)) return r;

        // Peek the first LFH; if its filename starts with "word/", we're confident.
        const auto info = ZipWalker::parse_lfh(buf);
        if (info.ok && info.fname.size() >= kPathPrefix.size()
            && std::memcmp(info.fname.data(), kPathPrefix.data(),
                           kPathPrefix.size()) == 0) {
            r.hit = true; r.confidence = 0.92;
            r.consumed = info.header_bytes;
            return r;
        }
        // OOXML files often start with [Content_Types].xml; scan deeper.
        if (ZipWalker::any_lfh_with_path_prefix(buf, kPathPrefix)) {
            r.hit = true; r.confidence = 0.78;
            r.consumed = 30;
            return r;
        }
        // Could be a generic ZIP - leave it for the zip plugin.
        return r;
    }
    std::optional<std::uint64_t> predict_size(ByteView header_bytes) noexcept override {
        const std::uint64_t s = ZipWalker::predict_size_via_eocd(header_bytes);
        if (s == 0) return std::nullopt;
        return s;
    }
};

class DocxParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<DocxContext>();
    }
    Status seed_with_header(ParserContext& base, ByteView hdr,
                            std::uint64_t /*off*/) override {
        if (!ZipWalker::is_lfh(hdr)) return Status::InvalidArgument;
        auto& c = static_cast<DocxContext&>(base);
        c.add_accepted(hdr.size());
        if (ZipWalker::any_lfh_with_path_prefix(hdr, kPathPrefix)) c.word_seen = true;
        if (ZipWalker::predict_size_via_eocd(hdr) > 0) {
            c.eocd_seen = true; c.mark_complete();
        }
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf,
                                 std::uint64_t /*off*/) override {
        auto& c = static_cast<DocxContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();

        const std::uint64_t eocd_end = ZipWalker::predict_size_via_eocd(buf);
        const bool eocd     = eocd_end > 0;
        const bool central  = ZipWalker::is_central(buf);
        const bool any_lfh  = ZipWalker::is_lfh(buf);
        const bool wordhit  = ZipWalker::any_lfh_with_path_prefix(buf, kPathPrefix);

        if (eocd) {
            v.status = ValidationStatus::Accept; v.confidence = 0.95;
            v.consumed = static_cast<std::size_t>(eocd_end);
            v.reason = "EOCD found (ZIP tail)";
            c.eocd_seen = true; c.add_accepted(eocd_end); c.mark_complete();
            return v;
        }
        if (wordhit) {
            v.status = ValidationStatus::Accept; v.confidence = 0.85;
            v.reason = "word/ LFH"; c.word_seen = true; c.add_accepted(buf.size());
            return v;
        }
        if (any_lfh || central) {
            v.status = ValidationStatus::Accept; v.confidence = 0.70;
            v.reason = "LFH or CDFH"; c.add_accepted(buf.size());
            return v;
        }
        // Inside a deflate stream / payload - opaque, accept on faith.
        v.status = ValidationStatus::Maybe; v.confidence = 0.30;
        v.reason = "opaque (likely compressed payload)";
        return v;
    }
    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }
};

const Signatures& DocxPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h; h.pattern = str_to_bytes("PK\x03\x04"); h.label="PK_LFH";
        sig.headers.push_back(std::move(h));
        Signature f; f.pattern = str_to_bytes("PK\x05\x06"); f.label="PK_EOCD";
        sig.footers.push_back(std::move(f));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> DocxPlugin::make_carver() { return std::make_unique<DocxCarver>(); }
std::unique_ptr<IFileParser> DocxPlugin::make_parser() { return std::make_unique<DocxParser>(); }

} // namespace DataRecovery::plugins::docx

namespace DataRecovery::plugins::docx {
DATARECOVERY_REGISTER_PLUGIN(DocxPlugin)
} // namespace
