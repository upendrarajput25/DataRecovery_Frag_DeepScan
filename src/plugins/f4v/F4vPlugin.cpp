// =============================================================================
//  DataRecovery/plugins/f4v/F4vPlugin.cpp
//
//  Adobe Flash MP4 Video (.f4v) - an ISO Base Media File Format container
//  (ISO/IEC 14496-12) tagged with the "f4v " / "F4V " brand. Layout is the
//  same as plain MP4:
//
//      [ size:u32_be ][ fourcc:char[4] ][ payload... ]
//          - if size == 1: next 8 bytes are the 64-bit size, payload follows
//          - if size == 0: atom extends to end-of-file (only legal at top level)
//          - else        : size includes the 8-byte header
//
//  The carver detects 'ftyp' at offset 4 AND requires the "f4v "/"F4V " brand
//  (major brand or compatible-brands list); if 'ftyp' is present but the brand
//  is not ours we bail so the generic mp4 plugin (or another sibling) wins.
//  The parser walks atoms forward via the shared ISO-BMFF walker and tracks
//  how many payload bytes are still owed when a box spills past a block.
// =============================================================================
#include "DataRecovery/plugins/f4v/F4vPlugin.h"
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

namespace DataRecovery::plugins::f4v {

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

// Brands this plugin claims. A buffer is ours when its 'ftyp' major brand or
// any compatible brand matches one of these.
constexpr std::string_view kF4vBrands[] = {
    "f4v ",
    "F4V ",
};

// True if any of this plugin's brands match `buf` (major brand or in the
// compatible-brands list). Bounds-safe via IsoBmffWalker::has_brand.
bool matches_f4v_brand(ByteView buf) noexcept {
    for (const std::string_view b : kF4vBrands) {
        if (IsoBmffWalker::has_brand(buf, b)) return true;
    }
    return false;
}

} // namespace

// -----------------------------------------------------------------------------
//  F4vContext
// -----------------------------------------------------------------------------
class F4vContext final : public ParserContext {
public:
    bool ftyp_seen = false;
    bool moov_seen = false;
    bool mdat_seen = false;
    bool meta_seen = false;

    // When an atom payload spills past a candidate block we record how many
    // payload bytes are still owed and which atom they belong to. The next
    // block of unused space is then expected to begin with that many bytes of
    // opaque payload (e.g. raw mdat) followed by another atom header.
    std::uint64_t pending_payload_bytes = 0;
    std::string   pending_atom_type;

    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                    noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s) noexcept { expected_size_ = s; }

    bool minimum_complete() const noexcept {
        return ftyp_seen && moov_seen && mdat_seen && pending_payload_bytes == 0;
    }
};

// -----------------------------------------------------------------------------
//  F4vCarver
// -----------------------------------------------------------------------------
class F4vCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "f4v";

        // 'ftyp' fourcc at +4 is required for any ISO-BMFF candidate.
        if (!IsoBmffWalker::has_ftyp_at_offset_4(buf)) return r;

        // Only claim the buffer when one of our brands is present; otherwise
        // let the right sibling / generic mp4 plugin take it.
        if (!matches_f4v_brand(buf)) return r;

        r.hit      = true;
        r.confidence = 0.93;
        r.consumed = 8;

        const std::string_view major = IsoBmffWalker::major_brand(buf);
        if (!major.empty()) {
            std::string sub = "f4v:";
            sub.append(major.data(), major.size());
            r.detected_subtype = std::move(sub);
        } else {
            r.detected_subtype = "f4v:f4v ";
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  F4vParser
// -----------------------------------------------------------------------------
class F4vParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<F4vContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (header_bytes.size() < 8) return Status::InvalidArgument;
        const auto first = IsoBmffWalker::parse_at(header_bytes, 0);
        if (!first.ok) return Status::InvalidArgument;
        if (first.fourcc != "ftyp") return Status::InvalidArgument;

        auto& ctx = static_cast<F4vContext&>(base);

        // Walk every atom we can see inside this header block. ftyp is small;
        // the next atom (mdat / moov / free / ...) usually spills past the
        // block, so record how many payload bytes are still owed - otherwise
        // validate_fragment would reject the very next block.
        std::size_t cursor = 0;
        std::string last_atom_type;
        while (cursor + 8 <= header_bytes.size()) {
            const auto a = IsoBmffWalker::parse_at(header_bytes, cursor);
            if (!a.ok) break;
            if (a.fourcc == "ftyp") ctx.ftyp_seen = true;
            if (a.fourcc == "moov") ctx.moov_seen = true;
            if (a.fourcc == "mdat") ctx.mdat_seen = true;
            if (a.fourcc == "meta") ctx.meta_seen = true;
            last_atom_type = std::string(a.fourcc);

            if (a.size == 0) {                              // "to EOF"
                cursor = header_bytes.size();
                break;
            }
            if (cursor + a.size > header_bytes.size()) {    // spills past block
                ctx.pending_payload_bytes = (cursor + a.size) - header_bytes.size();
                ctx.pending_atom_type     = last_atom_type;
                cursor = header_bytes.size();
                break;
            }
            cursor += static_cast<std::size_t>(a.size);
        }

        ctx.add_accepted(header_bytes.size());
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<F4vContext&>(base);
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

        // -- 2) Walk well-formed atoms from the cursor onward --------------
        std::size_t atoms_parsed = 0;
        bool       saw_known     = false;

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
            ++atoms_parsed;

            // size == 0 means the atom runs to EOF; consume the rest.
            if (a.size == 0) {
                cursor = candidate.size();
                break;
            }
            if (cursor + a.size > candidate.size()) {
                // Atom payload spills into next block - remember how much.
                ctx.pending_payload_bytes = (cursor + a.size) - candidate.size();
                ctx.pending_atom_type     = std::string(a.fourcc);
                cursor = candidate.size();
                break;
            }
            cursor += static_cast<std::size_t>(a.size);
        }

        // -- 3) Decide ----------------------------------------------------
        const bool consumed_all = (cursor == candidate.size());

        if (atoms_parsed == 0 && !consumed_pending) {
            // No usable atom header at the start, nothing was bled: not ours.
            v.status     = ValidationStatus::Reject;
            v.confidence = 0.0;
            v.reason     = "no recognisable atom header at fragment start";
            return v;
        }

        if (saw_known) {
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.85;
            v.reason     = "well-formed top-level atom(s)";
        } else if (atoms_parsed > 0) {
            // Atom headers parse but the type is unknown / unrecognised.
            v.status     = ValidationStatus::Maybe;
            v.confidence = 0.45;
            v.reason     = "atom headers structurally valid, type unrecognised";
        } else {
            // Nothing parsed but we absorbed pending payload: this whole block
            // was raw mdat continuation - accept on faith.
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
        const auto& ctx = static_cast<const F4vContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.pending_payload_bytes > 0) {
            h.note = "expecting " + std::to_string(ctx.pending_payload_bytes)
                   + " bytes of " + ctx.pending_atom_type + " payload";
        } else if (!ctx.moov_seen) {
            h.note = "expecting moov / mdat atom";
        } else if (!ctx.mdat_seen) {
            h.note = "expecting mdat atom";
        } else {
            h.note = "expecting trailing atoms (free/udta/...)";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  F4vPlugin glue
// -----------------------------------------------------------------------------
const Signatures& F4vPlugin::signatures() const noexcept {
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

std::unique_ptr<IFileCarver> F4vPlugin::make_carver() {
    return std::make_unique<F4vCarver>();
}

std::unique_ptr<IFileParser> F4vPlugin::make_parser() {
    return std::make_unique<F4vParser>();
}

} // namespace DataRecovery::plugins::f4v

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::f4v {
DATARECOVERY_REGISTER_PLUGIN(F4vPlugin)
} // namespace DataRecovery::plugins::f4v
