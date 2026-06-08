// =============================================================================
//  DataRecovery/plugins/nrw/NrwPlugin.cpp
//
//  NRW = Nikon's "compact" RAW. Like NEF it is a standard TIFF container
//  (II*\0 / MM\0* magic, IFD0 with Make = "NIKON ..."). It carries no
//  end-of-file marker, so completion is driven by the predicted total size
//  derived from the IFD0 strip/tile offsets and byte counts.
//
//  We share all TIFF/IFD walking with the rest of the camera-RAW family via
//  DataRecovery::plugins::shared::TiffWalker.
// =============================================================================
#include "DataRecovery/plugins/nrw/NrwPlugin.h"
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

namespace DataRecovery::plugins::nrw {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

using shared::TiffWalker;
using Endian = TiffWalker::Endian;

std::vector<byte> bytes_of(std::string_view s) {
    std::vector<byte> r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

// Case-insensitive "haystack contains needle" over ASCII. The needle is
// supplied already in upper case; the haystack is uppercased per character.
bool contains_ci(std::string_view hay, std::string_view needle_upper) noexcept {
    if (needle_upper.empty()) return true;
    if (hay.size() < needle_upper.size()) return false;
    const std::size_t limit = hay.size() - needle_upper.size();
    for (std::size_t i = 0; i <= limit; ++i) {
        std::size_t j = 0;
        for (; j < needle_upper.size(); ++j) {
            unsigned char h = static_cast<unsigned char>(hay[i + j]);
            if (h >= 'a' && h <= 'z') h = static_cast<unsigned char>(h - ('a' - 'A'));
            if (h != static_cast<unsigned char>(needle_upper[j])) break;
        }
        if (j == needle_upper.size()) return true;
    }
    return false;
}

// True when IFD0 parses at `ifd_off` and its entries are in ascending tag
// order — the structural TIFF signal we trust as a "real" IFD.
bool ifd_ok_ascending(ByteView buf, std::uint32_t ifd_off, Endian e) noexcept {
    const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(buf, ifd_off, e);
    if (!ifd.ok) return false;
    return TiffWalker::entries_tag_ascending(buf, ifd, e);
}

} // namespace

// -----------------------------------------------------------------------------
//  NrwContext
// -----------------------------------------------------------------------------
class NrwContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t s)  noexcept { expected_size_ = s; }
};

// -----------------------------------------------------------------------------
//  NrwCarver
// -----------------------------------------------------------------------------
class NrwCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "nrw";
        if (buf.size() < header_min_size()) return r;

        const Endian e = TiffWalker::detect_endian(buf);
        if (e == Endian::None) return r;

        const std::optional<std::string_view> make =
            TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
        if (!make.has_value()) return r;
        if (!contains_ci(*make, "NIKON")) return r;

        r.hit        = true;
        // Slightly below nef so nef wins ties; nrw still registers and can win
        // outright whenever nef is absent.
        r.confidence = 0.91;
        r.consumed   = 8;
        r.detected_subtype = std::string("nrw:") + std::string(*make);
        return r;
    }
};

// -----------------------------------------------------------------------------
//  NrwParser
// -----------------------------------------------------------------------------
class NrwParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<NrwContext>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        const Endian e = TiffWalker::detect_endian(header_bytes);
        if (e == Endian::None) return Status::InvalidArgument;

        const std::optional<std::uint32_t> ifd0 =
            TiffWalker::ifd0_offset(header_bytes, e);
        if (!ifd0.has_value()) return Status::InvalidArgument;

        auto& ctx = static_cast<NrwContext&>(base);

        // A parseable, tag-ascending IFD0 is our strong structural signal.
        // (We don't reject on its absence — a truncated header may not reach
        // the IFD — but when present it lets predict_size do its job.)
        if (ifd_ok_ascending(header_bytes, *ifd0, e)) {
            const std::optional<std::uint64_t> total =
                TiffWalker::predict_size(header_bytes, e);
            if (total.has_value()) ctx.set_expected_size(*total);
        }

        ctx.add_accepted(header_bytes.size());

        // Already whole inside the header block (tiny embedded thumbnails).
        if (ctx.expected_size() > 0 && ctx.expected_size() <= ctx.accepted_bytes()) {
            ctx.mark_complete();
        }
        return Status::Ok;
    }

    Validation validate_fragment(ParserContext& base, ByteView candidate,
                                 std::uint64_t /*abs_offset*/) override {
        auto& ctx = static_cast<NrwContext&>(base);
        Validation v;
        v.consumed       = candidate.size();
        v.logical_offset = ctx.accepted_bytes();

        if (candidate.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // -- 1) Size-driven path: we know how big the file is ----------------
        const std::uint64_t expected = ctx.expected_size();
        if (expected > 0) {
            const std::uint64_t accepted = ctx.accepted_bytes();
            if (accepted < expected) {
                const std::uint64_t remaining = expected - accepted;
                const std::size_t take = static_cast<std::size_t>(
                    std::min<std::uint64_t>(candidate.size(), remaining));
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.6;
                v.reason     = "TIFF strip continuation";
                v.consumed   = take;                       // clamp; never overshoot
                ctx.add_accepted(take);
                if (ctx.accepted_bytes() >= expected) ctx.mark_complete();
                return v;
            }
            // Already satisfied — nothing more belongs to this file.
            v.status = ValidationStatus::Reject;
            v.reason = "expected size already reached";
            v.consumed = 0;
            return v;
        }

        // -- 2) A chained secondary IFD at the fragment start ----------------
        const Endian e = TiffWalker::detect_endian(candidate);
        if (e != Endian::None) {
            const std::optional<std::uint32_t> ifd0 =
                TiffWalker::ifd0_offset(candidate, e);
            if (ifd0.has_value() && ifd_ok_ascending(candidate, *ifd0, e)) {
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.8;
                v.reason     = "chained IFD";
                ctx.add_accepted(candidate.size());
                return v;
            }
        }
        if (ifd_ok_ascending(candidate, 0, Endian::Little)
            || ifd_ok_ascending(candidate, 0, Endian::Big)) {
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.8;
            v.reason     = "chained IFD";
            ctx.add_accepted(candidate.size());
            return v;
        }

        // -- 3) Size unknown, opaque strip/tile bytes -----------------------
        v.status     = ValidationStatus::Maybe;
        v.confidence = 0.4;
        v.reason     = "opaque RAW payload";
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const NrwContext&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
            h.note = "size-bounded TIFF RAW";
        } else {
            h.note = "expecting opaque strip/tile data";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  NrwPlugin glue
// -----------------------------------------------------------------------------
const Signatures& NrwPlugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;
        Signature le;
        le.pattern           = bytes_of(std::string_view("\x49\x49\x2A\x00", 4));  // "II*\0"
        le.offset_from_start = 0;
        le.label             = "TIFF-LE";
        sig.headers.push_back(std::move(le));

        Signature be;
        be.pattern           = bytes_of(std::string_view("\x4D\x4D\x00\x2A", 4));  // "MM\0*"
        be.offset_from_start = 0;
        be.label             = "TIFF-BE";
        sig.headers.push_back(std::move(be));
        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> NrwPlugin::make_carver() {
    return std::make_unique<NrwCarver>();
}

std::unique_ptr<IFileParser> NrwPlugin::make_parser() {
    return std::make_unique<NrwParser>();
}

} // namespace DataRecovery::plugins::nrw

namespace DataRecovery::plugins::nrw {
DATARECOVERY_REGISTER_PLUGIN(NrwPlugin)
} // namespace DataRecovery::plugins::nrw
