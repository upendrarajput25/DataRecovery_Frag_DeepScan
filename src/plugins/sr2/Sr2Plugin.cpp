// =============================================================================
//  DataRecovery/plugins/sr2/Sr2Plugin.cpp
//
//  SR2 = Sony's legacy camera-RAW format. It is a standard-TIFF container
//  (II*\0 / MM\0*) carrying a "SONY" Make tag in IFD0. Like the rest of the
//  TIFF-based RAW family it has no end-of-file marker: the parser leans on
//  TiffWalker::predict_size() (max strip/tile offset + bytecount) to know when
//  the opaque sensor payload has all been gathered. We share every structural
//  accessor with the other TIFF/RAW plugins via shared::TiffWalker.
// =============================================================================
#include "DataRecovery/plugins/sr2/Sr2Plugin.h"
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

namespace DataRecovery::plugins::sr2 {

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

// Case-insensitive "does `hay` contain `needle`?" over ASCII. Both operands are
// uppercased byte-by-byte before comparison.
bool contains_ci(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (hay.size() < needle.size()) return false;
    const auto up = [](unsigned char c) noexcept -> unsigned char {
        return (c >= 'a' && c <= 'z') ? static_cast<unsigned char>(c - ('a' - 'A')) : c;
    };
    const std::size_t last = hay.size() - needle.size();
    for (std::size_t i = 0; i <= last; ++i) {
        std::size_t j = 0;
        for (; j < needle.size(); ++j) {
            const auto a = up(static_cast<unsigned char>(hay[i + j]));
            const auto b = up(static_cast<unsigned char>(needle[j]));
            if (a != b) break;
        }
        if (j == needle.size()) return true;
    }
    return false;
}

// True when IFD0 at `ifd0` parses and its entries are in strictly ascending tag
// order — a strong structural signal that this is a real TIFF/RAW IFD.
bool ifd_ok_ascending(ByteView buf, std::uint32_t ifd_off, Endian e) noexcept {
    const TiffWalker::Ifd ifd = TiffWalker::parse_ifd(buf, ifd_off, e);
    if (!ifd.ok) return false;
    return TiffWalker::entries_tag_ascending(buf, ifd, e);
}

} // namespace

// -----------------------------------------------------------------------------
//  Sr2Context
// -----------------------------------------------------------------------------
class Sr2Context final : public ParserContext {
public:
    void add_accepted(std::uint64_t b)      noexcept { accepted_bytes_ += b; }
    void mark_complete()                     noexcept { complete_ = true; }
    void set_expected_size(std::uint64_t sz) noexcept { expected_size_ = sz; }
};

// -----------------------------------------------------------------------------
//  Sr2Carver
// -----------------------------------------------------------------------------
class Sr2Carver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }

    DetectResult detect(ByteView buf, std::uint64_t /*abs_offset*/) noexcept override {
        DetectResult r;
        r.type_id = "sr2";
        if (buf.size() < header_min_size()) return r;

        const Endian e = TiffWalker::detect_endian(buf);
        if (e == Endian::None) return r;

        // Standard TIFF magic present; now require the SONY Make tag.
        const std::optional<std::string_view> make =
            TiffWalker::string_tag(buf, e, TiffWalker::kTagMake);
        if (!make.has_value()) return r;
        if (!contains_ci(*make, "SONY")) return r;

        r.hit             = true;
        r.confidence      = 0.905;   // below arw
        r.consumed        = 8;       // TIFF magic (II/MM + 42 + ifd0 offset start)
        r.detected_subtype = std::string("sr2:") + std::string(*make);
        return r;
    }
};

// -----------------------------------------------------------------------------
//  Sr2Parser
// -----------------------------------------------------------------------------
class Sr2Parser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override {
        return std::make_unique<Sr2Context>();
    }

    Status seed_with_header(ParserContext& base, ByteView header_bytes,
                            std::uint64_t /*abs_offset*/) override {
        const Endian e = TiffWalker::detect_endian(header_bytes);
        if (e == Endian::None) return Status::InvalidArgument;

        auto& ctx = static_cast<Sr2Context&>(base);

        // Parse IFD0; ascending tag order is a strong structural signal but is
        // not required to seed (the predicted size matters more).
        const std::optional<std::uint32_t> ifd0 =
            TiffWalker::ifd0_offset(header_bytes, e);
        if (ifd0.has_value()) {
            (void)ifd_ok_ascending(header_bytes, *ifd0, e);
        }

        // A size-less, terminator-free RAW knows it is done only via the
        // predicted strip/tile extent.
        const std::optional<std::uint64_t> predicted =
            TiffWalker::predict_size(header_bytes, e);
        if (predicted.has_value()) {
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
        auto& ctx = static_cast<Sr2Context&>(base);
        Validation v;
        v.consumed       = candidate.size();
        v.logical_offset = ctx.accepted_bytes();

        if (candidate.empty()) {
            v.status = ValidationStatus::Reject;
            v.reason = "empty candidate";
            return v;
        }

        // -- 1) Known total size: bleed strip/tile payload until we reach it --
        const std::uint64_t expected = ctx.expected_size();
        if (expected > 0) {
            if (ctx.accepted_bytes() < expected) {
                const std::uint64_t remaining = expected - ctx.accepted_bytes();
                const std::uint64_t take =
                    std::min<std::uint64_t>(candidate.size(), remaining);
                ctx.add_accepted(take);
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.6;
                v.reason     = "TIFF strip continuation";
                v.consumed   = static_cast<std::size_t>(take);   // clamp; no overshoot
                if (ctx.accepted_bytes() >= expected) {
                    ctx.mark_complete();
                }
                return v;
            }
            // Already at/over the predicted extent.
            ctx.mark_complete();
            v.status     = ValidationStatus::Accept;
            v.confidence  = 0.6;
            v.reason      = "TIFF strip continuation";
            v.consumed    = 0;
            return v;
        }

        // -- 2) A chained (secondary) IFD at the fragment start --------------
        // A secondary IFD need not carry the TIFF magic, so try both byte
        // orders directly; parse_ifd at offset 0 with ascending tags is the
        // signal we trust.
        if (ifd_ok_ascending(candidate, 0u, Endian::Little)
            || ifd_ok_ascending(candidate, 0u, Endian::Big)) {
            ctx.add_accepted(candidate.size());
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.8;
            v.reason     = "chained IFD";
            v.consumed   = candidate.size();
            return v;
        }

        // -- 3) Size unknown, opaque sensor payload --------------------------
        v.status     = ValidationStatus::Maybe;
        v.confidence = 0.4;
        v.reason     = "opaque RAW payload";
        return v;
    }

    bool is_complete(const ParserContext& base) noexcept override {
        return base.marked_complete();
    }

    Hint predict_next(const ParserContext& base) noexcept override {
        const auto& ctx = static_cast<const Sr2Context&>(base);
        Hint h;
        h.have_prediction     = true;
        h.next_logical_offset = ctx.accepted_bytes();
        if (ctx.expected_size() > 0) {
            h.expected_size = ctx.expected_size();
            h.note          = "expecting TIFF strip/tile payload to predicted size";
        } else {
            h.note = "size unknown; expecting opaque RAW payload or chained IFD";
        }
        return h;
    }
};

// -----------------------------------------------------------------------------
//  Sr2Plugin glue
// -----------------------------------------------------------------------------
const Signatures& Sr2Plugin::signatures() const noexcept {
    static const Signatures s = []() {
        Signatures sig;
        Signature le;
        le.pattern           = str_to_bytes(std::string_view("\x49\x49\x2A\x00", 4));
        le.offset_from_start = 0;
        le.label             = "TIFF-LE";
        sig.headers.push_back(std::move(le));

        Signature beg;
        beg.pattern           = str_to_bytes(std::string_view("\x4D\x4D\x00\x2A", 4));
        beg.offset_from_start = 0;
        beg.label             = "TIFF-BE";
        sig.headers.push_back(std::move(beg));
        return sig;
    }();
    return s;
}

std::unique_ptr<IFileCarver> Sr2Plugin::make_carver() {
    return std::make_unique<Sr2Carver>();
}

std::unique_ptr<IFileParser> Sr2Plugin::make_parser() {
    return std::make_unique<Sr2Parser>();
}

} // namespace DataRecovery::plugins::sr2

// -----------------------------------------------------------------------------
//  Static registration. Inside the plugin's namespace so the macro's token
//  pasting builds a plain identifier.
// -----------------------------------------------------------------------------
namespace DataRecovery::plugins::sr2 {
DATARECOVERY_REGISTER_PLUGIN(Sr2Plugin)
} // namespace DataRecovery::plugins::sr2
