// =============================================================================
//  DataRecovery/plugins/cr3/Cr3Plugin.cpp
//
//  Canon RAW v3 (.cr3) is an ISO Base Media File Format container. Layout:
//
//      [ size:u32_be ][ fourcc:char[4] ][ payload... ]
//          - if size == 1: next 8 bytes are the 64-bit size, payload follows
//          - if size == 0: atom extends to end-of-file (only legal at top level)
//          - else        : size includes the 8-byte header
//
//  A CR3 file begins with a 'ftyp' atom whose major brand is "crx " (note the
//  trailing space), then the usual top-level box mix: moov, mdat, uuid, free.
//  The carver detects the 'ftyp' fourcc at +4 and requires the "crx " brand so
//  the generic mp4 / mov siblings cede the candidate. The parser walks atoms
//  forward via the shared ISO-BMFF walker and tracks how many payload bytes
//  are still owed to an atom whose payload spilled into the next block.
// =============================================================================
#include "DataRecovery/plugins/cr3/Cr3Plugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/IsoBmffWalker.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::cr3 {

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

// Brands that mark a buffer as a CR3 file. CR3 uses the "crx " major brand
// (and lists it among the compatible brands). We check each against both the
// major brand at +8 and the compatible-brands list via IsoBmffWalker::has_brand.
constexpr std::string_view kBrands[] = {
    "crx ",
};

} // namespace

// -----------------------------------------------------------------------------
//  Cr3Context
// -----------------------------------------------------------------------------
class Cr3Context final : public ParserContext {
public:
    bool ftyp_seen = false;
    bool moov_seen = false;
    bool mdat_seen = false;
    bool meta_seen = false;

    // When an atom payload spills past a candidate block, we record how many
    // payload bytes are still owed and which atom they belong to. The next
    // block of unused space is then expected to begin with that many bytes of
    // opaque payload (e.g. raw mdat) followed by another atom header.
    std::uint64_t pending_payload_bytes = 0;
    std::string   pending_atom_type;

    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                    noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t sz) noexcept { expected_size_ = sz; }

    // CR3 carries moov + mdat + uuid; the structural minimum we require for a
    // confident "complete" verdict is the ftyp brand atom plus the moov index.
    bool minimum_complete() const noexcept {
        return ftyp_seen && moov_seen && pending_payload_bytes == 0;
    }
};

// -----------------------------------------------------------------------------
//  Cr3Carver
// -----------------------------------------------------------------------------
class Cr3Carver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "cr3";
        if (buf.size() < 16) return r;

        // 'ftyp' fourcc must live at +4; otherwise this is not an ISO-BMFF file.
        if (!IsoBmffWalker::has_ftyp_at_offset_4(buf)) return r;

        // Require one of this plugin's brands (major brand OR compatible-brands
        // list). If 'ftyp' is present but none of our brands match, return a
        // miss so the correct sibling (mp4 / mov / ...) claims the candidate.
        bool brand_match = false;
        for (const std::string_view brand : kBrands) {
            if (IsoBmffWalker::has_brand(buf, brand)) {
                brand_match = true;
                break;
            }
        }
        if (!brand_match) return r;

        r.hit        = true;
        r.confidence = 0.94;
        r.consumed   = 8;

        const std::string_view major = IsoBmffWalker::major_brand(buf);
        std::string sub = "cr3:";
        if (major.size() == 4) {
            sub.append(major.data(), major.size());
        } else {
            sub.append("crx ");
        }
        r.detected_subtype = std::move(sub);
        return r;
    }
};

// -----------------------------------------------------------------------------
//  Cr3Parser
// -----------------------------------------------------------------------------
class Cr3Parser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<Cr3Context>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (header_bytes.size() < 16) return Status::InvalidArgument;
        const auto first = IsoBmffWalker::parse_at(header_bytes, 0);
        if (!first.ok) return Status::InvalidArgument;
        if (first.fourcc != "ftyp") return Status::InvalidArgument;

        auto& ctx = static_cast<Cr3Context&>(base);

        // Walk every atom we can see inside the header block. ftyp is small;
        // the next atom (moov / mdat / uuid / ...) usually spills past the
        // block. Record how many payload bytes are still owed from the LAST
        // atom that overflows, otherwise validate_fragment rejects the next
        // block as "no atom header at fragment start".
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
        auto& ctx = static_cast<Cr3Context&>(base);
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
            // Nothing parsed but we did absorb pending payload. That means this
            // whole block was raw mdat continuation - accept on faith.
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
        const auto& ctx = static_cast<const Cr3Context&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.pending_payload_bytes > 0) {
            h.note = "expecting " + std::to_string(ctx.pending_payload_bytes)
                   + " bytes of " + ctx.pending_atom_type + " payload";
        } else if (!ctx.moov_seen) {
            h.note = "expecting moov atom";
        } else if (!ctx.mdat_seen) {
            h.note = "expecting mdat atom";
        } else {
            h.note = "expecting trailing atoms (uuid/free/...)";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  Cr3Plugin glue
// -----------------------------------------------------------------------------
const Signatures& Cr3Plugin::signatures() const noexcept {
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

std::unique_ptr<IFileCarver> Cr3Plugin::make_carver() {
    return std::make_unique<Cr3Carver>();
}

std::unique_ptr<IFileParser> Cr3Plugin::make_parser() {
    return std::make_unique<Cr3Parser>();
}

} // namespace DataRecovery::plugins::cr3

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::cr3 {
DATARECOVERY_REGISTER_PLUGIN(Cr3Plugin)
} // namespace DataRecovery::plugins::cr3
