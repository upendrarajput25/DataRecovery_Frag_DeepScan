// =============================================================================
//  DataRecovery/plugins/msi/MsiPlugin.cpp
//
//  MSI uses the OLE Compound Document (CFB) container, the same one Office
//  used pre-OOXML. Magic bytes at offset 0:
//      D0 CF 11 E0 A1 B1 1A E1
// =============================================================================
#include "DataRecovery/plugins/msi/MsiPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugins/_shared/OleWalker.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::msi {

namespace {

using shared::OleWalker;

std::vector<byte> str_to_bytes_n(const unsigned char* p, std::size_t n) {
    std::vector<byte> r; r.reserve(n);
    for (std::size_t i = 0; i < n; ++i) r.push_back(static_cast<byte>(p[i]));
    return r;
}

const unsigned char kOlecf[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};

bool starts_with_olecf(ByteView buf) noexcept {
    if (buf.size() < 8) return false;
    return std::memcmp(buf.data(), kOlecf, 8) == 0;
}

// MSI databases store their tables in OLE streams whose names are encoded, but
// the structural marker streams "\x05SummaryInformation" and the encoded table
// streams all begin after the standard root. We detect MSI by the presence of
// the well-known encoded prefix tokens that the MSI name-mangling produces
// (every MSI has the SummaryInformation stream). We fold to ASCII so only the
// printable tail is matched; the leading 0x05 becomes '?'.
bool looks_like_msi(ByteView buf) noexcept {
    const auto h = OleWalker::parse_header(buf);
    if (!h.ok) return false;
    // "SummaryInformation" appears in every MSI/Office doc, so it alone is not
    // enough; MSI specifically also carries the mangled table streams. Match the
    // SummaryInformation marker AND the absence of the Office document streams.
    const bool summary = OleWalker::has_stream_prefix(buf, h, "SummaryInformation") ||
                         OleWalker::has_stream_prefix(buf, h, "?SummaryInformation");
    const bool office  = OleWalker::has_stream(buf, h, "WordDocument") ||
                         OleWalker::has_stream(buf, h, "Workbook")     ||
                         OleWalker::has_stream(buf, h, "Book")         ||
                         OleWalker::has_stream(buf, h, "PowerPoint Document");
    return summary && !office;
}

} // namespace

class MsiContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class MsiCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 8; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "msi";
        if (!starts_with_olecf(buf)) return r;
        r.hit = true; r.consumed = 8;
        // OLECF is shared by msi and the legacy Office formats (doc/xls/ppt) and
        // others. Only claim high confidence when the directory actually looks
        // like an MSI database; otherwise stay low so the specific OLE sibling
        // (doc/xls/ppt/msg/...) wins the highest-confidence selection.
        if (looks_like_msi(buf)) {
            r.confidence = 0.88;
            r.detected_subtype = "msi:database";
        } else {
            r.confidence = 0.50;
            r.detected_subtype = "msi:olecf";
        }
        return r;
    }
};

class MsiParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<MsiContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (!starts_with_olecf(hdr)) return Status::InvalidArgument;
        auto& c = static_cast<MsiContext&>(base);
        c.add_accepted(hdr.size()); return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<MsiContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        v.status = ValidationStatus::Maybe; v.confidence = 0.40;
        v.reason = "opaque OLECF FAT/MiniFAT data";
        return v;
    }
    bool is_complete(const ParserContext& /*base*/) noexcept override { return false; }
};

const Signatures& MsiPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h; h.pattern = str_to_bytes_n(kOlecf, 8); h.label = "OLECF";
        sig.headers.push_back(std::move(h));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> MsiPlugin::make_carver() { return std::make_unique<MsiCarver>(); }
std::unique_ptr<IFileParser> MsiPlugin::make_parser() { return std::make_unique<MsiParser>(); }

} // namespace DataRecovery::plugins::msi

namespace DataRecovery::plugins::msi {
DATARECOVERY_REGISTER_PLUGIN(MsiPlugin)
} // namespace
