// =============================================================================
//  DataRecovery/plugins/arw/ArwPlugin.cpp
//
//  ARW = Sony RAW. A TIFF/Exif container (standard "II*\0" / "MM\0*" magic)
//  whose IFD0 carries the Make/Model tags and points at large, opaque
//  strip/tile payloads. There is no byte EOF terminator: the file ends when
//  the strip/tile extents predicted from IFD0 are satisfied. We share the
//  TIFF/Exif IFD parsing with the rest of the camera-RAW family via
//  DataRecovery::plugins::shared::TiffWalker.
// =============================================================================
#include "DataRecovery/plugins/arw/ArwPlugin.h"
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

namespace DataRecovery::plugins::arw {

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

// Case-insensitive "haystack contains needle". `needle` must already be
// uppercase; each haystack byte is uppercased before comparison.
bool contains_ci(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (haystack.size() < needle.size()) return false;
    const std::size_t last = haystack.size() - needle.size();
    for (std::size_t i = 0; i <= last; ++i) {
        std::size_t j = 0;
        for (; j < needle.size(); ++j) {
            unsigned char hc = static_cast<unsigned char>(haystack[i + j]);
            if (hc >= 'a' && hc <= 'z') hc = static_cast<unsigned char>(hc - ('a' - 'A'));
            if (hc != static_cast<unsigned char>(needle[j])) break;
        }
        if (j == needle.size()) return true;
    }
    return false;
}

// A fragment that begins with a parseable, tag-ascending IFD is a chained IFD
// (sub-image / thumbnail directory) within the same RAW.
bool begins_with_secondary_ifd(ByteView buf) noexcept {
    const Endian e = TiffWalker::detect_endian(buf);
    if (e == Endian::None) {
        // A bare IFD has no TIFF header; try parsing one directly at offset 0
        // under both byte orders.
        const TiffWalker::Ifd le = TiffWalker::parse_ifd(buf, 0, Endian::Little);
        if (le.ok && TiffWalker::entries_tag_ascending(buf, le, Endian::Little)) return true;
        const TiffWalker::Ifd be = TiffWalker::parse_ifd(buf, 0, Endian::Big);
        if (be.ok && TiffWalker::entries_tag_ascending(buf, be, Endian::Big)) return true;
        return false;
    }
    const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(buf, 0, e);
    return ifd.ok && TiffWalker::entries_tag_ascending(buf, ifd, e);
}

} // namespace

// -----------------------------------------------------------------------------
//  ArwContext
// -----------------------------------------------------------------------------
class ArwContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s)  noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  ArwCarver
// -----------------------------------------------------------------------------
class ArwCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "arw";
        if (buf.size() < header_min_size()) return r;

        const Endian e = TiffWalker::detect_endian(buf);
        if (e == Endian::None) return r;

        const std::optional<std::string_view> make =
            TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
        if (!make.has_value() || !contains_ci(*make, "SONY")) return r;

        r.hit             = true;
        r.confidence      = 0.92;
        r.consumed        = 8;   // TIFF magic + IFD0 offset
        r.detected_subtype = std::string("arw:") + std::string(*make);
        return r;
    }
};

// -----------------------------------------------------------------------------
//  ArwParser
// -----------------------------------------------------------------------------
class ArwParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<ArwContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        const Endian e = TiffWalker::detect_endian(header_bytes);
        if (e == Endian::None) return Status::InvalidArgument;

        auto& ctx = static_cast<ArwContext&>(base);

        const std::optional<std::uint32_t> ifd0 =
            TiffWalker::ifd0_offset(header_bytes, e);
        if (ifd0.has_value()) {
            const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(header_bytes, *ifd0, e);
            if (ifd.ok) {
                // entries_tag_ascending is a strong structural signal; predicting
                // the total size from strip/tile extents is how a terminator-free
                // RAW knows when it is done.
                (void)TiffWalker::entries_tag_ascending(header_bytes, ifd, e);
                const std::optional<std::uint64_t> predicted =
                    TiffWalker::predict_size(header_bytes, e);
                if (predicted.has_value()) ctx.set_expected_size(*predicted);
            }
        }

        ctx.add_accepted(header_bytes.size());

        if (ctx.expected_size() > 0 && ctx.expected_size() <= ctx.accepted_bytes()) {
            ctx.mark_complete();
        }
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<ArwContext&>(base);
        Validation v;
        v.consumed       = candidate.size();
        v.logical_offset = ctx.accepted_bytes();

        if (candidate.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // -- 1) Size-driven path: bleed opaque strip/tile bytes until the
        //       predicted extent is satisfied.
        const std::uint64_t expected = ctx.expected_size();
        if (expected > 0 && ctx.accepted_bytes() < expected) {
            const std::uint64_t remaining = expected - ctx.accepted_bytes();
            const std::uint64_t take =
                std::min<std::uint64_t>(candidate.size(), remaining);

            v.status     = ValidationStatus::Accept;
            v.confidence = 0.6;
            v.reason     = "TIFF strip continuation";
            v.consumed   = static_cast<std::size_t>(take);  // clamp; never overshoot
            ctx.add_accepted(take);

            if (ctx.accepted_bytes() >= expected) ctx.mark_complete();
            return v;
        }

        // -- 2) A chained secondary IFD (sub-image / thumbnail directory).
        if (begins_with_secondary_ifd(candidate)) {
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.8;
            v.reason     = "chained IFD";
            v.consumed   = candidate.size();
            ctx.add_accepted(candidate.size());
            return v;
        }

        // -- 3) Size unknown, payload opaque: plausible but unprovable alone.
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
        const auto& ctx = static_cast<const ArwContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
            h.note          = "expecting TIFF strip/tile payload up to predicted size";
        } else {
            h.note = "size unknown; expecting opaque RAW payload or chained IFD";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  ArwPlugin glue
// -----------------------------------------------------------------------------
const Signatures& ArwPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;

        Signature le;
        le.pattern           = str_to_bytes(std::string_view("\x49\x49\x2A\x00", 4)); // "II*\0"
        le.offset_from_start = 0;
        le.label             = "TIFF-LE";
        sig.headers.push_back(std::move(le));

        Signature be;
        be.pattern           = str_to_bytes(std::string_view("\x4D\x4D\x00\x2A", 4)); // "MM\0*"
        be.offset_from_start = 0;
        be.label             = "TIFF-BE";
        sig.headers.push_back(std::move(be));

        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> ArwPlugin::make_carver() {
    return std::make_unique<ArwCarver>();
}

std::unique_ptr<IFileParser> ArwPlugin::make_parser() {
    return std::make_unique<ArwParser>();
}

} // namespace DataRecovery::plugins::arw

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::arw {
DATARECOVERY_REGISTER_PLUGIN(ArwPlugin)
} // namespace DataRecovery::plugins::arw
