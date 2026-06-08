// =============================================================================
//  DataRecovery/plugins/srw/SrwPlugin.cpp
//
//  SRW = Samsung RAW. Structurally a standard little-/big-endian TIFF whose
//  IFD0 carries Make == "SAMSUNG". The image payload is opaque strip/tile data
//  with no end-of-file marker, so the parser leans on the shared TiffWalker to
//  predict the total size from the strip/tile offset+bytecount tables; when no
//  size is derivable it accepts continuation fragments on faith.
//
//  The TIFF / Exif structure walking is shared with the rest of the camera-RAW
//  family (dng, cr2, nef, arw, ...) via DataRecovery::plugins::shared::TiffWalker.
// =============================================================================
#include "DataRecovery/plugins/srw/SrwPlugin.h"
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

namespace DataRecovery::plugins::srw {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

using shared::TiffWalker;
using Endian = TiffWalker::Endian;

// Case-insensitive "does `hay` contain `needle`?" over ASCII. `needle` must
// already be uppercase; each byte of `hay` is uppercased before comparison.
bool contains_ci_upper(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty() || hay.size() < needle.size()) return false;
    const std::size_t last = hay.size() - needle.size();
    for (std::size_t i = 0; i <= last; ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            auto c = static_cast<unsigned char>(hay[i + j]);
            if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - ('a' - 'A'));
            if (static_cast<char>(c) != needle[j]) { match = false; break; }
        }
        if (match) return true;
    }
    return false;
}

// True if IFD0 parses with strictly ascending tag order at `ifd_off` — the
// strongest cheap structural signal that this is a real TIFF/RAW.
bool ifd_ok_ascending(ByteView buf, std::uint32_t ifd_off, Endian e) noexcept {
    if (e == Endian::None) return false;
    const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(buf, ifd_off, e);
    if (!ifd.ok) return false;
    return TiffWalker::entries_tag_ascending(buf, ifd, e);
}

constexpr std::string_view kVendor = "SAMSUNG";

} // namespace

// -----------------------------------------------------------------------------
//  SrwContext
// -----------------------------------------------------------------------------
class SrwContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                    noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s) noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  SrwCarver
// -----------------------------------------------------------------------------
class SrwCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "srw";
        if (buf.size() < header_min_size()) return r;

        const Endian e = TiffWalker::detect_endian(buf);
        if (e == Endian::None) return r;

        const auto make = TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
        if (!make || !contains_ci_upper(*make, kVendor)) return r;

        r.hit             = true;
        r.confidence      = 0.92;
        r.consumed        = 8;   // TIFF magic ("II"/"MM" + 42 + ifd0 offset)
        r.detected_subtype = std::string("srw:") + std::string(*make);
        return r;
    }
};

// -----------------------------------------------------------------------------
//  SrwParser
// -----------------------------------------------------------------------------
class SrwParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<SrwContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        const Endian e = TiffWalker::detect_endian(header_bytes);
        if (e == Endian::None) return Status::InvalidArgument;

        auto& ctx = static_cast<SrwContext&>(base);

        // Parse IFD0; ascending tag order is the strong structural signal.
        if (const auto ifd0 = TiffWalker::ifd0_offset(header_bytes, e)) {
            (void)ifd_ok_ascending(header_bytes, *ifd0, e);
        }

        // A size-less, terminator-free RAW learns its end from the strip/tile
        // offset+bytecount tables when those are reachable in the header.
        if (const auto sz = TiffWalker::predict_size(header_bytes, e)) {
            ctx.set_expected_size(*sz);
        }

        ctx.add_accepted(header_bytes.size());

        if (ctx.expected_size() > 0 && ctx.expected_size() <= ctx.accepted_bytes()) {
            ctx.mark_complete();
        }
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView buf,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<SrwContext&>(base);

        Validation v;
        v.consumed       = buf.size();
        v.logical_offset = ctx.accepted_bytes();

        if (buf.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // -- 1) Size known: bleed opaque strip continuation until we hit it. --
        if (ctx.expected_size() > 0) {
            const std::uint64_t remaining = ctx.expected_size() - ctx.accepted_bytes();
            const std::uint64_t take =
                std::min<std::uint64_t>(buf.size(), remaining);

            v.status     = ValidationStatus::Accept;
            v.confidence = 0.6;
            v.reason     = "TIFF strip continuation";
            v.consumed   = static_cast<std::size_t>(take);   // clamp; no overshoot
            ctx.add_accepted(take);

            if (ctx.accepted_bytes() >= ctx.expected_size()) {
                ctx.mark_complete();
            }
            return v;
        }

        // -- 2) A chained / secondary IFD at the fragment start. -------------
        const Endian e = TiffWalker::detect_endian(buf);
        if (e != Endian::None) {
            if (ifd_ok_ascending(buf, /*ifd_off=*/0, e)) {
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.8;
                v.reason     = "chained IFD";
                ctx.add_accepted(buf.size());
                return v;
            }
        }

        // -- 3) Size unknown, opaque payload: plausible but unprovable. ------
        v.status     = ValidationStatus::Maybe;
        v.confidence = 0.4;
        v.reason     = "opaque RAW payload";
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const SrwContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
            h.note          = "expecting opaque strip/tile payload to predicted size";
        } else {
            h.note = "size unknown; expecting opaque RAW payload or chained IFD";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  SrwPlugin glue
// -----------------------------------------------------------------------------
const Signatures& SrwPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        auto bytes_of = [](std::initializer_list<unsigned char> in) {
            std::vector<byte> out;
            out.reserve(in.size());
            for (unsigned char c : in) out.push_back(static_cast<byte>(c));
            return out;
        };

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

std::unique_ptr<IFileCarver> SrwPlugin::make_carver() {
    return std::make_unique<SrwCarver>();
}

std::unique_ptr<IFileParser> SrwPlugin::make_parser() {
    return std::make_unique<SrwParser>();
}

} // namespace DataRecovery::plugins::srw

namespace DataRecovery::plugins::srw {
DATARECOVERY_REGISTER_PLUGIN(SrwPlugin)
} // namespace DataRecovery::plugins::srw
