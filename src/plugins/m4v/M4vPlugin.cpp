// =============================================================================
//  DataRecovery/plugins/m4v/M4vPlugin.cpp
//
//  Apple iTunes Video (.m4v) is the ISO Base Media File Format:
//
//      [ size:u32_be ][ fourcc:char[4] ][ payload... ]
//          - if size == 1: next 8 bytes are the 64-bit size, payload follows
//          - if size == 0: atom extends to end-of-file (only legal at top level)
//          - else        : size includes the 8-byte header
//
//  It is byte-for-byte the same box structure as .mp4; the only thing that
//  distinguishes it is the ftyp major brand "M4V " (note the trailing space).
//  The carver detects 'ftyp' at +4 and requires the "M4V " brand (major brand
//  or compatible-brands list). If ftyp is present but the brand is absent we
//  return no hit, leaving the generic mp4 carver (or a different sibling) to
//  claim it. The parser walks atoms forward, tracking how many payload bytes
//  are still owed to an atom whose payload spilled into the next block (almost
//  always an mdat), exactly like the mp4 reference parser.
// =============================================================================
#include "DataRecovery/plugins/m4v/M4vPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/IsoBmffWalker.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::m4v {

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

// Brands this plugin claims. Only the Apple iTunes Video brand; generic mp42
// stays with the mp4 plugin.
constexpr std::string_view kBrands[] = {
    "M4V ",
};

} // namespace

// -----------------------------------------------------------------------------
//  M4vContext
// -----------------------------------------------------------------------------
class M4vContext final : public ParserContext {
public:
    bool ftyp_seen = false;
    bool moov_seen = false;
    bool mdat_seen = false;
    bool meta_seen = false;

    // When an atom payload spills past a candidate block, we record how many
    // payload bytes are still owed and which atom they belong to. The next
    // block of unused space is then expected to begin with that many bytes
    // of opaque payload (e.g. raw mdat) followed by another atom header.
    std::uint64_t pending_payload_bytes = 0;
    std::string   pending_atom_type;

    void add_accepted(std::uint64_t b)       noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t sz) noexcept { expected_size_ = sz; }

    bool minimum_complete() const noexcept {
        return ftyp_seen && moov_seen && mdat_seen && pending_payload_bytes == 0;
    }
};

// -----------------------------------------------------------------------------
//  M4vCarver
// -----------------------------------------------------------------------------
class M4vCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "m4v";
        if (buf.size() < 16) return r;

        // 'ftyp' fourcc must live at +4 in the file.
        if (!IsoBmffWalker::has_ftyp_at_offset_4(buf)) return r;

        // Require one of this plugin's brands (major brand or compatible list).
        // If ftyp is present but no M4V brand matches, leave the candidate for
        // the right sibling / generic mp4 plugin.
        bool brand_hit = false;
        for (std::string_view brand : kBrands) {
            if (IsoBmffWalker::has_brand(buf, brand)) {
                brand_hit = true;
                break;
            }
        }
        if (!brand_hit) return r;

        r.hit        = true;
        r.confidence = 0.93;
        r.consumed   = 8;

        const std::string_view major = IsoBmffWalker::major_brand(buf);
        std::string sub = "m4v:";
        if (major.size() == 4) {
            sub.append(major.data(), major.size());
        }
        r.detected_subtype = std::move(sub);
        return r;
    }
};

// -----------------------------------------------------------------------------
//  M4vParser
// -----------------------------------------------------------------------------
class M4vParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<M4vContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (header_bytes.size() < 16) return Status::InvalidArgument;
        const auto first = IsoBmffWalker::parse_at(header_bytes, 0);
        if (!first.ok) return Status::InvalidArgument;
        if (first.fourcc != "ftyp") return Status::InvalidArgument;

        auto& ctx = static_cast<M4vContext&>(base);

        // Walk every atom we can see inside this header block. The header
        // block is typically 4 KiB; ftyp is small (~24-48 bytes), and the
        // next atom (mdat / moov / free / ...) usually spills past the
        // block. We must record how many payload bytes are still owed,
        // otherwise validate_fragment will reject the very next block as
        // "no atom header at fragment start".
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

            if (a.size == 0) {                            // "to EOF"
                cursor = header_bytes.size();
                break;
            }
            if (cursor + a.size > header_bytes.size()) {   // spills past block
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
        auto& ctx = static_cast<M4vContext&>(base);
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
            ++atoms_parsed;

            // size == 0 means atom runs to EOF; consume the rest of the buffer.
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
            // Atom headers parse but type is unknown / unrecognised.
            v.status     = ValidationStatus::Maybe;
            v.confidence = 0.45;
            v.reason     = "atom headers structurally valid, type unrecognised";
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
        const auto& ctx = static_cast<const M4vContext&>(base);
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
//  M4vPlugin glue
// -----------------------------------------------------------------------------
const Signatures& M4vPlugin::signatures() const noexcept {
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

std::unique_ptr<IFileCarver> M4vPlugin::make_carver() {
    return std::make_unique<M4vCarver>();
}

std::unique_ptr<IFileParser> M4vPlugin::make_parser() {
    return std::make_unique<M4vParser>();
}

} // namespace DataRecovery::plugins::m4v

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::m4v {
DATARECOVERY_REGISTER_PLUGIN(M4vPlugin)
} // namespace DataRecovery::plugins::m4v
