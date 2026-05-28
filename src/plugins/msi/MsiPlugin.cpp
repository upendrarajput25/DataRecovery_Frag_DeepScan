// =============================================================================
//  DataRecovery/plugins/msi/MsiPlugin.cpp
//
//  MSI uses the OLE Compound Document (CFB) container, the same one Office
//  used pre-OOXML. Magic bytes at offset 0:
//      D0 CF 11 E0 A1 B1 1A E1
// =============================================================================
#include "DataRecovery/plugins/msi/MsiPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::msi {

namespace {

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
        r.hit = true; r.confidence = 0.92; r.consumed = 8;
        // Only a fraction of OLECF files are actually .msi (Office .doc/.xls
        // also use OLECF). Without a deeper walk we can't disambiguate at
        // header time; the .msi extension is fine as a default.
        r.detected_subtype = "msi:olecf";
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
