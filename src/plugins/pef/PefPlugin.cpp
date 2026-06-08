// =============================================================================
//  DataRecovery/plugins/pef/PefPlugin.cpp
//
//  PEF (Pentax Electronic Format) is a standard-magic TIFF container whose
//  IFD0 Make tag reads "PENTAX". The strip/tile data is opaque sensor bytes
//  and there is no end-of-file marker, so the parser leans on the shared
//  TiffWalker to predict total size from the strip/tile offset+bytecount
//  tables; absent that, fragments are accepted as opaque RAW payload.
// =============================================================================
#include "DataRecovery/plugins/pef/PefPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/TiffWalker.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery::plugins::pef {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

using shared::TiffWalker;
using Endian = TiffWalker::Endian;

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

// Case-insensitive "haystack contains needle". `needle` is expected to be an
// uppercase ASCII literal; `hay` bytes are uppercased before comparison.
bool icontains_upper(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (hay.size() < needle.size()) return false;
    const std::size_t last = hay.size() - needle.size();
    for (std::size_t i = 0; i <= last; ++i) {
        std::size_t k = 0;
        for (; k < needle.size(); ++k) {
            unsigned char ch = static_cast<unsigned char>(hay[i + k]);
            if (ch >= 'a' && ch <= 'z') ch = static_cast<unsigned char>(ch - ('a' - 'A'));
            if (ch != static_cast<unsigned char>(needle[k])) break;
        }
        if (k == needle.size()) return true;
    }
    return false;
}

// True when the IFD at offset 0 of `buf` parses cleanly with ascending tags.
bool fragment_starts_with_ifd(ByteView buf, Endian e) noexcept {
    if (e == Endian::None) return false;
    const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(buf, 0, e);
    if (!ifd.ok) return false;
    return TiffWalker::entries_tag_ascending(buf, ifd, e);
}

constexpr std::string_view kMakeNeedle = "PENTAX";

} // namespace

// -----------------------------------------------------------------------------
//  PefContext
// -----------------------------------------------------------------------------
class PefContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s)  noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  PefCarver
// -----------------------------------------------------------------------------
class PefCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "pef";
        if (buf.size() < 16) return r;

        const Endian e = TiffWalker::detect_endian(buf);
        if (e == Endian::None) return r;

        const auto make = TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
        if (!make || !icontains_upper(*make, kMakeNeedle)) return r;

        r.hit             = true;
        r.confidence      = 0.92;
        r.consumed        = 8;   // TIFF magic + IFD0 offset
        r.detected_subtype = std::string("pef:") + std::string(*make);
        return r;
    }
};

// -----------------------------------------------------------------------------
//  PefParser
// -----------------------------------------------------------------------------
class PefParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<PefContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        const Endian e = TiffWalker::detect_endian(header_bytes);
        if (e == Endian::None) return Status::InvalidArgument;

        auto& ctx = static_cast<PefContext&>(base);

        // Parse IFD0; ascending tag order is a strong structural signal.
        const auto ifd0_off = TiffWalker::ifd0_offset(header_bytes, e);
        if (ifd0_off) {
            const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(header_bytes, *ifd0_off, e);
            if (ifd.ok) {
                (void)TiffWalker::entries_tag_ascending(header_bytes, ifd, e);
            }
        }

        // A size-less, terminator-free RAW knows when it is done only via the
        // strip/tile offset+bytecount tables.
        if (const auto predicted = TiffWalker::predict_size(header_bytes, e)) {
            ctx.set_expected_size(*predicted);
        }

        ctx.add_accepted(header_bytes.size());

        if (ctx.expected_size() > 0 && ctx.expected_size() <= ctx.accepted_bytes()) {
            ctx.mark_complete();
        }
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<PefContext&>(base);
        Validation v;
        v.consumed       = candidate.size();
        v.logical_offset = ctx.accepted_bytes();

        if (candidate.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // -- 1) Known total size: bleed off opaque strip/tile bytes. --------
        const std::uint64_t expected = ctx.expected_size();
        if (expected > 0) {
            const std::uint64_t accepted = ctx.accepted_bytes();
            if (accepted < expected) {
                const std::uint64_t remaining = expected - accepted;
                const std::size_t take = static_cast<std::size_t>(
                    std::min<std::uint64_t>(candidate.size(), remaining));
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.6;
                v.reason     = "TIFF strip continuation";
                v.consumed   = take;
                ctx.add_accepted(static_cast<std::uint64_t>(take));
                if (ctx.accepted_bytes() >= expected) {
                    ctx.mark_complete();
                }
                return v;
            }
            // Already at/over the predicted size: nothing more belongs here.
            v.status = ValidationStatus::Reject;
            v.reason = "past predicted size";
            ctx.mark_complete();
            return v;
        }

        // -- 2) A chained secondary IFD is a confident structural match. -----
        const Endian e = TiffWalker::detect_endian(candidate);
        if (fragment_starts_with_ifd(candidate, e)) {
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.8;
            v.reason     = "chained IFD";
            v.consumed   = candidate.size();
            ctx.add_accepted(candidate.size());
            return v;
        }

        // -- 3) Size unknown, opaque payload: plausible but unprovable. ------
        v.status     = ValidationStatus::Maybe;
        v.confidence = 0.4;
        v.reason     = "opaque RAW payload";
        v.consumed   = candidate.size();
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const PefContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
            h.note          = "expecting remaining TIFF strip/tile bytes";
        } else {
            h.note = "expecting opaque RAW payload or chained IFD";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  PefPlugin glue
// -----------------------------------------------------------------------------
const Signatures& PefPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;
        Signature le;
        le.pattern           = str_to_bytes(std::string_view("\x49\x49\x2A\x00", 4));
        le.offset_from_start = 0;
        le.label             = "TIFF-LE";
        sig.headers.push_back(std::move(le));

        Signature be;
        be.pattern           = str_to_bytes(std::string_view("\x4D\x4D\x00\x2A", 4));
        be.offset_from_start = 0;
        be.label             = "TIFF-BE";
        sig.headers.push_back(std::move(be));
        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> PefPlugin::make_carver() {
    return std::make_unique<PefCarver>();
}

std::unique_ptr<IFileParser> PefPlugin::make_parser() {
    return std::make_unique<PefParser>();
}

} // namespace DataRecovery::plugins::pef

namespace DataRecovery::plugins::pef {
DATARECOVERY_REGISTER_PLUGIN(PefPlugin)
} // namespace DataRecovery::plugins::pef
