// =============================================================================
//  DataRecovery/plugins/orf/OrfPlugin.cpp
//
//  ORF = Olympus RAW. A TIFF-variant container that, unlike a plain TIFF,
//  carries its own byte-order magic at +0 ("IIRO" / "IIRS" little-endian,
//  "MMOR" big-endian) instead of the generic "II*\0" / "MM\0*". The byte
//  order is taken from the first byte (I => little, M => big); the IFD0 offset
//  is the u32 at +4 read in that order. IFD0 holds the Make/Model tags and
//  points at large, opaque strip/tile payloads. There is no byte EOF
//  terminator: the file ends when the strip/tile extents predicted from IFD0
//  are satisfied. We share the TIFF/Exif IFD parsing with the rest of the
//  camera-RAW family via DataRecovery::plugins::shared::TiffWalker.
// =============================================================================
#include "DataRecovery/plugins/orf/OrfPlugin.h"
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

namespace DataRecovery::plugins::orf {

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

// The four-byte Olympus magics at +0. "IIRO"/"IIRS" are little-endian, "MMOR"
// is big-endian. Returns true and sets `e` when one matches exactly.
bool match_orf_magic(ByteView buf, Endian& e) noexcept {
    if (buf.size() < 4) return false;
    static constexpr unsigned char kIIRO[4] = {0x49, 0x49, 0x52, 0x4F}; // "IIRO"
    static constexpr unsigned char kIIRS[4] = {0x49, 0x49, 0x52, 0x53}; // "IIRS"
    static constexpr unsigned char kMMOR[4] = {0x4D, 0x4D, 0x4F, 0x52}; // "MMOR"
    unsigned char m[4];
    for (std::size_t i = 0; i < 4; ++i) m[i] = static_cast<unsigned char>(buf[i]);
    if (std::memcmp(m, kIIRO, 4) == 0 || std::memcmp(m, kIIRS, 4) == 0) {
        e = Endian::Little;
        return true;
    }
    if (std::memcmp(m, kMMOR, 4) == 0) {
        e = Endian::Big;
        return true;
    }
    return false;
}

// Endian forced from the magic's first byte (I => little, M => big), with a
// fallback to little for the "FOVb"/"FUJI" sibling tags some bodies emit.
Endian forced_endian(ByteView buf) noexcept {
    if (buf.size() < 4) return Endian::None;
    const unsigned char b0 = static_cast<unsigned char>(buf[0]);
    if (b0 == static_cast<unsigned char>('I')) return Endian::Little;
    if (b0 == static_cast<unsigned char>('M')) return Endian::Big;
    static constexpr unsigned char kFOVb[4] = {0x46, 0x4F, 0x56, 0x62}; // "FOVb"
    static constexpr unsigned char kFUJI[4] = {0x46, 0x55, 0x4A, 0x49}; // "FUJI"
    unsigned char m[4];
    for (std::size_t i = 0; i < 4; ++i) m[i] = static_cast<unsigned char>(buf[i]);
    if (std::memcmp(m, kFOVb, 4) == 0 || std::memcmp(m, kFUJI, 4) == 0) return Endian::Little;
    return Endian::None;
}

// A fragment that begins with a parseable, tag-ascending IFD is a chained IFD
// (sub-image / thumbnail directory) within the same RAW.
bool begins_with_secondary_ifd(ByteView buf, Endian e) noexcept {
    if (e == Endian::None) return false;
    const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(buf, 0, e);
    return ifd.ok && TiffWalker::entries_tag_ascending(buf, ifd, e);
}

} // namespace

// -----------------------------------------------------------------------------
//  OrfContext
// -----------------------------------------------------------------------------
class OrfContext final : public ParserContext {
public:
    Endian endian = Endian::None;

    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s)  noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  OrfCarver
// -----------------------------------------------------------------------------
class OrfCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "orf";
        if (buf.size() < header_min_size()) return r;

        // Confirm one of the Olympus magics ourselves before anything else.
        Endian e = Endian::None;
        if (!match_orf_magic(buf, e)) return r;   // hit stays false

        // The IFD0 offset is the u32 at +4, read in the forced byte order.
        const std::optional<std::uint32_t> ifd0 = TiffWalker::ifd0_offset(buf, e);
        if (!ifd0.has_value()) return r;

        r.hit        = true;
        r.confidence = 0.93;
        r.consumed   = 8;   // 4-byte magic + IFD0 offset

        const std::optional<std::string_view> make =
            TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
        if (make.has_value() && !make->empty()) {
            r.detected_subtype = std::string("orf:") + std::string(*make);
            // A genuine Olympus body strengthens the call.
            if (contains_ci(*make, "OLYMPUS")) r.confidence = 0.93;
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  OrfParser
// -----------------------------------------------------------------------------
class OrfParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<OrfContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        const Endian e = forced_endian(header_bytes);
        if (e == Endian::None) return Status::InvalidArgument;

        auto& ctx = static_cast<OrfContext&>(base);
        ctx.endian = e;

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
        auto& ctx = static_cast<OrfContext&>(base);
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
        if (begins_with_secondary_ifd(candidate, ctx.endian)) {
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
        const auto& ctx = static_cast<const OrfContext&>(base);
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
//  OrfPlugin glue
// -----------------------------------------------------------------------------
const Signatures& OrfPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;

        Signature iiro;
        iiro.pattern           = str_to_bytes(std::string_view("\x49\x49\x52\x4F", 4)); // "IIRO"
        iiro.offset_from_start = 0;
        iiro.label             = "ORF-IIRO";
        sig.headers.push_back(std::move(iiro));

        Signature iirs;
        iirs.pattern           = str_to_bytes(std::string_view("\x49\x49\x52\x53", 4)); // "IIRS"
        iirs.offset_from_start = 0;
        iirs.label             = "ORF-IIRS";
        sig.headers.push_back(std::move(iirs));

        Signature mmor;
        mmor.pattern           = str_to_bytes(std::string_view("\x4D\x4D\x4F\x52", 4)); // "MMOR"
        mmor.offset_from_start = 0;
        mmor.label             = "ORF-MMOR";
        sig.headers.push_back(std::move(mmor));

        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> OrfPlugin::make_carver() {
    return std::make_unique<OrfCarver>();
}

std::unique_ptr<IFileParser> OrfPlugin::make_parser() {
    return std::make_unique<OrfParser>();
}

} // namespace DataRecovery::plugins::orf

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::orf {
DATARECOVERY_REGISTER_PLUGIN(OrfPlugin)
} // namespace DataRecovery::plugins::orf
