// =============================================================================
//  DataRecovery/plugins/rw2/Rw2Plugin.cpp
//
//  RW2 = Panasonic RAW. Structurally a TIFF, but with a Panasonic-specific
//  byte-order/magic preamble:
//
//      [ "II" ][ u16 0x0055 ][ u32 ifd0_off ]
//        ^+0     ^+2 ('U' 0x55 instead of TIFF's 42)   ^+4
//
//  The full 4-byte signature is 49 49 55 00 ("IIU\0", little-endian). Because
//  the magic word is 0x55 rather than 0x2A, the generic TiffWalker endian probe
//  does NOT recognise this header as TIFF, so we confirm the magic ourselves
//  with std::memcmp and force the byte order to little-endian before leaning on
//  the shared TiffWalker for IFD parsing, tag lookups, and size prediction.
//
//  Like the rest of the camera-RAW family it has no end-of-file terminator:
//  strip/tile payloads are opaque bytes and the only way to know when we are
//  done is the size predicted from the IFD0 strip/tile offset+bytecount tags.
// =============================================================================
#include "DataRecovery/plugins/rw2/Rw2Plugin.h"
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

namespace DataRecovery::plugins::rw2 {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

using shared::TiffWalker;
using Endian = TiffWalker::Endian;

// The Panasonic RW2 4-byte magic: "II" + u16 0x0055 (little-endian) = "IIU\0".
constexpr unsigned char kRw2Magic[4] = { 0x49, 0x49, 0x55, 0x00 };
constexpr std::size_t   kRw2MagicLen = 4;

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

// Exact match of the Panasonic magic at +0. Bounds-checked.
bool has_rw2_magic(ByteView buf) noexcept {
    if (buf.size() < kRw2MagicLen) return false;
    return std::memcmp(buf.data(), kRw2Magic, kRw2MagicLen) == 0;
}

// Uppercase a single ASCII byte (no locale dependence). Used to fold camera
// Make strings to a stable case for the detected-subtype tag.
unsigned char to_upper_ascii(unsigned char c) noexcept {
    if (c >= 'a' && c <= 'z') return static_cast<unsigned char>(c - ('a' - 'A'));
    return c;
}

// Uppercased copy of an ASCII view, for building a stable subtype tag.
std::string to_upper_ascii(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (char ch : value) {
        out.push_back(static_cast<char>(to_upper_ascii(static_cast<unsigned char>(ch))));
    }
    return out;
}

} // namespace

// -----------------------------------------------------------------------------
//  Rw2Context
// -----------------------------------------------------------------------------
class Rw2Context final : public ParserContext {
public:
    bool ifd0_ok       = false;   // IFD0 parsed with ascending tags
    bool size_from_ifd = false;   // expected_size came from predict_size

    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s)  noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  Rw2Carver
// -----------------------------------------------------------------------------
class Rw2Carver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "rw2";

        // Only header_min_size() bytes are guaranteed; bound every read.
        if (buf.size() < kRw2MagicLen) return r;

        // This type has its OWN magic (NOT generic TIFF): confirm the exact
        // Panasonic bytes 49 49 55 00 at +0 before anything else.
        if (!has_rw2_magic(buf)) return r;

        // "II" => little-endian; the IFD0 offset is the u32 at +4.
        r.hit        = true;
        r.confidence = 0.93;
        r.consumed   = kRw2MagicLen;

        // Tag the subtype with the camera maker when reachable. The byte order
        // is forced to little-endian (the Panasonic magic implies "II").
        const std::optional<std::string_view> make =
            TiffWalker::string_tag(buf, Endian::Little, TiffWalker::kTagMake);
        if (make.has_value() && !make->empty()) {
            r.detected_subtype = "rw2:" + to_upper_ascii(*make);
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  Rw2Parser
// -----------------------------------------------------------------------------
class Rw2Parser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<Rw2Context>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<Rw2Context&>(base);

        // The Panasonic magic both identifies the format and pins the byte
        // order; wrong magic means this is not ours.
        if (!has_rw2_magic(header_bytes)) return Status::InvalidArgument;

        // Parse IFD0 (TiffWalker::ifd0_offset + parse_ifd). Ascending tag order
        // is a strong structural signal that this is a real TIFF directory.
        const std::optional<std::uint32_t> ifd0 =
            TiffWalker::ifd0_offset(header_bytes, e_);
        if (ifd0.has_value()) {
            const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(header_bytes, *ifd0, e_);
            if (ifd.ok && TiffWalker::entries_tag_ascending(header_bytes, ifd, e_)) {
                ctx.ifd0_ok = true;
            }
        }

        // A size-less, terminator-free RAW knows it is done only via the size
        // predicted from IFD0 strip/tile offset+bytecount tags.
        const std::optional<std::uint64_t> predicted =
            TiffWalker::predict_size(header_bytes, e_);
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
        auto& ctx = static_cast<Rw2Context&>(base);

        Validation v;
        v.logical_offset = ctx.accepted_bytes();
        v.consumed       = candidate.size();

        if (candidate.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // -- 1) Size-driven path: TIFF strip/tile data is opaque bytes, count
        //       them off until the predicted extent is satisfied.
        const std::uint64_t expected = ctx.expected_size();
        if (expected > 0 && ctx.accepted_bytes() < expected) {
            const std::uint64_t remaining = expected - ctx.accepted_bytes();
            // Clamp so we never overshoot the predicted total size.
            const std::uint64_t take =
                std::min<std::uint64_t>(candidate.size(), remaining);

            v.status     = ValidationStatus::Accept;
            v.confidence = 0.6;
            v.reason     = "TIFF strip continuation";
            v.consumed   = static_cast<std::size_t>(take);
            ctx.add_accepted(take);

            if (ctx.accepted_bytes() >= expected) ctx.mark_complete();
            return v;
        }

        // -- 2) A fragment that itself begins with a valid secondary IFD
        //       (sub-image / thumbnail directory) within the same RAW.
        const TiffWalker::Ifd chained = TiffWalker::parse_ifd(candidate, 0, e_);
        if (chained.ok && TiffWalker::entries_tag_ascending(candidate, chained, e_)) {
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
        const auto& ctx = static_cast<const Rw2Context&>(base);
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

private:
    // RW2 is always little-endian (the "II" Panasonic magic); IFD probes and
    // size prediction all use this byte order.
    static constexpr Endian e_ = Endian::Little;
};

// -----------------------------------------------------------------------------
//  Rw2Plugin glue
// -----------------------------------------------------------------------------
const Signatures& Rw2Plugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;

        // Panasonic RW2 magic 49 49 55 00 ("IIU\0") at offset 0.
        Signature h;
        h.pattern           = str_to_bytes(std::string_view("\x49\x49\x55\x00", 4));
        h.offset_from_start = 0;
        h.label             = "RW2-IIU";
        sig.headers.push_back(std::move(h));

        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> Rw2Plugin::make_carver() {
    return std::make_unique<Rw2Carver>();
}

std::unique_ptr<IFileParser> Rw2Plugin::make_parser() {
    return std::make_unique<Rw2Parser>();
}

} // namespace DataRecovery::plugins::rw2

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::rw2 {
DATARECOVERY_REGISTER_PLUGIN(Rw2Plugin)
} // namespace DataRecovery::plugins::rw2
