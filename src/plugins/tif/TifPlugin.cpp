// =============================================================================
//  DataRecovery/plugins/tif/TifPlugin.cpp
//
//  Generic (baseline / Exif) TIFF. TIFF and its camera-RAW descendants share
//  one IFD parser, DataRecovery::plugins::shared::TiffWalker. This plugin owns
//  the plain-TIFF case; when a maker / DNG signal is present it lowers its
//  confidence so the format-specific RAW plugin wins the carve.
//
//  TIFF strip / tile payloads are opaque bytes with no in-stream terminator,
//  so the parser leans on TiffWalker::predict_size() (max strip/tile end) to
//  know when the file is complete, and on chained secondary IFDs as anchors.
// =============================================================================
#include "DataRecovery/plugins/tif/TifPlugin.h"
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

namespace DataRecovery::plugins::tif {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

using shared::TiffWalker;
using Endian = TiffWalker::Endian;

std::vector<byte> str_to_bytes(std::initializer_list<unsigned char> bytes) {
    std::vector<byte> r;
    r.reserve(bytes.size());
    for (unsigned char c : bytes) r.push_back(static_cast<byte>(c));
    return r;
}

// Uppercase a (possibly mixed-case) ASCII view into an owned string so we can
// compare maker strings case-insensitively without touching the source buffer.
std::string to_upper_ascii(std::string_view s) {
    std::string r;
    r.reserve(s.size());
    for (char c : s) {
        const auto u = static_cast<unsigned char>(c);
        r.push_back(static_cast<char>((u >= 'a' && u <= 'z')
                                          ? static_cast<unsigned char>(u - ('a' - 'A'))
                                          : u));
    }
    return r;
}

// True when the IFD0 Make tag names a manufacturer whose RAW belongs to a more
// specific sibling plugin (so the generic tif carver should cede confidence).
bool make_is_raw_maker(ByteView buf, Endian e) noexcept {
    const auto mk = TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
    if (!mk) return false;
    const std::string up = to_upper_ascii(*mk);
    static constexpr const char* kMakers[] = {
        "NIKON", "SONY", "PENTAX", "SAMSUNG", "CANON",
        "OLYMPUS", "PANASONIC", "PHASE ONE",
    };
    for (const char* m : kMakers) {
        if (up.find(m) != std::string::npos) return true;
    }
    return false;
}

// A fragment "begins with a secondary IFD" when an IFD header parses cleanly at
// offset 0 with strictly ascending tags. Used as a chained-IFD anchor.
bool fragment_starts_with_ifd(ByteView buf, Endian e) noexcept {
    const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(buf, 0, e);
    if (!ifd.ok) return false;
    return TiffWalker::entries_tag_ascending(buf, ifd, e);
}

} // namespace

// -----------------------------------------------------------------------------
//  TifContext
// -----------------------------------------------------------------------------
class TifContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s)  noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  TifCarver
// -----------------------------------------------------------------------------
class TifCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "tif";
        if (buf.size() < header_min_size()) return r;

        const Endian e = TiffWalker::detect_endian(buf);
        if (e == Endian::None) return r;

        r.hit      = true;
        r.consumed = 8;
        r.confidence = 0.80;

        // A DNG version tag or a known RAW maker means a specific plugin should
        // win; lower confidence so this generic carver is the fallback.
        bool raw_signal = TiffWalker::has_tag(buf, e, TiffWalker::kTagDngVersion);
        if (!raw_signal) raw_signal = make_is_raw_maker(buf, e);
        if (raw_signal) r.confidence = 0.45;

        const auto mk = TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
        if (mk && !mk->empty()) {
            std::string sub = "tif:";
            sub.append(mk->data(), mk->size());
            r.detected_subtype = std::move(sub);
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  TifParser
// -----------------------------------------------------------------------------
class TifParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<TifContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        const Endian e = TiffWalker::detect_endian(header_bytes);
        if (e == Endian::None) return Status::InvalidArgument;

        auto& ctx = static_cast<TifContext&>(base);

        // Parse IFD0; ascending tags are a strong structural signal but not a
        // hard requirement for accepting the header.
        const auto ifd0 = TiffWalker::ifd0_offset(header_bytes, e);
        if (ifd0) {
            const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(header_bytes, *ifd0, e);
            if (ifd.ok) {
                (void)TiffWalker::entries_tag_ascending(header_bytes, ifd, e);
            }
        }

        // Size-less, terminator-free RAW learns its length from strip/tile ends.
        const auto predicted = TiffWalker::predict_size(header_bytes, e);
        if (predicted) ctx.set_expected_size(*predicted);

        ctx.add_accepted(header_bytes.size());

        if (ctx.expected_size() > 0 && ctx.expected_size() <= ctx.accepted_bytes()) {
            ctx.mark_complete();
        }
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView buf,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<TifContext&>(base);

        Validation v;
        v.consumed       = buf.size();
        v.logical_offset = ctx.accepted_bytes();

        if (buf.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // -- 1) Known total size: bleed opaque strip data until we reach it. ---
        const std::uint64_t expected = ctx.expected_size();
        if (expected > 0) {
            if (ctx.accepted_bytes() < expected) {
                const std::uint64_t remaining = expected - ctx.accepted_bytes();
                const std::size_t   take      = static_cast<std::size_t>(
                    std::min<std::uint64_t>(buf.size(), remaining));
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.6;
                v.reason     = "TIFF strip continuation";
                v.consumed   = take;
                ctx.add_accepted(take);
                if (ctx.accepted_bytes() >= expected) ctx.mark_complete();
            } else {
                v.status = ValidationStatus::Reject;
                v.reason = "past predicted size";
                v.consumed = 0;
            }
            return v;
        }

        // -- 2) A chained secondary IFD is a strong structural anchor. ---------
        const Endian e = TiffWalker::detect_endian(buf);
        if (e != Endian::None && fragment_starts_with_ifd(buf, e)) {
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.8;
            v.reason     = "chained IFD";
            v.consumed   = buf.size();
            ctx.add_accepted(buf.size());
            return v;
        }

        // -- 3) Size unknown and bytes opaque: plausible but unprovable. -------
        v.status     = ValidationStatus::Maybe;
        v.confidence = 0.4;
        v.reason     = "opaque RAW payload";
        v.consumed   = buf.size();
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const TifContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
            h.note = "expecting strip/tile payload to predicted size";
        } else {
            h.note = "size unknown; expecting opaque payload or chained IFD";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  TifPlugin glue
// -----------------------------------------------------------------------------
const Signatures& TifPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;
        Signature le;
        le.pattern           = str_to_bytes({0x49, 0x49, 0x2A, 0x00});  // "II*\0"
        le.offset_from_start = 0;
        le.label             = "TIFF-LE";
        sig.headers.push_back(std::move(le));

        Signature be;
        be.pattern           = str_to_bytes({0x4D, 0x4D, 0x00, 0x2A});  // "MM\0*"
        be.offset_from_start = 0;
        be.label             = "TIFF-BE";
        sig.headers.push_back(std::move(be));
        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> TifPlugin::make_carver() {
    return std::make_unique<TifCarver>();
}

std::unique_ptr<IFileParser> TifPlugin::make_parser() {
    return std::make_unique<TifParser>();
}

} // namespace DataRecovery::plugins::tif

namespace DataRecovery::plugins::tif {
DATARECOVERY_REGISTER_PLUGIN(TifPlugin)
} // namespace DataRecovery::plugins::tif
