// =============================================================================
//  DataRecovery/plugins/heif/HeifPlugin.cpp
//
//  HEIF (ISO/IEC 23008-12) is an ISO Base Media File Format container, so it
//  shares the box layout described in IsoBmffWalker:
//
//      [ size:u32_be ][ fourcc:char[4] ][ payload... ]
//          - if size == 1: next 8 bytes are the 64-bit size, payload follows
//          - if size == 0: box extends to end-of-file (legal at top level only)
//          - else        : size includes the 8-byte header
//
//  This plugin claims the image-oriented HEIF brands 'mif1' / 'msf1' / 'heif'
//  (major brand OR compatible-brands list). The HEVC-coded brands 'heic' /
//  'heix' / ... are deliberately NOT claimed here; they belong to the heic
//  sibling plugin. The carver detects the 'ftyp' fourcc at offset 4 and then
//  verifies one of this plugin's brands is present; the parser walks top-level
//  boxes forward, tracks payload that spilled into the next block, and marks
//  the file complete once it has seen the top-level 'meta' box.
// =============================================================================
#include "DataRecovery/plugins/heif/HeifPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/IsoBmffWalker.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::heif {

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

// Image-oriented HEIF brands this plugin is responsible for. The HEVC-coded
// brands ('heic', 'heix', ...) are intentionally excluded - those belong to
// the heic sibling plugin.
constexpr std::string_view kHeifBrands[] = { "mif1", "msf1", "heif" };

// True if any of this plugin's brands matches the candidate (major brand OR
// compatible-brands list, via the shared walker).
bool matches_heif_brand(ByteView buf) noexcept {
    for (const std::string_view brand : kHeifBrands) {
        if (IsoBmffWalker::has_brand(buf, brand)) return true;
    }
    return false;
}

} // namespace

// -----------------------------------------------------------------------------
//  HeifContext
// -----------------------------------------------------------------------------
class HeifContext final : public ParserContext {
public:
    bool ftyp_seen = false;
    bool moov_seen = false;
    bool mdat_seen = false;
    bool meta_seen = false;

    // When a box payload spills past a candidate block, we record how many
    // payload bytes are still owed and which box they belong to. The next
    // block of unused space is then expected to begin with that many bytes of
    // opaque payload (e.g. raw mdat / item data) followed by another box header.
    std::uint64_t pending_payload_bytes = 0;
    std::string   pending_box_type;

    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                    noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t sz) noexcept { expected_size_ = sz; }
};

// -----------------------------------------------------------------------------
//  HeifCarver
// -----------------------------------------------------------------------------
class HeifCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "heif";

        // Need the box header (size + 'ftyp') and the major brand at +8.
        if (buf.size() < 12) return r;

        // 'ftyp' fourcc must live at +4.
        if (!IsoBmffWalker::has_ftyp_at_offset_4(buf)) return r;

        // ftyp present: only claim it if one of THIS plugin's brands matches.
        // Otherwise return hit=false and let the right sibling (heic / mp4 /
        // avif / ...) claim the candidate.
        if (!matches_heif_brand(buf)) return r;

        r.hit        = true;
        r.confidence = 0.92;
        r.consumed   = 8;

        const std::string_view major = IsoBmffWalker::major_brand(buf);
        if (major.size() == 4) {
            std::string sub = "heif:";
            sub.append(major.data(), major.size());
            r.detected_subtype = std::move(sub);
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  HeifParser
// -----------------------------------------------------------------------------
class HeifParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<HeifContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (header_bytes.size() < 16) return Status::InvalidArgument;

        const auto anchor = IsoBmffWalker::parse_at(header_bytes, 0);
        if (!anchor.ok || anchor.fourcc != "ftyp") return Status::InvalidArgument;

        auto& ctx = static_cast<HeifContext&>(base);

        // Walk every box we can see inside this header block. The header block
        // is typically 4 KiB; ftyp is small, and the next box (meta / mdat /
        // moov / free / ...) usually spills past the block. We must record how
        // many payload bytes are still owed, otherwise validate_fragment would
        // reject the very next block as "no box header at fragment start".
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

            if (box.size == 0) {                            // "to EOF"
                cursor = header_bytes.size();
                break;
            }
            if (box.size > header_bytes.size() - cursor) {  // spills past block
                ctx.pending_payload_bytes =
                    box.size - (header_bytes.size() - cursor);
                ctx.pending_box_type = last_box_type;
                cursor = header_bytes.size();
                break;
            }
            cursor += static_cast<std::size_t>(box.size);
        }

        ctx.add_accepted(header_bytes.size());

        if (ctx.meta_seen) ctx.mark_complete();
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<HeifContext&>(base);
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

            // size == 0 means the box runs to EOF; consume the rest of the buffer.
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
            // Nothing parsed but we did absorb pending payload. That means this
            // whole block was raw item-data / mdat continuation - accept on
            // faith; deeper item-driven verification belongs to a later phase.
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.65;
            v.reason     = "absorbed pending payload (item-data continuation)";
        }

        if (v.status == ValidationStatus::Accept) {
            // We only accept what we structurally accounted for.
            const std::uint64_t accepted = consumed_all
                ? candidate.size()
                : static_cast<std::uint64_t>(cursor);
            ctx.add_accepted(accepted);
            v.consumed = static_cast<std::size_t>(accepted);

            // A HEIF file is structurally complete once we have seen the
            // top-level 'meta' box (which holds the image-item metadata).
            if (ctx.meta_seen && ctx.pending_payload_bytes == 0) {
                ctx.mark_complete();
            }
        }
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const HeifContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.pending_payload_bytes > 0) {
            h.note = "expecting " + std::to_string(ctx.pending_payload_bytes)
                   + " bytes of " + ctx.pending_box_type + " payload";
        } else if (!ctx.meta_seen) {
            h.note = "expecting meta box";
        } else {
            h.note = "expecting trailing boxes (mdat/free/...)";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  HeifPlugin glue
// -----------------------------------------------------------------------------
const Signatures& HeifPlugin::signatures() const noexcept {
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

std::unique_ptr<IFileCarver> HeifPlugin::make_carver() {
    return std::make_unique<HeifCarver>();
}

std::unique_ptr<IFileParser> HeifPlugin::make_parser() {
    return std::make_unique<HeifParser>();
}

} // namespace DataRecovery::plugins::heif

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::heif {
DATARECOVERY_REGISTER_PLUGIN(HeifPlugin)
} // namespace DataRecovery::plugins::heif
