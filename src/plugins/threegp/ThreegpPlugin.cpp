// =============================================================================
//  DataRecovery/plugins/threegp/ThreegpPlugin.cpp
//
//  3GPP Media (.3gp) carver + parser. The container is plain ISO BMFF:
//
//      [ size:u32_be ][ fourcc:char[4] ][ payload... ]
//          - if size == 1: next 8 bytes are the 64-bit size, payload follows
//          - if size == 0: box extends to end-of-file (top level only)
//          - else        : size includes the 8-byte header
//
//  Detection keys on the 'ftyp' box at offset 4 plus a 3GPP brand
//  ('3gp4'..'3gr6') in the major-brand slot or the compatible-brands list.
//  When 'ftyp' is present but carries no 3GPP brand we report no hit, leaving
//  the generic mp4 plugin (or another sibling) to claim the candidate. The
//  parser walks top-level boxes via the shared IsoBmffWalker and tracks how
//  many payload bytes are still owed when a box spills past the current block
//  (almost always an mdat).
// =============================================================================
#include "DataRecovery/plugins/threegp/ThreegpPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/IsoBmffWalker.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::threegp {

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

// Brands this plugin claims. Any of these in the ftyp major-brand slot or the
// compatible-brands list marks the candidate as 3GPP media.
constexpr const char* kThreegpBrands[] = {
    "3gp4", "3gp5", "3gp6", "3gg6", "3ge6", "3gs6", "3gr6",
};

} // namespace

// -----------------------------------------------------------------------------
//  ThreegpContext
// -----------------------------------------------------------------------------
class ThreegpContext final : public ParserContext {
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
    void set_expected_size(std::uint64_t s) noexcept { expected_size_ = s; }

    bool minimum_complete() const noexcept {
        return ftyp_seen && moov_seen && mdat_seen && pending_payload_bytes == 0;
    }
};

// -----------------------------------------------------------------------------
//  ThreegpCarver
// -----------------------------------------------------------------------------
class ThreegpCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "threegp";
        if (buf.size() < 16) return r;

        // 'ftyp' fourcc must live at +4 in the file.
        if (!IsoBmffWalker::has_ftyp_at_offset_4(buf)) return r;

        // Claim only when a 3GPP brand is present (major brand or compatible
        // list). Otherwise this candidate belongs to mp4 or another sibling.
        bool brand_match = false;
        for (const char* brand : kThreegpBrands) {
            if (IsoBmffWalker::has_brand(buf, std::string_view(brand, 4))) {
                brand_match = true;
                break;
            }
        }
        if (!brand_match) return r;

        r.hit        = true;
        r.confidence = 0.92;
        r.consumed   = 8;

        const std::string_view major = IsoBmffWalker::major_brand(buf);
        if (major.size() == 4) {
            std::string sub = "threegp:";
            sub.append(major.data(), major.size());
            r.detected_subtype = std::move(sub);
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  ThreegpParser
// -----------------------------------------------------------------------------
class ThreegpParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<ThreegpContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (header_bytes.size() < 16) return Status::InvalidArgument;

        // Validate the anchor: an 'ftyp' box at the very start.
        const auto first = IsoBmffWalker::parse_at(header_bytes, 0);
        if (!first.ok || first.fourcc != "ftyp") return Status::InvalidArgument;

        auto& ctx = static_cast<ThreegpContext&>(base);

        // Walk every box we can see inside this header block. The header block
        // is typically 4 KiB; ftyp is small, and the next box (mdat / moov /
        // free / ...) usually spills past the block. We must record how many
        // payload bytes are still owed, otherwise validate_fragment will reject
        // the very next block as "no box header at fragment start".
        std::size_t cursor = 0;
        std::string last_box_type;
        while (cursor + 8 <= header_bytes.size()) {
            const auto box = IsoBmffWalker::parse_at(header_bytes, cursor);
            if (!box.ok) break;

            const std::string_view fc = box.fourcc;
            if (fc == "ftyp") ctx.ftyp_seen = true;
            if (fc == "moov") ctx.moov_seen = true;
            if (fc == "mdat") ctx.mdat_seen = true;
            if (fc == "meta") ctx.meta_seen = true;
            last_box_type = std::string(fc);

            if (box.size == 0) {                              // "to EOF"
                cursor = header_bytes.size();
                break;
            }
            if (box.size > header_bytes.size() - cursor) {    // spills past block
                ctx.pending_payload_bytes =
                    box.size - (header_bytes.size() - cursor);
                ctx.pending_box_type = last_box_type;
                cursor = header_bytes.size();
                break;
            }
            cursor += static_cast<std::size_t>(box.size);
        }

        ctx.add_accepted(header_bytes.size());
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<ThreegpContext&>(base);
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
            const auto box = IsoBmffWalker::parse_at(candidate, cursor);
            if (!box.ok) break;

            const std::string_view fc = box.fourcc;
            if (IsoBmffWalker::is_known_top_level(fc)) {
                saw_known = true;
                if (fc == "ftyp") ctx.ftyp_seen = true;
                if (fc == "moov") ctx.moov_seen = true;
                if (fc == "mdat") ctx.mdat_seen = true;
                if (fc == "meta") ctx.meta_seen = true;
            }
            ++boxes_parsed;

            // size == 0 means the box runs to EOF; consume the rest.
            if (box.size == 0) {
                cursor = candidate.size();
                break;
            }

            if (box.size > candidate.size() - cursor) {
                // Box payload spills into the next block - remember how much.
                ctx.pending_payload_bytes = box.size - (candidate.size() - cursor);
                ctx.pending_box_type      = std::string(fc);
                cursor = candidate.size();
                break;
            }
            cursor += static_cast<std::size_t>(box.size);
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
            // Box headers parse but type is unknown / unrecognised.
            v.status     = ValidationStatus::Maybe;
            v.confidence = 0.45;
            v.reason     = "box headers structurally valid, type unrecognised";
        } else {
            // Nothing parsed but we did absorb pending payload. That means
            // this whole block was raw mdat continuation - accept on faith;
            // sample-table-driven verification belongs to a later phase.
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

            if (ctx.minimum_complete()) {
                ctx.mark_complete();
            }
        }
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const ThreegpContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.pending_payload_bytes > 0) {
            h.note = "expecting " + std::to_string(ctx.pending_payload_bytes)
                   + " bytes of " + ctx.pending_box_type + " payload";
        } else if (!ctx.moov_seen) {
            h.note = "expecting moov / mdat box";
        } else if (!ctx.mdat_seen) {
            h.note = "expecting mdat box";
        } else {
            h.note = "expecting trailing boxes (free/udta/...)";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  ThreegpPlugin glue
// -----------------------------------------------------------------------------
const Signatures& ThreegpPlugin::signatures() const noexcept {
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

std::unique_ptr<IFileCarver> ThreegpPlugin::make_carver() {
    return std::make_unique<ThreegpCarver>();
}

std::unique_ptr<IFileParser> ThreegpPlugin::make_parser() {
    return std::make_unique<ThreegpParser>();
}

} // namespace DataRecovery::plugins::threegp

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::threegp {
DATARECOVERY_REGISTER_PLUGIN(ThreegpPlugin)
} // namespace DataRecovery::plugins::threegp
