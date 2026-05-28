// =============================================================================
//  DataRecovery/plugins/mov/MovPlugin.cpp
//
//  QuickTime .mov uses the ISO Base Media File Format. Modern .mov files
//  begin with a 'ftyp' atom whose major brand is "qt  " (note trailing
//  spaces). Older QuickTime files start with a top-level 'moov' atom
//  directly. We accept either.
// =============================================================================
#include "DataRecovery/plugins/mov/MovPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/IsoBmffWalker.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <cstring>

namespace DataRecovery::plugins::mov {

namespace {
using shared::IsoBmffWalker;

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

bool is_qt_brand(ByteView buf) noexcept {
    // 'ftyp' major-brand at +8 must be "qt  " (q,t,space,space).
    if (buf.size() < 12) return false;
    return buf[8] == byte{'q'} && buf[9] == byte{'t'}
        && buf[10] == byte{' '} && buf[11] == byte{' '};
}

} // namespace

class MovContext final : public ParserContext {
public:
    bool ftyp_seen = false;
    bool moov_seen = false;
    bool mdat_seen = false;
    std::uint64_t pending_payload_bytes = 0;
    std::string   pending_atom_type;
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class MovCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "mov";
        // Path 1: ftyp@+4 with major-brand "qt  ".
        if (IsoBmffWalker::has_ftyp_at_offset_4(buf) && is_qt_brand(buf)) {
            r.hit = true; r.confidence = 0.94; r.consumed = 12;
            r.detected_subtype = "mov:qt";
            return r;
        }
        // Path 2: top-level 'moov' atom (legacy QuickTime).
        const auto a = IsoBmffWalker::parse_at(buf, 0);
        if (a.ok && a.fourcc == "moov") {
            r.hit = true; r.confidence = 0.85; r.consumed = 8;
            r.detected_subtype = "mov:legacy-moov";
            return r;
        }
        // Path 3: ftyp@+4 without qt brand - low confidence (mp4 plugin will
        // typically win at higher confidence for those).
        if (IsoBmffWalker::has_ftyp_at_offset_4(buf)) {
            r.hit = true; r.confidence = 0.30; r.consumed = 8;
            return r;
        }
        return r;
    }
};

class MovParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<MovContext>(); }

    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (hdr.size() < 8) return Status::InvalidArgument;
        const auto first = IsoBmffWalker::parse_at(hdr, 0);
        if (!first.ok) return Status::InvalidArgument;
        if (first.fourcc != "ftyp" && first.fourcc != "moov") return Status::InvalidArgument;
        auto& c = static_cast<MovContext&>(base);

        // Walk every atom we can see inside the header block, set pending
        // payload from the LAST atom that overflows the block.
        std::size_t cursor = 0;
        std::string last_atom_type;
        while (cursor + 8 <= hdr.size()) {
            const auto a = IsoBmffWalker::parse_at(hdr, cursor);
            if (!a.ok) break;
            if (a.fourcc == "ftyp") c.ftyp_seen = true;
            if (a.fourcc == "moov") c.moov_seen = true;
            if (a.fourcc == "mdat") c.mdat_seen = true;
            last_atom_type = std::string(a.fourcc);
            if (a.size == 0) { cursor = hdr.size(); break; }
            if (cursor + a.size > hdr.size()) {
                c.pending_payload_bytes = (cursor + a.size) - hdr.size();
                c.pending_atom_type     = last_atom_type;
                cursor = hdr.size();
                break;
            }
            cursor += static_cast<std::size_t>(a.size);
        }
        c.add_accepted(hdr.size());
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<MovContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        if (buf.empty()) {
            v.status = ValidationStatus::Reject; v.reason = "empty"; return v;
        }
        std::size_t cursor = 0;
        const std::uint64_t pending_before = c.pending_payload_bytes;
        if (c.pending_payload_bytes > 0) {
            const std::size_t take = static_cast<std::size_t>(
                std::min<std::uint64_t>(buf.size(), c.pending_payload_bytes));
            c.pending_payload_bytes -= take;
            cursor += take;
        }
        const bool consumed_pending = (pending_before > 0 && cursor > 0);

        std::size_t atoms = 0;
        bool saw_known = false;
        while (cursor + 8 <= buf.size()) {
            const auto a = IsoBmffWalker::parse_at(buf, cursor);
            if (!a.ok) break;
            if (IsoBmffWalker::is_known_top_level(a.fourcc)) {
                saw_known = true;
                if (a.fourcc == "ftyp") c.ftyp_seen = true;
                if (a.fourcc == "moov") c.moov_seen = true;
                if (a.fourcc == "mdat") c.mdat_seen = true;
            }
            ++atoms;
            if (a.size == 0) { cursor = buf.size(); break; }
            if (cursor + a.size > buf.size()) {
                c.pending_payload_bytes = (cursor + a.size) - buf.size();
                c.pending_atom_type = std::string(a.fourcc);
                cursor = buf.size();
                break;
            }
            cursor += static_cast<std::size_t>(a.size);
        }

        if (atoms == 0 && !consumed_pending) {
            v.status = ValidationStatus::Reject; v.reason = "no atom header"; return v;
        }
        if (saw_known) {
            v.status = ValidationStatus::Accept; v.confidence = 0.85;
            v.reason = "known top-level atom(s)";
        } else if (atoms > 0) {
            v.status = ValidationStatus::Maybe; v.confidence = 0.45;
            v.reason = "atom headers parse but unknown type";
        } else {
            v.status = ValidationStatus::Accept; v.confidence = 0.65;
            v.reason = "absorbed pending atom payload";
        }
        if (v.status == ValidationStatus::Accept) {
            const std::uint64_t take = (cursor == buf.size()) ? buf.size() : cursor;
            c.add_accepted(take);
            v.consumed = static_cast<std::size_t>(take);
            if (c.ftyp_seen && c.moov_seen && c.mdat_seen && c.pending_payload_bytes == 0) {
                c.mark_complete();
            }
        }
        return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& MovPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h1; h1.pattern = str_to_bytes("ftyp"); h1.offset_from_start = 4; h1.label = "ftyp@+4";
        sig.headers.push_back(std::move(h1));
        Signature h2; h2.pattern = str_to_bytes("moov"); h2.offset_from_start = 4; h2.label = "moov@+4";
        sig.headers.push_back(std::move(h2));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> MovPlugin::make_carver() { return std::make_unique<MovCarver>(); }
std::unique_ptr<IFileParser> MovPlugin::make_parser() { return std::make_unique<MovParser>(); }

} // namespace DataRecovery::plugins::mov

namespace DataRecovery::plugins::mov {
DATARECOVERY_REGISTER_PLUGIN(MovPlugin)
} // namespace
