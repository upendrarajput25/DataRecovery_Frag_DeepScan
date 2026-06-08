// =============================================================================
//  DataRecovery/plugins/dng/DngPlugin.cpp
//
//  Adobe DNG = standard TIFF/EP container distinguished by the DNGVersion tag
//  (0xC612) in IFD0. We share the byte-order-aware IFD walker with the rest of
//  the camera-RAW family via DataRecovery::plugins::shared::TiffWalker.
//
//  DNG has no end-of-file terminator: strip/tile pixel data is opaque and the
//  file simply ends. The parser therefore relies on TiffWalker::predict_size
//  (max strip/tile offset + bytecount) to know when the stream is complete.
// =============================================================================
#include "DataRecovery/plugins/dng/DngPlugin.h"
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

namespace DataRecovery::plugins::dng {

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

// True if the IFD at offset 0 of `buf` parses and its entries are in strictly
// ascending tag order — the signature of a real (chained) TIFF IFD.
bool fragment_starts_with_ifd(ByteView buf, Endian e) noexcept {
    const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(buf, 0, e);
    if (!ifd.ok) return false;
    return TiffWalker::entries_tag_ascending(buf, ifd, e);
}

} // namespace

// -----------------------------------------------------------------------------
//  DngContext
// -----------------------------------------------------------------------------
class DngContext final : public ParserContext {
public:
    bool ifd0_ok       = false;   // IFD0 parsed with ascending tags
    bool size_from_ifd = false;   // expected_size came from predict_size

    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                    noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s) noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  DngCarver
// -----------------------------------------------------------------------------
class DngCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "dng";
        if (buf.size() < header_min_size()) return r;

        const Endian e = TiffWalker::detect_endian(buf);
        if (e == Endian::None) return r;

        if (!TiffWalker::has_tag(buf, e, TiffWalker::kTagDngVersion)) return r;

        r.hit        = true;
        r.confidence = 0.94;
        r.consumed   = 8;

        if (const auto make = TiffWalker::string_tag(buf, e, TiffWalker::kTagMake)) {
            std::string sub = "dng:";
            sub.append(make->data(), make->size());
            r.detected_subtype = std::move(sub);
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  DngParser
// -----------------------------------------------------------------------------
class DngParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<DngContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        const Endian e = TiffWalker::detect_endian(header_bytes);
        if (e == Endian::None) return Status::InvalidArgument;

        auto& ctx = static_cast<DngContext&>(base);

        // Parse IFD0; ascending tag order is a strong structural signal that
        // this is a real TIFF. Not fatal if the IFD spills past this header
        // block — the magic/endian already gated us in.
        const auto ifd0_off = TiffWalker::ifd0_offset(header_bytes, e);
        if (ifd0_off.has_value()) {
            const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(header_bytes, *ifd0_off, e);
            if (ifd.ok && TiffWalker::entries_tag_ascending(header_bytes, ifd, e)) {
                ctx.ifd0_ok = true;
            }
        }

        // A size-less, terminator-free RAW knows it is done only via the size
        // predicted from IFD0 strip/tile offset+bytecount tags.
        const auto predicted = TiffWalker::predict_size(header_bytes, e);
        if (predicted.has_value()) {
            ctx.set_expected_size(*predicted);
            ctx.size_from_ifd = true;
        }

        ctx.add_accepted(header_bytes.size());

        if (ctx.expected_size() > 0 && ctx.expected_size() <= ctx.accepted_bytes()) {
            ctx.mark_complete();
        }
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<DngContext&>(base);
        Validation v;
        v.consumed       = candidate.size();
        v.logical_offset = ctx.accepted_bytes();

        if (candidate.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // -- 1) Known total size: strip/tile data is opaque, count it off. ----
        const std::uint64_t expected = ctx.expected_size();
        if (expected > 0) {
            const std::uint64_t already = ctx.accepted_bytes();
            if (already < expected) {
                const std::uint64_t remaining = expected - already;
                // Clamp so we never overshoot the predicted total size.
                const std::uint64_t take =
                    std::min<std::uint64_t>(candidate.size(), remaining);

                v.status     = ValidationStatus::Accept;
                v.confidence = 0.6;
                v.reason     = "TIFF strip continuation";
                v.consumed   = static_cast<std::size_t>(take);
                ctx.add_accepted(take);

                if (ctx.accepted_bytes() >= expected) {
                    ctx.mark_complete();
                }
                return v;
            }
            // Already satisfied: nothing more is owed.
            v.status   = ValidationStatus::Reject;
            v.reason   = "expected size already reached";
            v.consumed = 0;
            ctx.mark_complete();
            return v;
        }

        // -- 2) A fragment that itself begins with a valid chained IFD. -------
        const Endian e = TiffWalker::detect_endian(candidate);
        if (e == Endian::None) {
            if (fragment_starts_with_ifd(candidate, Endian::Little)
                || fragment_starts_with_ifd(candidate, Endian::Big)) {
                ctx.add_accepted(candidate.size());
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.8;
                v.reason     = "chained IFD";
                return v;
            }
        }

        // -- 3) Size unknown and bytes are opaque: plausible but unprovable ----
        v.status     = ValidationStatus::Maybe;
        v.confidence = 0.4;
        v.reason     = "opaque RAW payload";
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const DngContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
            h.note          = "expecting strip/tile pixel data to predicted size";
        } else {
            h.note = "size unknown; expecting opaque RAW payload or chained IFD";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  DngPlugin glue
// -----------------------------------------------------------------------------
const Signatures& DngPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;
        Signature le;
        le.pattern           = str_to_bytes(std::string_view("\x49\x49\x2A\x00", 4));  // "II*\0"
        le.offset_from_start = 0;
        le.label             = "TIFF-LE";
        sig.headers.push_back(std::move(le));

        Signature be;
        be.pattern           = str_to_bytes(std::string_view("\x4D\x4D\x00\x2A", 4));  // "MM\0*"
        be.offset_from_start = 0;
        be.label             = "TIFF-BE";
        sig.headers.push_back(std::move(be));
        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> DngPlugin::make_carver() {
    return std::make_unique<DngCarver>();
}

std::unique_ptr<IFileParser> DngPlugin::make_parser() {
    return std::make_unique<DngParser>();
}

} // namespace DataRecovery::plugins::dng

namespace DataRecovery::plugins::dng {
DATARECOVERY_REGISTER_PLUGIN(DngPlugin)
} // namespace DataRecovery::plugins::dng
