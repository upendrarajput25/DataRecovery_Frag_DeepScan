// =============================================================================
//  DataRecovery/plugins/msg/MsgPlugin.cpp
//
//  Outlook message. OLE2/CFBF container; the distinctive markers are the MAPI
//  property streams "__substg1.0_*" and "__properties_version1.0". Walks the
//  compound file via OleWalker.
// =============================================================================
#include "DataRecovery/plugins/msg/MsgPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/OleWalker.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::msg {

namespace {

using shared::OleWalker;

const unsigned char kOlecf[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};

std::vector<byte> olecf_pattern() {
    std::vector<byte> r; r.reserve(8);
    for (unsigned char c : kOlecf) r.push_back(static_cast<byte>(c));
    return r;
}

bool is_msg(ByteView buf, const OleWalker::Header& h) noexcept {
    return OleWalker::has_stream_prefix(buf, h, "__substg1.0_")
        || OleWalker::has_stream_prefix(buf, h, "__properties_version1.0")
        || OleWalker::has_stream_prefix(buf, h, "__recip_version1.0");
}

} // namespace

class MsgContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s)  noexcept { expected_size_ = s; }
};

class MsgCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 8; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "msg";
        if (!OleWalker::is_olecf(buf)) return r;

        const auto h = OleWalker::parse_header(buf);
        if (!h.ok) {
            r.hit = true; r.confidence = 0.45; r.consumed = 8;
            r.detected_subtype = "msg:olecf";
            return r;
        }
        if (is_msg(buf, h)) {
            r.hit = true; r.confidence = 0.90; r.consumed = 8;
            r.detected_subtype = "msg:mapi";
            return r;
        }
        r.hit = true; r.confidence = 0.45; r.consumed = 8;
        r.detected_subtype = "msg:olecf";
        return r;
    }
};

class MsgParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<MsgContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView hdr,
                            std::uint64_t /*abs_offset*/) override {
        if (!OleWalker::is_olecf(hdr)) return Status::InvalidArgument;
        auto& c = static_cast<MsgContext&>(base);
        c.add_accepted(hdr.size());
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView buf,
                                 std::uint64_t /*abs_offset*/) override {
        auto& c = static_cast<MsgContext&>(base);
        Validation v;
        v.consumed       = buf.size();
        v.logical_offset = c.accepted_bytes();

        const auto h = OleWalker::parse_header(buf);
        if (h.ok && is_msg(buf, h)) {
            v.status = ValidationStatus::Accept; v.confidence = 0.70;
            v.reason = "OLE directory (MAPI property streams)";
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

const Signatures& MsgPlugin::signatures() const noexcept {
    static const Signatures s = []{
        Signatures sig;
        Signature h; h.pattern = olecf_pattern(); h.label = "OLECF";
        sig.headers.push_back(std::move(h));
        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> MsgPlugin::make_carver() { return std::make_unique<MsgCarver>(); }
std::unique_ptr<IFileParser> MsgPlugin::make_parser() { return std::make_unique<MsgParser>(); }

} // namespace DataRecovery::plugins::msg

namespace DataRecovery::plugins::msg {
DATARECOVERY_REGISTER_PLUGIN(MsgPlugin)
} // namespace DataRecovery::plugins::msg
