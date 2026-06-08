// =============================================================================
//  DataRecovery/plugins/iiq/IiqPlugin.cpp
//
//  IIQ = Phase One RAW. It is a TIFF variant: standard "II*\0" / "MM\0*"
//  magic, an IFD0 whose Make tag reads "Phase One", and opaque RAW strip/tile
//  payload that carries no end-of-file terminator. We share the TIFF/Exif IFD
//  parsing with the rest of the camera-RAW family via
//  DataRecovery::plugins::shared::TiffWalker.
//
//  Because the stream has no terminator, the parser leans on
//  TiffWalker::predict_size() (max strip/tile offset + bytecount) to know when
//  the file is structurally complete; when the size is not derivable it accepts
//  opaque continuation fragments as MAYBE for later reconsideration.
// =============================================================================
#include "DataRecovery/plugins/iiq/IiqPlugin.h"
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

namespace DataRecovery::plugins::iiq {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

using shared::TiffWalker;

std::vector<byte> bytes_of(std::initializer_list<unsigned char> in) {
    std::vector<byte> r;
    r.reserve(in.size());
    for (unsigned char c : in) r.push_back(static_cast<byte>(c));
    return r;
}

// Case-insensitive "does `hay` contain `needle`?" over ASCII bytes. Both views
// point at already-extracted TIFF ASCII; nothing reads past their bounds.
bool icontains(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (hay.size() < needle.size()) return false;
    const auto up = [](char ch) noexcept -> char {
        const auto u = static_cast<unsigned char>(ch);
        return (u >= 'a' && u <= 'z') ? static_cast<char>(u - ('a' - 'A'))
                                      : static_cast<char>(u);
    };
    const std::size_t last = hay.size() - needle.size();
    for (std::size_t i = 0; i <= last; ++i) {
        std::size_t j = 0;
        for (; j < needle.size(); ++j) {
            if (up(hay[i + j]) != up(needle[j])) break;
        }
        if (j == needle.size()) return true;
    }
    return false;
}

constexpr std::string_view kPhaseOne = "Phase One";

} // namespace

// -----------------------------------------------------------------------------
//  IiqContext
// -----------------------------------------------------------------------------
class IiqContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                    noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s) noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  IiqCarver
// -----------------------------------------------------------------------------
class IiqCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "iiq";
        if (buf.size() < header_min_size()) return r;

        const TiffWalker::Endian e = TiffWalker::detect_endian(buf);
        if (e == TiffWalker::Endian::None) return r;

        const auto make = TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
        if (!make || !icontains(*make, kPhaseOne)) return r;

        r.hit             = true;
        r.confidence      = 0.92;
        r.consumed        = 8;   // byte order + magic + ifd0 offset field
        r.detected_subtype = std::string("iiq:") + std::string(*make);
        return r;
    }
};

// -----------------------------------------------------------------------------
//  IiqParser
// -----------------------------------------------------------------------------
class IiqParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<IiqContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<IiqContext&>(base);

        const TiffWalker::Endian e = TiffWalker::detect_endian(header_bytes);
        if (e == TiffWalker::Endian::None) return Status::InvalidArgument;

        // Parse IFD0; ascending tag order is a strong structural signal that
        // this really is a TIFF. (Parsed for its side validation; failure to
        // parse is not fatal here, the magic/endian already gate acceptance.)
        const auto ifd0 = TiffWalker::ifd0_offset(header_bytes, e);
        if (ifd0) {
            const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(header_bytes, *ifd0, e);
            if (ifd.ok) {
                (void)TiffWalker::entries_tag_ascending(header_bytes, ifd, e);
            }
        }

        // A size-less, terminator-free RAW only knows when it is done if the
        // strip/tile tables let us derive a total size.
        if (const auto predicted = TiffWalker::predict_size(header_bytes, e)) {
            ctx.set_expected_size(*predicted);
        }

        ctx.add_accepted(header_bytes.size());

        if (ctx.expected_size() > 0 && ctx.expected_size() <= ctx.accepted_bytes()) {
            ctx.mark_complete();
        }
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView buf,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<IiqContext&>(base);

        Validation v;
        v.consumed       = buf.size();
        v.logical_offset = ctx.accepted_bytes();

        if (buf.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // 1) Known total size: opaque strip/tile continuation until we fill it.
        if (ctx.expected_size() > 0) {
            if (ctx.accepted_bytes() < ctx.expected_size()) {
                const std::uint64_t remaining = ctx.expected_size() - ctx.accepted_bytes();
                const std::uint64_t take =
                    std::min<std::uint64_t>(buf.size(), remaining);
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.6;
                v.reason     = "TIFF strip continuation";
                v.consumed   = static_cast<std::size_t>(take);   // clamp; don't overshoot
                ctx.add_accepted(take);
                if (ctx.accepted_bytes() >= ctx.expected_size()) {
                    ctx.mark_complete();
                }
                return v;
            }
            // Already satisfied: nothing more belongs to this file.
            ctx.mark_complete();
            v.status   = ValidationStatus::Reject;
            v.consumed = 0;
            v.reason   = "expected size already reached";
            return v;
        }

        // 2) A chained sub-file at the fragment start: TIFF magic + a valid
        //    secondary IFD whose tags are in ascending order.
        const TiffWalker::Endian fe = TiffWalker::detect_endian(buf);
        if (fe != TiffWalker::Endian::None) {
            if (const auto sub_off = TiffWalker::ifd0_offset(buf, fe)) {
                const TiffWalker::Ifd sub = TiffWalker::parse_ifd(buf, *sub_off, fe);
                if (sub.ok && TiffWalker::entries_tag_ascending(buf, sub, fe)) {
                    v.status     = ValidationStatus::Accept;
                    v.confidence = 0.8;
                    v.reason     = "chained IFD";
                    ctx.add_accepted(buf.size());
                    return v;
                }
            }
        }

        // 3) Size unknown and not an IFD: opaque RAW payload, plausible but
        //    unprovable in isolation.
        v.status     = ValidationStatus::Maybe;
        v.confidence = 0.4;
        v.reason     = "opaque RAW payload";
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const IiqContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  IiqPlugin glue
// -----------------------------------------------------------------------------
const Signatures& IiqPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;
        Signature le;
        le.pattern           = bytes_of({0x49, 0x49, 0x2A, 0x00});   // "II*\0"
        le.offset_from_start = 0;
        le.label             = "TIFF-LE";
        sig.headers.push_back(std::move(le));

        Signature be;
        be.pattern           = bytes_of({0x4D, 0x4D, 0x00, 0x2A});   // "MM\0*"
        be.offset_from_start = 0;
        be.label             = "TIFF-BE";
        sig.headers.push_back(std::move(be));
        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> IiqPlugin::make_carver() {
    return std::make_unique<IiqCarver>();
}

std::unique_ptr<IFileParser> IiqPlugin::make_parser() {
    return std::make_unique<IiqParser>();
}

} // namespace DataRecovery::plugins::iiq

namespace DataRecovery::plugins::iiq {
DATARECOVERY_REGISTER_PLUGIN(IiqPlugin)
} // namespace DataRecovery::plugins::iiq
