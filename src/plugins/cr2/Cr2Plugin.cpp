// =============================================================================
//  DataRecovery/plugins/cr2/Cr2Plugin.cpp
//
//  CR2 (Canon RAW v2) is a little-endian TIFF whose header carries a small
//  Canon-specific marker right after the standard TIFF preamble:
//
//      [ "II" ][ u16 42 ][ u32 ifd0_off ][ "CR" ][ u8 2 ][ u8 ver_minor ]
//                                          ^+8    ^+10
//
//  Structurally it is a plain TIFF, so we lean on the shared TiffWalker for
//  endian detection, IFD parsing, tag lookups, and size prediction. The file
//  has no end-of-file terminator: strip/tile payloads are opaque bytes and the
//  only way to know when we are done is the size predicted from the IFD0
//  strip/tile offset+bytecount tags.
// =============================================================================
#include "DataRecovery/plugins/cr2/Cr2Plugin.h"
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

namespace DataRecovery::plugins::cr2 {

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

// The CR2 marker: bytes +8..+9 == "CR", byte +10 == 0x02.
bool has_cr2_marker(ByteView buf) noexcept {
    if (buf.size() < 11) return false;
    return static_cast<unsigned char>(buf[8])  == 0x43   // 'C'
        && static_cast<unsigned char>(buf[9])  == 0x52   // 'R'
        && static_cast<unsigned char>(buf[10]) == 0x02;  // CR2 major version
}

// Lower-cased copy of an ASCII view, for building a stable subtype tag. CR2
// Make tags vary in case across firmware ("Canon" / "CANON"); folding to a
// single case keeps the subtype string stable for downstream identification.
std::string to_lower_ascii(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (char ch : value) {
        auto c = static_cast<unsigned char>(ch);
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c + ('a' - 'A'));
        out.push_back(static_cast<char>(c));
    }
    return out;
}

} // namespace

// -----------------------------------------------------------------------------
//  Cr2Context
// -----------------------------------------------------------------------------
class Cr2Context final : public ParserContext {
public:
    bool ifd0_ok       = false;   // IFD0 parsed with ascending tags
    bool size_from_ifd = false;   // expected_size came from predict_size

    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s)  noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  Cr2Carver
// -----------------------------------------------------------------------------
class Cr2Carver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "cr2";

        // Only header_min_size() bytes are guaranteed; bound every read.
        if (buf.size() < 16) return r;

        // Must be a little-endian TIFF; big-endian rules out CR2.
        const Endian e = TiffWalker::detect_endian(buf);
        if (e == Endian::None) return r;
        if (e != Endian::Little) return r;

        // The Canon CR2 marker is the distinguishing signal.
        if (!has_cr2_marker(buf)) return r;

        r.hit        = true;
        r.confidence = 0.95;
        r.consumed   = 8;   // standard TIFF preamble length ("II" + 42 + ifd0_off)

        // Tag the subtype with the camera maker when reachable.
        const auto make = TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
        if (make.has_value() && !make->empty()) {
            r.detected_subtype = "cr2:" + to_lower_ascii(*make);
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  Cr2Parser
// -----------------------------------------------------------------------------
class Cr2Parser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<Cr2Context>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<Cr2Context&>(base);

        const Endian e = TiffWalker::detect_endian(header_bytes);
        if (e == Endian::None || e != Endian::Little) return Status::InvalidArgument;
        if (!has_cr2_marker(header_bytes)) return Status::InvalidArgument;

        // Parse IFD0; ascending tag order is a strong structural signal.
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
        auto& ctx = static_cast<Cr2Context&>(base);

        Validation v;
        v.logical_offset = ctx.accepted_bytes();
        v.consumed       = candidate.size();

        if (candidate.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // -- 1) Size-driven path: strip/tile data is opaque, count it off. ----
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
            v.status = ValidationStatus::Reject;
            v.reason = "expected size already reached";
            v.consumed = 0;
            ctx.mark_complete();
            return v;
        }

        // -- 2) A fragment that itself begins with a valid chained IFD. -------
        const TiffWalker::Ifd chained = TiffWalker::parse_ifd(candidate, 0, e_);
        if (chained.ok && TiffWalker::entries_tag_ascending(candidate, chained, e_)) {
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.8;
            v.reason     = "chained IFD";
            v.consumed   = candidate.size();
            ctx.add_accepted(candidate.size());
            return v;
        }

        // -- 3) Size unknown, opaque payload: plausible but unprovable. -------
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
        const auto& ctx = static_cast<const Cr2Context&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
            h.note = "expecting strip/tile payload to predicted size";
        } else {
            h.note = "size unknown; expecting opaque RAW payload or chained IFD";
        }
        return h;
    }

private:
    // CR2 is always little-endian; chained-IFD probes use this byte order.
    static constexpr Endian e_ = Endian::Little;
};

// -----------------------------------------------------------------------------
//  Cr2Plugin glue
// -----------------------------------------------------------------------------
const Signatures& Cr2Plugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;

        // Standard TIFF magic, both byte orders, at offset 0.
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

std::unique_ptr<IFileCarver> Cr2Plugin::make_carver() {
    return std::make_unique<Cr2Carver>();
}

std::unique_ptr<IFileParser> Cr2Plugin::make_parser() {
    return std::make_unique<Cr2Parser>();
}

} // namespace DataRecovery::plugins::cr2

namespace DataRecovery::plugins::cr2 {
DATARECOVERY_REGISTER_PLUGIN(Cr2Plugin)
} // namespace DataRecovery::plugins::cr2
