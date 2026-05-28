// =============================================================================
//  DataRecovery/plugins/gif/GifPlugin.cpp
//
//  GIF: starts with "GIF87a" or "GIF89a"; ends with the single-byte trailer
//  0x3B. Block markers: 0x2C (image), 0x21 (extension), 0x3B (trailer).
// =============================================================================
#include "DataRecovery/plugins/gif/GifPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::gif {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

bool starts_with_gif(ByteView buf, std::string& subtype_out) noexcept {
    if (buf.size() < 6) return false;
    if (buf[0]==byte{'G'} && buf[1]==byte{'I'} && buf[2]==byte{'F'}
        && buf[3]==byte{'8'}) {
        if (buf[4]==byte{'7'} && buf[5]==byte{'a'}) { subtype_out = "gif:87a"; return true; }
        if (buf[4]==byte{'9'} && buf[5]==byte{'a'}) { subtype_out = "gif:89a"; return true; }
    }
    return false;
}

bool contains_trailer(ByteView buf) noexcept {
    // Conservative: just look for any 0x3B byte. False positives are likely
    // mid-LZW, which is fine - the parser uses it as a "MAYBE complete" hint.
    for (auto b : buf) if (static_cast<unsigned char>(b) == 0x3B) return true;
    return false;
}

bool has_block_marker(ByteView buf) noexcept {
    for (auto b : buf) {
        const auto c = static_cast<unsigned char>(b);
        if (c == 0x2C || c == 0x21) return true;
    }
    return false;
}

} // namespace

class GifContext final : public ParserContext {
public:
    bool trailer_seen = false;
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class GifCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 6; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "gif";
        std::string sub;
        if (!starts_with_gif(buf, sub)) return r;
        r.hit = true; r.confidence = 0.95; r.consumed = 6;
        r.detected_subtype = std::move(sub);
        return r;
    }
};

class GifParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<GifContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        std::string sub;
        if (!starts_with_gif(hdr, sub)) return Status::InvalidArgument;
        auto& c = static_cast<GifContext&>(base);
        c.add_accepted(hdr.size());
        if (contains_trailer(hdr)) { c.trailer_seen = true; c.mark_complete(); }
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<GifContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        if (has_block_marker(buf)) {
            v.status = ValidationStatus::Accept; v.confidence = 0.75;
            v.reason = "GIF block marker"; c.add_accepted(buf.size());
            // Don't auto-complete on 0x3B alone - too many false positives
            // mid-LZW; only trust trailer when accompanied by end-of-stream.
            return v;
        }
        v.status = ValidationStatus::Maybe; v.confidence = 0.40;
        v.reason = "opaque (likely LZW data)";
        return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& GifPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h1; h1.pattern = str_to_bytes("GIF87a"); h1.label = "GIF87a";
        sig.headers.push_back(std::move(h1));
        Signature h2; h2.pattern = str_to_bytes("GIF89a"); h2.label = "GIF89a";
        sig.headers.push_back(std::move(h2));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> GifPlugin::make_carver() { return std::make_unique<GifCarver>(); }
std::unique_ptr<IFileParser> GifPlugin::make_parser() { return std::make_unique<GifParser>(); }

} // namespace DataRecovery::plugins::gif

namespace DataRecovery::plugins::gif {
DATARECOVERY_REGISTER_PLUGIN(GifPlugin)
} // namespace
