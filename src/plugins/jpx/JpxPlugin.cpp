// =============================================================================
//  DataRecovery/plugins/jpx/JpxPlugin.cpp
//
//  JPEG 2000 Extended. Identical container framing to .jp2 (12-byte JP2
//  signature box at +0, ftyp box at +12), distinguished by the major brand
//  "jpx " at +20. The parser walks JP2 boxes via the shared IsoBmffWalker and
//  completes on a jp2c codestream box.
// =============================================================================
#include "DataRecovery/plugins/jpx/JpxPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/IsoBmffWalker.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::jpx {

namespace {

using shared::IsoBmffWalker;

const unsigned char kJp2Sig[12] = {
    0x00, 0x00, 0x00, 0x0C, 'j', 'P', ' ', ' ', 0x0D, 0x0A, 0x87, 0x0A
};

std::string_view brand_at_20(ByteView buf) noexcept {
    if (buf.size() < 24) return {};
    const auto ftyp = IsoBmffWalker::parse_at(buf, 12);
    if (!ftyp.ok || ftyp.fourcc != "ftyp") return {};
    return std::string_view(reinterpret_cast<const char*>(buf.data() + 20), 4);
}

} // namespace

class JpxContext final : public ParserContext {
public:
    bool sig_seen  = false;
    bool ftyp_seen = false;
    bool jp2c_seen = false;

    std::uint64_t pending_payload_bytes = 0;
    std::string   pending_box_type;

    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t sz) noexcept { expected_size_ = sz; }
};

class JpxCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 24; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "jpx";
        if (buf.size() < 24) return r;
        if (!IsoBmffWalker::is_jp2_signature(buf)) return r;

        const std::string_view brand = brand_at_20(buf);
        if (brand.size() != 4) {
            r.hit = true; r.confidence = 0.45; r.consumed = 12;
            return r;
        }
        if (std::memcmp(brand.data(), "jpx ", 4) == 0) {
            r.hit = true; r.confidence = 0.93; r.consumed = 20;
            r.detected_subtype = "jpx:jpx ";
            return r;
        }
        // jp2 (or other) brand: cede to the jp2 plugin.
        r.hit = true; r.confidence = 0.40; r.consumed = 12;
        return r;
    }
};

class JpxParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<JpxContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (header_bytes.size() < 12) return Status::InvalidArgument;
        if (!IsoBmffWalker::is_jp2_signature(header_bytes)) return Status::InvalidArgument;

        auto& ctx = static_cast<JpxContext&>(base);
        ctx.sig_seen = true;

        std::size_t cursor = 0;
        std::string last_box_type;
        while (cursor + 8 <= header_bytes.size()) {
            const auto b = IsoBmffWalker::parse_at(header_bytes, cursor);
            if (!b.ok) break;
            const std::string_view fc = b.fourcc;
            if (fc == "ftyp") ctx.ftyp_seen = true;
            if (fc == "jp2c") ctx.jp2c_seen = true;
            last_box_type = std::string(fc);

            if (b.size == 0) { cursor = header_bytes.size(); break; }
            if (b.size > static_cast<std::uint64_t>(header_bytes.size() - cursor)) {
                ctx.pending_payload_bytes =
                    b.size - static_cast<std::uint64_t>(header_bytes.size() - cursor);
                ctx.pending_box_type = last_box_type;
                cursor = header_bytes.size();
                break;
            }
            cursor += static_cast<std::size_t>(b.size);
        }

        ctx.add_accepted(header_bytes.size());
        if (ctx.jp2c_seen && ctx.pending_payload_bytes == 0) ctx.mark_complete();
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<JpxContext&>(base);
        Validation v;
        v.consumed       = candidate.size();
        v.logical_offset = ctx.accepted_bytes();

        if (candidate.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        std::size_t cursor = 0;

        const std::uint64_t pending_before = ctx.pending_payload_bytes;
        if (ctx.pending_payload_bytes > 0) {
            const std::size_t take = static_cast<std::size_t>(
                std::min<std::uint64_t>(candidate.size(), ctx.pending_payload_bytes));
            ctx.pending_payload_bytes -= take;
            cursor += take;
        }
        const bool consumed_pending = (pending_before > 0 && cursor > 0);

        std::size_t boxes_parsed = 0;
        bool        saw_known    = false;

        while (cursor + 8 <= candidate.size()) {
            const auto b = IsoBmffWalker::parse_at(candidate, cursor);
            if (!b.ok) break;
            const std::string_view fc = b.fourcc;
            if (IsoBmffWalker::is_known_top_level(fc)) {
                saw_known = true;
                if (fc == "jp2c") ctx.jp2c_seen = true;
                if (fc == "ftyp") ctx.ftyp_seen = true;
            }
            ++boxes_parsed;

            if (b.size == 0) { cursor = candidate.size(); break; }
            if (b.size > static_cast<std::uint64_t>(candidate.size() - cursor)) {
                ctx.pending_payload_bytes =
                    b.size - static_cast<std::uint64_t>(candidate.size() - cursor);
                ctx.pending_box_type = std::string(fc);
                cursor = candidate.size();
                break;
            }
            cursor += static_cast<std::size_t>(b.size);
        }

        const bool consumed_all = (cursor == candidate.size());

        if (boxes_parsed == 0 && !consumed_pending) {
            v.status     = ValidationStatus::Reject;
            v.confidence = 0.0;
            v.reason     = "no recognisable box header at fragment start";
            return v;
        }

        if (saw_known) {
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.85;
            v.reason     = "well-formed JP2 box(es)";
        } else if (boxes_parsed > 0) {
            v.status     = ValidationStatus::Maybe;
            v.confidence = 0.45;
            v.reason     = "box headers valid, type unrecognised";
        } else {
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.65;
            v.reason     = "absorbed pending payload (codestream continuation)";
        }

        if (v.status == ValidationStatus::Accept) {
            const std::uint64_t accepted = consumed_all
                ? static_cast<std::uint64_t>(candidate.size())
                : static_cast<std::uint64_t>(cursor);
            ctx.add_accepted(accepted);
            v.consumed = static_cast<std::size_t>(accepted);
            if (ctx.jp2c_seen && ctx.pending_payload_bytes == 0) ctx.mark_complete();
        }
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }
};

const Signatures& JpxPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;
        Signature h;
        h.pattern.assign(reinterpret_cast<const byte*>(kJp2Sig),
                         reinterpret_cast<const byte*>(kJp2Sig) + sizeof(kJp2Sig));
        h.offset_from_start = 0;
        h.label             = "JP2-signature-box";
        sig.headers.push_back(std::move(h));
        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> JpxPlugin::make_carver() {
    return std::make_unique<JpxCarver>();
}

std::unique_ptr<IFileParser> JpxPlugin::make_parser() {
    return std::make_unique<JpxParser>();
}

} // namespace DataRecovery::plugins::jpx

namespace DataRecovery::plugins::jpx {
DATARECOVERY_REGISTER_PLUGIN(JpxPlugin)
} // namespace DataRecovery::plugins::jpx
