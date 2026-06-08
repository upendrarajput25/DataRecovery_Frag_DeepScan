// =============================================================================
//  DataRecovery/plugins/avif/AvifPlugin.cpp
//
//  AVIF = AV1 Image File Format, an ISO Base Media File Format container.
//
//      [ size:u32_be ][ fourcc:char[4] ][ payload... ]
//          - if size == 1: next 8 bytes are the 64-bit size, payload follows
//          - if size == 0: box extends to end-of-file (top level only)
//          - else        : size includes the 8-byte header
//
//  A valid AVIF begins with an 'ftyp' box (at +4) whose major brand or
//  compatible-brands list contains 'avif' (still image) or 'avis' (image
//  sequence). The top level then carries a 'meta' box (item/property tree)
//  and an 'mdat' box (the AV1-coded payload). The carver detects 'ftyp' at
//  offset 4 and confirms an AVIF brand; the parser walks boxes forward and
//  tracks how many payload bytes are still owed to a box whose payload spilled
//  into the next block (almost always 'mdat'). Presence of a top-level 'meta'
//  box marks the file structurally complete.
// =============================================================================
#include "DataRecovery/plugins/avif/AvifPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/IsoBmffWalker.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::avif {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

using shared::IsoBmffWalker;

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

// Brands that identify this container as AVIF (still image or image sequence).
constexpr const char* kAvifBrands[] = { "avif", "avis" };

// Return the first AVIF brand present (major brand OR compatible-brands list),
// or an empty view if none match.
std::string_view matched_avif_brand(ByteView buf) noexcept {
    for (const char* brand : kAvifBrands) {
        if (IsoBmffWalker::has_brand(buf, std::string_view(brand, 4))) {
            return std::string_view(brand, 4);
        }
    }
    return {};
}

} // namespace

// -----------------------------------------------------------------------------
//  AvifContext
// -----------------------------------------------------------------------------
class AvifContext final : public ParserContext {
public:
    bool ftyp_seen = false;
    bool moov_seen = false;
    bool mdat_seen = false;
    bool meta_seen = false;

    // When a box payload spills past a candidate block, we record how many
    // payload bytes are still owed and which box they belong to. The next
    // block of unused space is then expected to begin with that many bytes
    // of opaque payload (e.g. raw mdat) followed by another box header.
    std::uint64_t pending_payload_bytes = 0;
    std::string   pending_box_type;

    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                    noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t sz) noexcept { expected_size_ = sz; }
};

// -----------------------------------------------------------------------------
//  AvifCarver
// -----------------------------------------------------------------------------
class AvifCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "avif";
        if (buf.size() < 16) return r;

        // 'ftyp' box must sit at +4 in the file.
        if (!IsoBmffWalker::has_ftyp_at_offset_4(buf)) return r;

        // ftyp present, but is it actually AVIF? If none of our brands match,
        // hand off to the right sibling (heic/mp4/...) by returning hit=false.
        const std::string_view brand = matched_avif_brand(buf);
        if (brand.empty()) return r;

        r.hit        = true;
        r.confidence = 0.93;
        r.consumed   = 8;

        // Report the major brand (which may differ from the matched brand when
        // 'avif'/'avis' only appears in the compatible-brands list).
        const std::string_view major = IsoBmffWalker::major_brand(buf);
        std::string sub = "avif:";
        if (major.size() == 4) {
            sub.append(major.data(), major.size());
        } else {
            sub.append(brand.data(), brand.size());
        }
        r.detected_subtype = std::move(sub);
        return r;
    }
};

// -----------------------------------------------------------------------------
//  AvifParser
// -----------------------------------------------------------------------------
class AvifParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<AvifContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (header_bytes.size() < 16) return Status::InvalidArgument;
        const auto first = IsoBmffWalker::parse_at(header_bytes, 0);
        if (!first.ok) return Status::InvalidArgument;
        if (first.fourcc != "ftyp") return Status::InvalidArgument;

        auto& ctx = static_cast<AvifContext&>(base);

        // Walk every box we can see inside this header block. The header
        // block is typically 4 KiB; ftyp is small, meta follows, and the
        // mdat payload usually spills past the block. We must record how
        // many payload bytes are still owed, otherwise validate_fragment
        // would reject the very next block as "no box header at start".
        std::size_t cursor = 0;
        std::string last_box_type;
        while (cursor + 8 <= header_bytes.size()) {
            const auto a = IsoBmffWalker::parse_at(header_bytes, cursor);
            if (!a.ok) break;
            if (a.fourcc == "ftyp") ctx.ftyp_seen = true;
            if (a.fourcc == "moov") ctx.moov_seen = true;
            if (a.fourcc == "mdat") ctx.mdat_seen = true;
            if (a.fourcc == "meta") ctx.meta_seen = true;
            last_box_type = std::string(a.fourcc);

            if (a.size == 0) {                              // "to EOF"
                cursor = header_bytes.size();
                break;
            }
            if (cursor + a.size > header_bytes.size()) {    // spills past block
                ctx.pending_payload_bytes = (cursor + a.size) - header_bytes.size();
                ctx.pending_box_type      = last_box_type;
                cursor = header_bytes.size();
                break;
            }
            cursor += static_cast<std::size_t>(a.size);
        }

        ctx.add_accepted(header_bytes.size());
        if (ctx.meta_seen) ctx.mark_complete();
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<AvifContext&>(base);
        Validation v;
        v.consumed       = candidate.size();
        v.logical_offset = ctx.accepted_bytes();

        if (candidate.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        std::size_t cursor = 0;

        // -- 1) Bleed off any pending payload from the previous block ------
        const std::uint64_t pending_before = ctx.pending_payload_bytes;
        if (ctx.pending_payload_bytes > 0) {
            const std::size_t take = static_cast<std::size_t>(
                std::min<std::uint64_t>(candidate.size(), ctx.pending_payload_bytes));
            ctx.pending_payload_bytes -= take;
            cursor += take;
        }
        const bool consumed_pending = (pending_before > 0 && cursor > 0);

        // -- 2) Walk well-formed boxes from the cursor onward --------------
        std::size_t boxes_parsed = 0;
        bool        saw_known    = false;

        while (cursor + 8 <= candidate.size()) {
            const auto a = IsoBmffWalker::parse_at(candidate, cursor);
            if (!a.ok) break;

            if (IsoBmffWalker::is_known_top_level(a.fourcc)) {
                saw_known = true;
                if (a.fourcc == "ftyp") ctx.ftyp_seen = true;
                if (a.fourcc == "moov") ctx.moov_seen = true;
                if (a.fourcc == "mdat") ctx.mdat_seen = true;
                if (a.fourcc == "meta") ctx.meta_seen = true;
            }
            ++boxes_parsed;

            // size == 0 means box runs to EOF; consume the rest of the buffer.
            if (a.size == 0) {
                cursor = candidate.size();
                break;
            }

            if (cursor + a.size > candidate.size()) {
                // Box payload spills into next block - remember how much.
                ctx.pending_payload_bytes = (cursor + a.size) - candidate.size();
                ctx.pending_box_type      = std::string(a.fourcc);
                cursor = candidate.size();
                break;
            }
            cursor += static_cast<std::size_t>(a.size);
        }

        // -- 3) Decide ----------------------------------------------------
        const bool consumed_all = (cursor == candidate.size());

        if (boxes_parsed == 0 && !consumed_pending) {
            // No usable box header at the start, nothing was bled: not ours.
            v.status     = ValidationStatus::Reject;
            v.confidence = 0.0;
            v.reason     = "no recognisable box header at fragment start";
            return v;
        }

        if (saw_known) {
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.85;
            v.reason     = "well-formed top-level box(es)";
        } else if (boxes_parsed > 0) {
            // Box headers parse but the type is unknown / unrecognised.
            v.status     = ValidationStatus::Maybe;
            v.confidence = 0.45;
            v.reason     = "box headers structurally valid, type unrecognised";
        } else {
            // Nothing parsed but we did absorb pending payload. That means
            // this whole block was raw mdat continuation - accept on faith.
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.65;
            v.reason     = "absorbed pending payload (mdat continuation)";
        }

        if (v.status == ValidationStatus::Accept) {
            // We only accept what we structurally accounted for.
            const std::uint64_t accepted = consumed_all
                ? candidate.size()
                : static_cast<std::uint64_t>(cursor);
            ctx.add_accepted(accepted);
            v.consumed = static_cast<std::size_t>(accepted);

            if (ctx.meta_seen) {
                ctx.mark_complete();
            }
        }
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const AvifContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.pending_payload_bytes > 0) {
            h.note = "expecting " + std::to_string(ctx.pending_payload_bytes)
                   + " bytes of " + ctx.pending_box_type + " payload";
        } else if (!ctx.meta_seen) {
            h.note = "expecting meta box";
        } else if (!ctx.mdat_seen) {
            h.note = "expecting mdat box";
        } else {
            h.note = "expecting trailing boxes (free/...)";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  AvifPlugin glue
// -----------------------------------------------------------------------------
const Signatures& AvifPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;
        // 'ftyp' fourcc at offset 4 from the start of the file.
        Signature h;
        h.pattern           = str_to_bytes("ftyp");
        h.offset_from_start = 4;
        h.label             = "ftyp@+4";
        sig.headers.push_back(std::move(h));
        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> AvifPlugin::make_carver() {
    return std::make_unique<AvifCarver>();
}

std::unique_ptr<IFileParser> AvifPlugin::make_parser() {
    return std::make_unique<AvifParser>();
}

} // namespace DataRecovery::plugins::avif

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::avif {
DATARECOVERY_REGISTER_PLUGIN(AvifPlugin)
} // namespace DataRecovery::plugins::avif
