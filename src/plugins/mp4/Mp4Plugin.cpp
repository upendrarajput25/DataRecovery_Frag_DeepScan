// =============================================================================
//  DataRecovery/plugins/mp4/Mp4Plugin.cpp
//
//  ISO BMFF (MP4 / MOV / 3GP / etc.) layout:
//
//      [ size:u32_be ][ fourcc:char[4] ][ payload... ]
//          - if size == 1: next 8 bytes are the 64-bit size, payload follows
//          - if size == 0: atom extends to end-of-file (only legal at top level)
//          - else        : size includes the 8-byte header
//
//  At the top level we expect: ftyp (always first), then a free-form mix of
//  moov, mdat, free, skip, wide, mvex, moof, mfra, sidx, ssix, styp, pdin,
//  uuid, meta, udta. The carver detects the magic 'ftyp' fourcc at offset 4
//  of a candidate buffer; the parser walks atoms forward and tracks how many
//  bytes are still owed to an atom whose payload spilled into the next block
//  (almost always an mdat).
// =============================================================================
#include "DataRecovery/plugins/mp4/Mp4Plugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::mp4 {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

std::uint32_t read_be32(const byte* p) noexcept {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(p[0])) << 24)
         | (static_cast<std::uint32_t>(static_cast<unsigned char>(p[1])) << 16)
         | (static_cast<std::uint32_t>(static_cast<unsigned char>(p[2])) <<  8)
         |  static_cast<std::uint32_t>(static_cast<unsigned char>(p[3]));
}

std::uint64_t read_be64(const byte* p) noexcept {
    return (static_cast<std::uint64_t>(read_be32(p)) << 32)
         |  static_cast<std::uint64_t>(read_be32(p + 4));
}

bool is_printable_4cc(const byte* p) noexcept {
    for (int i = 0; i < 4; ++i) {
        const auto c = static_cast<unsigned char>(p[i]);
        const bool ok = (c >= 'a' && c <= 'z')
                     || (c >= 'A' && c <= 'Z')
                     || (c >= '0' && c <= '9')
                     ||  c == ' ' || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

// Brands that belong to a more-specific ISO-BMFF sibling plugin (heic, heif,
// avif, m4a, m4b, m4v, f4v, 3gp, 3g2, cr3, mov). When the ftyp major brand is
// one of these, the generic mp4 carver lowers its confidence so the specific
// plugin wins (CarverStage1 keeps the highest-confidence hit).
bool is_sibling_brand(const byte* p) noexcept {
    static constexpr const char* kSibling[] = {
        "heic", "heix", "heim", "heis", "hevc", "hevx", "mif1", "msf1", "heif",
        "avif", "avis",
        "M4A ", "M4B ", "M4V ", "f4v ", "F4V ",
        "3gp4", "3gp5", "3gp6", "3gg6", "3ge6", "3gs6", "3gr6",
        "3g2a", "3g2b", "3g2c",
        "crx ", "qt  ",
    };
    for (const char* k : kSibling) {
        if (std::memcmp(p, k, 4) == 0) return true;
    }
    return false;
}

bool is_known_top_level_atom(std::string_view fc) noexcept {
    static constexpr const char* kKnown[] = {
        "ftyp", "moov", "mdat", "free", "skip", "wide", "udta", "meta",
        "mvex", "moof", "mfra", "sidx", "ssix", "styp", "pdin", "uuid",
    };
    for (const char* k : kKnown) {
        if (fc.size() == 4 && std::memcmp(fc.data(), k, 4) == 0) return true;
    }
    return false;
}

struct Atom {
    std::uint64_t size       = 0;       // 0 means "to EOF" (legal only at top level)
    char          fourcc[4]  = {0,0,0,0};
    std::size_t   header_len = 0;       // 8 (normal) or 16 (size==1 64-bit)
};

// Try to parse an atom header from the start of `buf`. Returns false if the
// buffer is too short or the header is structurally implausible.
bool try_parse_atom_header(ByteView buf, Atom& out) noexcept {
    if (buf.size() < 8) return false;
    const std::uint32_t size32 = read_be32(buf.data());
    if (!is_printable_4cc(buf.data() + 4)) return false;
    out.fourcc[0] = static_cast<char>(buf[4]);
    out.fourcc[1] = static_cast<char>(buf[5]);
    out.fourcc[2] = static_cast<char>(buf[6]);
    out.fourcc[3] = static_cast<char>(buf[7]);

    if (size32 == 1) {
        if (buf.size() < 16) return false;
        out.size       = read_be64(buf.data() + 8);
        out.header_len = 16;
        if (out.size < 16) return false;
    } else if (size32 == 0) {
        out.size       = 0;       // to-EOF
        out.header_len = 8;
    } else {
        if (size32 < 8) return false;
        out.size       = size32;
        out.header_len = 8;
    }
    return true;
}

} // namespace

// -----------------------------------------------------------------------------
//  Mp4Context
// -----------------------------------------------------------------------------
class Mp4Context final : public ParserContext {
public:
    bool ftyp_seen = false;
    bool moov_seen = false;
    bool mdat_seen = false;

    // When an atom payload spills past a candidate block, we record how many
    // payload bytes are still owed and which atom they belong to. The next
    // block of unused space is then expected to begin with that many bytes
    // of opaque payload (e.g. raw mdat) followed by another atom header.
    std::uint64_t pending_payload_bytes = 0;
    std::string   pending_atom_type;

    void add_accepted(std::uint64_t b)         noexcept { accepted_bytes_ += b; }
    void mark_complete()                        noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t sz)    noexcept { expected_size_ = sz; }

    bool minimum_complete() const noexcept {
        return ftyp_seen && moov_seen && mdat_seen && pending_payload_bytes == 0;
    }
};

// -----------------------------------------------------------------------------
//  Mp4Carver
// -----------------------------------------------------------------------------
class Mp4Carver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "mp4";
        if (buf.size() < 16) return r;

        // 'ftyp' fourcc lives at +4 in the file.
        if (!(buf[4] == static_cast<byte>('f')
           && buf[5] == static_cast<byte>('t')
           && buf[6] == static_cast<byte>('y')
           && buf[7] == static_cast<byte>('p'))) {
            return r;
        }

        const std::uint32_t size = read_be32(buf.data());
        // Reasonable ftyp box: at least 16 bytes (header + major_brand + minor_ver),
        // and not absurdly large.
        if (size < 16 || size > (1u << 24)) return r;

        r.hit      = true;
        r.consumed = 8;
        // Major brand at +8
        if (is_printable_4cc(buf.data() + 8)) {
            std::string sub = "mp4:";
            sub.append(reinterpret_cast<const char*>(buf.data() + 8), 4);
            r.detected_subtype = std::move(sub);
            // Cede to a more-specific sibling (heic/avif/m4a/3gp/cr3/...) when
            // its brand is present; otherwise this is a generic .mp4.
            r.confidence = is_sibling_brand(buf.data() + 8) ? 0.55 : 0.90;
        } else {
            r.confidence = 0.7;
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  Mp4Parser
// -----------------------------------------------------------------------------
class Mp4Parser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<Mp4Context>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (header_bytes.size() < 16) return Status::InvalidArgument;
        Atom first{};
        if (!try_parse_atom_header(header_bytes, first)) return Status::InvalidArgument;
        if (std::string_view(first.fourcc, 4) != "ftyp") return Status::InvalidArgument;

        auto& ctx = static_cast<Mp4Context&>(base);

        // Walk every atom we can see inside this header block. The header
        // block is typically 4 KiB; ftyp is small (~24-48 bytes), and the
        // next atom (mdat / moov / free / ...) usually spills past the
        // block. We must record how many payload bytes are still owed,
        // otherwise validate_fragment will reject the very next block as
        // "no atom header at fragment start".
        std::size_t cursor = 0;
        std::string last_atom_type;
        while (cursor + 8 <= header_bytes.size()) {
            Atom a{};
            ByteView sub = header_bytes.subspan(cursor);
            if (!try_parse_atom_header(sub, a)) break;
            const std::string_view fc(a.fourcc, 4);
            if (fc == "ftyp") ctx.ftyp_seen = true;
            if (fc == "moov") ctx.moov_seen = true;
            if (fc == "mdat") ctx.mdat_seen = true;
            last_atom_type = std::string(fc);

            if (a.size == 0) {                          // "to EOF"
                cursor = header_bytes.size();
                break;
            }
            if (cursor + a.size > header_bytes.size()) {  // spills past block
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
        auto& ctx = static_cast<Mp4Context&>(base);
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
            Atom a{};
            ByteView sub = candidate.subspan(cursor);
            if (!try_parse_atom_header(sub, a)) break;

            const std::string_view fc(a.fourcc, 4);
            if (is_known_top_level_atom(fc)) {
                saw_known = true;
                if (fc == "ftyp") ctx.ftyp_seen = true;
                if (fc == "moov") ctx.moov_seen = true;
                if (fc == "mdat") ctx.mdat_seen = true;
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
                ctx.pending_atom_type     = std::string(fc);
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
        const auto& ctx = static_cast<const Mp4Context&>(base);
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
//  Mp4Plugin glue
// -----------------------------------------------------------------------------
const Signatures& Mp4Plugin::signatures() const noexcept {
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

std::unique_ptr<IFileCarver> Mp4Plugin::make_carver() {
    return std::make_unique<Mp4Carver>();
}

std::unique_ptr<IFileParser> Mp4Plugin::make_parser() {
    return std::make_unique<Mp4Parser>();
}

} // namespace DataRecovery::plugins::mp4

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::mp4 {
DATARECOVERY_REGISTER_PLUGIN(Mp4Plugin)
} // namespace DataRecovery::plugins::mp4
