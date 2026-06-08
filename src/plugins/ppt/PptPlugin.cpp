// =============================================================================
//  DataRecovery/plugins/ppt/PptPlugin.cpp
//
//  PowerPoint 97-2003. OLE2/CFBF container; the distinctive marker is a
//  "PowerPoint Document" stream. Walks the compound file via OleWalker.
// =============================================================================
#include "DataRecovery/plugins/ppt/PptPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/OleWalker.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::ppt {

namespace {

using shared::OleWalker;

const unsigned char kOlecf[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};

std::vector<byte> olecf_pattern() {
    std::vector<byte> r; r.reserve(8);
    for (unsigned char c : kOlecf) r.push_back(static_cast<byte>(c));
    return r;
}

bool is_ppt(ByteView buf, const OleWalker::Header& h) noexcept {
    return OleWalker::has_stream(buf, h, "PowerPoint Document");
}

} // namespace

class PptContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s)  noexcept { expected_size_ = s; }
};

class PptCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 8; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "ppt";
        if (!OleWalker::is_olecf(buf)) return r;

        const auto h = OleWalker::parse_header(buf);
        if (!h.ok) {
            r.hit = true; r.confidence = 0.45; r.consumed = 8;
            r.detected_subtype = "ppt:olecf";
            return r;
        }
        if (is_ppt(buf, h)) {
            r.hit = true; r.confidence = 0.90; r.consumed = 8;
            r.detected_subtype = "ppt:PowerPoint Document";
            return r;
        }
        r.hit = true; r.confidence = 0.45; r.consumed = 8;
        r.detected_subtype = "ppt:olecf";
        return r;
    }
};

class PptParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<PptContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView hdr,
                            std::uint64_t /*abs_offset*/) override {
        if (!OleWalker::is_olecf(hdr)) return Status::InvalidArgument;
        auto& c = static_cast<PptContext&>(base);
        c.add_accepted(hdr.size());
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView buf,
                                 std::uint64_t /*abs_offset*/) override {
        auto& c = static_cast<PptContext&>(base);
        Validation v;
        v.consumed       = buf.size();
        v.logical_offset = c.accepted_bytes();

        const auto h = OleWalker::parse_header(buf);
        if (h.ok && is_ppt(buf, h)) {
            v.status = ValidationStatus::Accept; v.confidence = 0.70;
            v.reason = "OLE directory (PowerPoint Document)";
            c.add_accepted(buf.size());
            return v;
        }
        v.status = ValidationStatus::Maybe; v.confidence = 0.40;
        v.reason = "opaque OLE FAT/MiniFAT sector";
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }
};

const Signatures& PptPlugin::signatures() const noexcept {
    static const Signatures s = []{
        Signatures sig;
        Signature h; h.pattern = olecf_pattern(); h.label = "OLECF";
        sig.headers.push_back(std::move(h));
        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> PptPlugin::make_carver() { return std::make_unique<PptCarver>(); }
std::unique_ptr<IFileParser> PptPlugin::make_parser() { return std::make_unique<PptParser>(); }

} // namespace DataRecovery::plugins::ppt

namespace DataRecovery::plugins::ppt {
DATARECOVERY_REGISTER_PLUGIN(PptPlugin)
} // namespace DataRecovery::plugins::ppt
