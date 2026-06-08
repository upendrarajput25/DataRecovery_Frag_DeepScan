// =============================================================================
//  DataRecovery/plugins/raf/RafPlugin.cpp
//
//  RAF = Fujifilm RAW. The file opens with the ASCII magic "FUJIFILMCCD-RAW"
//  (15 bytes) at offset 0 -- this is the format's OWN magic, NOT a generic TIFF
//  preamble. The header carries the offsets and byte counts of the embedded
//  JPEG preview and the CFA (sensor) data; there is no byte-level EOF marker.
//
//  Structurally the embedded blocks reference TIFF/Exif IFDs, so we lean on the
//  shared TiffWalker for IFD parsing, tag lookups, and size prediction. Like the
//  rest of the camera-RAW family, a size-less, terminator-free RAF learns when
//  it is done from the size predicted off the IFD0 strip/tile offset+bytecount
//  tags (TiffWalker::predict_size); absent that, payloads are opaque bytes.
// =============================================================================
#include "DataRecovery/plugins/raf/RafPlugin.h"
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

namespace DataRecovery::plugins::raf {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

using shared::TiffWalker;
using Endian = TiffWalker::Endian;

// The RAF magic: ASCII "FUJIFILMCCD-RAW" (15 bytes) at offset 0.
constexpr std::string_view kRafMagic = "FUJIFILMCCD-RAW";

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

// Confirm the exact RAF magic bytes ourselves before touching anything else.
bool has_raf_magic(ByteView buf) noexcept {
    if (buf.size() < kRafMagic.size()) return false;
    return std::memcmp(buf.data(), kRafMagic.data(), kRafMagic.size()) == 0;
}

// Upper-cased copy of an ASCII view, for a case-insensitive Make comparison and
// a stable subtype tag (Make casing varies across firmware).
std::string to_upper_ascii(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (char ch : value) {
        auto c = static_cast<unsigned char>(ch);
        if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - ('a' - 'A'));
        out.push_back(static_cast<char>(c));
    }
    return out;
}

} // namespace

// -----------------------------------------------------------------------------
//  RafContext
// -----------------------------------------------------------------------------
class RafContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                    noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s) noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  RafCarver
// -----------------------------------------------------------------------------
class RafCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "raf";

        // Only header_min_size() bytes are guaranteed; bound every read.
        if (buf.size() < header_min_size()) return r;

        // RAF carries its OWN magic; confirm the exact bytes before anything
        // else. This is NOT a generic TIFF preamble.
        if (!has_raf_magic(buf)) return r;
        if (TiffWalker::is_tiff(buf)) return r;  // a real TIFF at +0 is not ours

        r.hit        = true;
        r.confidence = 0.95;
        r.consumed   = static_cast<std::size_t>(kRafMagic.size());

        // The header carries offsets/sizes of the embedded JPEG + CFA data;
        // treat the file as size-bounded when derivable, else opaque.

        // Tag the subtype with the camera maker when reachable. RAF's TIFF
        // block is not at +0, so probe with Little-endian (the magic begins
        // with 'F', not "II"/"MM"; RAF metadata is little-endian).
        const auto make = TiffWalker::string_tag(buf, Endian::Little, TiffWalker::kTagMake);
        if (make.has_value() && !make->empty()) {
            r.detected_subtype = "raf:" + to_upper_ascii(*make);
        }
        return r;
    }
};

// -----------------------------------------------------------------------------
//  RafParser
// -----------------------------------------------------------------------------
class RafParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<RafContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        if (!has_raf_magic(header_bytes)) return Status::InvalidArgument;

        // Force the byte order from the magic: 'I' => Little, 'M' => Big,
        // otherwise Little (FOVb / FUJI metadata is little-endian).
        const auto first = static_cast<unsigned char>(header_bytes[0]);
        const Endian e = (first == 'I') ? Endian::Little
                       : (first == 'M') ? Endian::Big
                                        : Endian::Little;

        auto& ctx = static_cast<RafContext&>(base);

        // Parse IFD0; ascending tag order is a strong structural signal.
        const auto ifd0_off = TiffWalker::ifd0_offset(header_bytes, e);
        if (ifd0_off.has_value()) {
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
        auto& ctx = static_cast<RafContext&>(base);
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
                // Clamp so we never overshoot the predicted total size.
                const std::uint64_t take =
                    std::min<std::uint64_t>(candidate.size(), remaining);
                ctx.add_accepted(take);
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.6;
                v.consumed   = static_cast<std::size_t>(take);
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

        // -- 2) A fragment that itself begins with a valid secondary IFD. -----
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

        // -- 3) Opaque RAW payload, size unknown: plausible but unprovable. ---
        v.status     = ValidationStatus::Maybe;
        v.confidence = 0.4;
        v.reason     = "opaque RAW payload";
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const RafContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
            h.note          = "expecting TIFF strip/tile data to predicted size";
        } else {
            h.note = "size unknown; expecting opaque RAW payload or chained IFD";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  RafPlugin glue
// -----------------------------------------------------------------------------
const Signatures& RafPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;

        // The RAF magic: ASCII "FUJIFILMCCD-RAW" (15 bytes) at offset 0.
        Signature h;
        h.pattern           = str_to_bytes(kRafMagic);
        h.offset_from_start = 0;
        h.label             = "FUJIFILMCCD-RAW";
        sig.headers.push_back(std::move(h));

        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> RafPlugin::make_carver() {
    return std::make_unique<RafCarver>();
}

std::unique_ptr<IFileParser> RafPlugin::make_parser() {
    return std::make_unique<RafParser>();
}

} // namespace DataRecovery::plugins::raf

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::raf {
DATARECOVERY_REGISTER_PLUGIN(RafPlugin)
} // namespace DataRecovery::plugins::raf
