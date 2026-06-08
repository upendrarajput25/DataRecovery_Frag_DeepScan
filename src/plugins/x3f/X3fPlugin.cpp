// =============================================================================
//  DataRecovery/plugins/x3f/X3fPlugin.cpp
//
//  X3F = Sigma Foveon RAW. Unlike the rest of the camera-RAW family this is
//  NOT a plain TIFF container: it opens with its own "FOVb" magic and keeps
//  its directory at the very end of the file. The image data has no leading
//  size field and no byte EOF marker, so the parser treats the payload as an
//  opaque, terminator-free stream and leans on the embedded TIFF-style IFDs
//  (when present) for structural confirmation, sharing the IFD walk with the
//  rest of the RAW family via DataRecovery::plugins::shared::TiffWalker.
// =============================================================================
#include "DataRecovery/plugins/x3f/X3fPlugin.h"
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

namespace DataRecovery::plugins::x3f {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

using shared::TiffWalker;
using Endian = TiffWalker::Endian;

// "FOVb" container magic at +0.
constexpr unsigned char kMagic[4] = { 0x46, 0x4F, 0x56, 0x62 };

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

// Exact "FOVb" check at the start of `buf` (no generic TIFF magic).
bool has_fovb_magic(ByteView buf) noexcept {
    if (buf.size() < 4) return false;
    return std::memcmp(buf.data(), kMagic, 4) == 0;
}

// A fragment that begins with a parseable, tag-ascending IFD is a chained IFD
// (sub-image / property directory) within the same RAW.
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
//  X3fContext
// -----------------------------------------------------------------------------
class X3fContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s)  noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  X3fCarver
// -----------------------------------------------------------------------------
class X3fCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "x3f";
        if (buf.size() < header_min_size()) return r;

        // Confirm the bespoke "FOVb" magic ourselves before anything else.
        if (!has_fovb_magic(buf)) return r;

        r.hit        = true;
        r.confidence = 0.95;
        r.consumed   = 8;   // FOVb magic + version word

        // Make/Model can be carried in an embedded TIFF property directory;
        // surface it as a subtype when reachable. Endian is forced Little for
        // the FOVb container.
        const std::optional<std::string_view> make =
            TiffWalker::string_tag(buf, Endian::Little, TiffWalker::kTagMake);
        if (make.has_value()) {
            r.detected_subtype = std::string("x3f:") + std::string(*make);
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  X3fParser
// -----------------------------------------------------------------------------
class X3fParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<X3fContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (!has_fovb_magic(header_bytes)) return Status::InvalidArgument;

        auto& ctx = static_cast<X3fContext&>(base);

        // The FOVb container is little-endian; force that byte order rather
        // than sniffing a TIFF "II"/"MM" header that is not present at +0.
        const Endian e = Endian::Little;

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
        auto& ctx = static_cast<X3fContext&>(base);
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

        // -- 2) A chained secondary IFD (sub-image / property directory).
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
        const auto& ctx = static_cast<const X3fContext&>(base);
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
//  X3fPlugin glue
// -----------------------------------------------------------------------------
const Signatures& X3fPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;

        Signature h;
        h.pattern           = str_to_bytes(std::string_view("\x46\x4F\x56\x62", 4)); // "FOVb"
        h.offset_from_start = 0;
        h.label             = "FOVb";
        sig.headers.push_back(std::move(h));

        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> X3fPlugin::make_carver() {
    return std::make_unique<X3fCarver>();
}

std::unique_ptr<IFileParser> X3fPlugin::make_parser() {
    return std::make_unique<X3fParser>();
}

} // namespace DataRecovery::plugins::x3f

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::x3f {
DATARECOVERY_REGISTER_PLUGIN(X3fPlugin)
} // namespace DataRecovery::plugins::x3f
