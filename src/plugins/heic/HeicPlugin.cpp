// =============================================================================
//  DataRecovery/plugins/heic/HeicPlugin.cpp
//
//  HEIC = HEIF still image (ISO/IEC 23008-12), an ISO Base Media File Format
//  container. Top-level layout:
//
//      [ size:u32_be ][ fourcc:char[4] ][ payload... ]
//          - if size == 1: next 8 bytes are the 64-bit size, payload follows
//          - if size == 0: box extends to end-of-file (top level only)
//          - else        : size includes the 8-byte header
//
//  The first box is always `ftyp`. HEIC declares one of the HEIC-family brands
//  (heic, heix, heim, heis, hevc, hevx) as its major brand or in the
//  compatible-brands list. Picture data is stored as items beneath a top-level
//  `meta` box (iinf/iloc/iprp/idat), unlike MP4 which uses moov/mdat tracks.
//  The carver detects `ftyp` at +4 with an HEIC brand; the parser walks
//  top-level boxes forward (reusing the shared IsoBmffWalker) and tracks how
//  many payload bytes are still owed when a box spills past the current block.
// =============================================================================
#include "DataRecovery/plugins/heic/HeicPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/IsoBmffWalker.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::heic {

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

// Brands that mark a buffer as belonging to this HEIC plugin. Either the ftyp
// major brand OR any entry in the compatible-brands list may match.
constexpr std::string_view kHeicBrands[] = {
    "heic", "heix", "heim", "heis", "hevc", "hevx",
};

// True if any HEIC-family brand is present (major brand or compatible list).
bool has_any_heic_brand(ByteView buf) noexcept {
    for (std::string_view b : kHeicBrands) {
        if (IsoBmffWalker::has_brand(buf, b)) return true;
    }
    return false;
}

} // namespace

// -----------------------------------------------------------------------------
//  HeicContext
// -----------------------------------------------------------------------------
class HeicContext final : public ParserContext {
public:
    bool ftyp_seen = false;
    bool meta_seen = false;
    bool moov_seen = false;
    bool mdat_seen = false;

    // When a box payload spills past a candidate block, we record how many
    // payload bytes are still owed and which box they belong to. The next block
    // of unused space is then expected to begin with that many bytes of opaque
    // payload (e.g. raw mdat/idat) followed by another box header.
    std::uint64_t pending_payload_bytes = 0;
    std::string   pending_box_type;

    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t sz) noexcept { expected_size_ = sz; }
};

// -----------------------------------------------------------------------------
//  HeicCarver
// -----------------------------------------------------------------------------
class HeicCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "heic";
        if (buf.size() < 16) return r;

        // 'ftyp' fourcc must live at +4 (the major-brand box).
        if (!IsoBmffWalker::has_ftyp_at_offset_4(buf)) return r;

        // Require an HEIC-family brand. If ftyp is present but none of our
        // brands match, this is a different ISO-BMFF type (mp4/avif/mov/...):
        // return hit=false and let the right sibling claim it.
        if (!has_any_heic_brand(buf)) return r;

        r.hit        = true;
        r.confidence = 0.93;
        r.consumed   = 8;

        const std::string_view major = IsoBmffWalker::major_brand(buf);
        if (major.size() == 4) {
            std::string sub = "heic:";
            sub.append(major.data(), major.size());
            r.detected_subtype = std::move(sub);
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  HeicParser
// -----------------------------------------------------------------------------
class HeicParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<HeicContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (header_bytes.size() < 16) return Status::InvalidArgument;
        const auto first = IsoBmffWalker::parse_at(header_bytes, 0);
        if (!first.ok || first.fourcc != "ftyp") return Status::InvalidArgument;

        auto& ctx = static_cast<HeicContext&>(base);

        // Walk every box we can see inside this header block. The header block
        // is typically a few KiB; ftyp is small, and a later box (meta / mdat /
        // free / ...) usually spills past the block. We must record how many
        // payload bytes are still owed, otherwise validate_fragment will reject
        // the very next block as "no box header at fragment start".
        std::size_t cursor = 0;
        std::string last_box_type;
        while (cursor + 8 <= header_bytes.size()) {
            const auto b = IsoBmffWalker::parse_at(header_bytes, cursor);
            if (!b.ok) break;
            const std::string_view fc = b.fourcc;
            if (fc == "ftyp") ctx.ftyp_seen = true;
            if (fc == "meta") ctx.meta_seen = true;
            if (fc == "moov") ctx.moov_seen = true;
            if (fc == "mdat") ctx.mdat_seen = true;
            last_box_type = std::string(fc);

            if (b.size == 0) {                              // "to EOF"
                cursor = header_bytes.size();
                break;
            }
            if (b.size > static_cast<std::uint64_t>(header_bytes.size() - cursor)) {
                // Box spills past block - remember the owed payload.
                ctx.pending_payload_bytes =
                    b.size - static_cast<std::uint64_t>(header_bytes.size() - cursor);
                ctx.pending_box_type = last_box_type;
                cursor = header_bytes.size();
                break;
            }
            cursor += static_cast<std::size_t>(b.size);
        }

        ctx.add_accepted(header_bytes.size());

        // A still image is complete once the top-level meta box is present.
        if (ctx.meta_seen) ctx.mark_complete();
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<HeicContext&>(base);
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
            const auto b = IsoBmffWalker::parse_at(candidate, cursor);
            if (!b.ok) break;

            const std::string_view fc = b.fourcc;
            if (IsoBmffWalker::is_known_top_level(fc)) {
                saw_known = true;
                if (fc == "ftyp") ctx.ftyp_seen = true;
                if (fc == "meta") ctx.meta_seen = true;
                if (fc == "moov") ctx.moov_seen = true;
                if (fc == "mdat") ctx.mdat_seen = true;
            }
            ++boxes_parsed;

            // size == 0 means box runs to EOF; consume the rest of the buffer.
            if (b.size == 0) {
                cursor = candidate.size();
                break;
            }

            if (b.size > static_cast<std::uint64_t>(candidate.size() - cursor)) {
                // Box payload spills into next block - remember how much.
                ctx.pending_payload_bytes =
                    b.size - static_cast<std::uint64_t>(candidate.size() - cursor);
                ctx.pending_box_type = std::string(fc);
                cursor = candidate.size();
                break;
            }
            cursor += static_cast<std::size_t>(b.size);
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
            // Nothing parsed but we did absorb pending payload. The whole block
            // was raw box continuation (mdat/idat) - accept on faith.
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.65;
            v.reason     = "absorbed pending payload (box continuation)";
        }

        if (v.status == ValidationStatus::Accept) {
            // We only accept what we structurally accounted for.
            const std::uint64_t accepted = consumed_all
                ? static_cast<std::uint64_t>(candidate.size())
                : static_cast<std::uint64_t>(cursor);
            ctx.add_accepted(accepted);
            v.consumed = static_cast<std::size_t>(accepted);

            // A still image is complete once the top-level meta box is present.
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
        const auto& ctx = static_cast<const HeicContext&>(base);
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
//  HeicPlugin glue
// -----------------------------------------------------------------------------
const Signatures& HeicPlugin::signatures() const noexcept {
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

std::unique_ptr<IFileCarver> HeicPlugin::make_carver() {
    return std::make_unique<HeicCarver>();
}

std::unique_ptr<IFileParser> HeicPlugin::make_parser() {
    return std::make_unique<HeicParser>();
}

} // namespace DataRecovery::plugins::heic

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::heic {
DATARECOVERY_REGISTER_PLUGIN(HeicPlugin)
} // namespace DataRecovery::plugins::heic
