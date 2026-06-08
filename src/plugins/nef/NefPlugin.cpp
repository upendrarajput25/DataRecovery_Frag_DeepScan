// =============================================================================
//  DataRecovery/plugins/nef/NefPlugin.cpp
//
//  NEF = Nikon Electronic Format, a standard-TIFF container (II*\0 / MM\0*)
//  whose IFD0 Make tag reads "NIKON CORPORATION". We share the TIFF/Exif IFD
//  parser with the rest of the camera-RAW family via
//  DataRecovery::plugins::shared::TiffWalker.
//
//  A RAW file has no byte-level EOF terminator: the parser learns when it is
//  done from the strip/tile offset+bytecount tags (TiffWalker::predict_size).
// =============================================================================
#include "DataRecovery/plugins/nef/NefPlugin.h"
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

namespace DataRecovery::plugins::nef {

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

// Case-insensitive "haystack contains needle" over ASCII. `needle` must be
// supplied already upper-cased; `hay` is upper-cased byte by byte as we scan.
bool contains_ci(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (hay.size() < needle.size()) return false;
    const std::size_t last = hay.size() - needle.size();
    for (std::size_t i = 0; i <= last; ++i) {
        std::size_t j = 0;
        for (; j < needle.size(); ++j) {
            auto hc = static_cast<unsigned char>(hay[i + j]);
            if (hc >= 'a' && hc <= 'z') hc = static_cast<unsigned char>(hc - ('a' - 'A'));
            if (hc != static_cast<unsigned char>(needle[j])) break;
        }
        if (j == needle.size()) return true;
    }
    return false;
}

} // namespace

// -----------------------------------------------------------------------------
//  NefContext
// -----------------------------------------------------------------------------
class NefContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                    noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s) noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  NefCarver
// -----------------------------------------------------------------------------
class NefCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "nef";
        if (buf.size() < header_min_size()) return r;

        const Endian e = TiffWalker::detect_endian(buf);
        if (e == Endian::None) return r;

        const auto make = TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
        if (!make || !contains_ci(*make, "NIKON")) return r;

        r.hit              = true;
        r.confidence       = 0.92;
        r.consumed         = 8;     // II/MM + magic42 + ifd0-offset
        r.detected_subtype = std::string("nef:") + std::string(*make);
        return r;
    }
};

// -----------------------------------------------------------------------------
//  NefParser
// -----------------------------------------------------------------------------
class NefParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<NefContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        const Endian e = TiffWalker::detect_endian(header_bytes);
        if (e == Endian::None) return Status::InvalidArgument;

        auto& ctx = static_cast<NefContext&>(base);

        // Parse IFD0; ascending tag order is a strong structural signal.
        const auto ifd0_off = TiffWalker::ifd0_offset(header_bytes, e);
        if (ifd0_off) {
            const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(header_bytes, *ifd0_off, e);
            if (ifd.ok) {
                (void)TiffWalker::entries_tag_ascending(header_bytes, ifd, e);
            }
        }

        // A size-less, terminator-free RAW learns its length from the
        // strip/tile offset+bytecount tags when they are reachable.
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
        auto& ctx = static_cast<NefContext&>(base);
        Validation v;
        v.consumed       = candidate.size();
        v.logical_offset = ctx.accepted_bytes();

        if (candidate.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // -- 1) Known total size: stream opaque strip data until we reach it ---
        const std::uint64_t expected = ctx.expected_size();
        if (expected > 0) {
            const std::uint64_t already = ctx.accepted_bytes();
            if (already < expected) {
                const std::uint64_t remaining = expected - already;
                const std::uint64_t take =
                    std::min<std::uint64_t>(candidate.size(), remaining);
                ctx.add_accepted(take);
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.6;
                v.consumed   = static_cast<std::size_t>(take);   // clamp; no overshoot
                v.reason     = "TIFF strip continuation";
                if (ctx.accepted_bytes() >= expected) ctx.mark_complete();
                return v;
            }
            // Already satisfied: nothing more is owed.
            ctx.mark_complete();
            v.status     = ValidationStatus::Reject;
            v.confidence = 0.0;
            v.consumed   = 0;
            v.reason     = "expected size already reached";
            return v;
        }

        // -- 2) Size unknown: a chained secondary IFD is a strong signal ------
        const Endian e = TiffWalker::detect_endian(candidate);
        if (e != Endian::None) {
            const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(candidate, 0, e);
            if (ifd.ok && TiffWalker::entries_tag_ascending(candidate, ifd, e)) {
                ctx.add_accepted(candidate.size());
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.8;
                v.reason     = "chained IFD";
                return v;
            }
        }

        // -- 3) Opaque RAW payload, size unknown: plausible but unprovable ----
        v.status     = ValidationStatus::Maybe;
        v.confidence = 0.4;
        v.reason     = "opaque RAW payload";
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const NefContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
            h.note          = "expecting TIFF strip/tile data to declared size";
        } else {
            h.note = "expecting opaque RAW payload or chained IFD";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  NefPlugin glue
// -----------------------------------------------------------------------------
const Signatures& NefPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;

        Signature le;
        le.pattern           = str_to_bytes(std::string_view("\x49\x49\x2A\x00", 4));
        le.offset_from_start = 0;
        le.label             = "TIFF-LE";
        sig.headers.push_back(std::move(le));

        Signature beh;
        beh.pattern           = str_to_bytes(std::string_view("\x4D\x4D\x00\x2A", 4));
        beh.offset_from_start = 0;
        beh.label             = "TIFF-BE";
        sig.headers.push_back(std::move(beh));

        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> NefPlugin::make_carver() {
    return std::make_unique<NefCarver>();
}

std::unique_ptr<IFileParser> NefPlugin::make_parser() {
    return std::make_unique<NefParser>();
}

} // namespace DataRecovery::plugins::nef

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::nef {
DATARECOVERY_REGISTER_PLUGIN(NefPlugin)
} // namespace DataRecovery::plugins::nef
