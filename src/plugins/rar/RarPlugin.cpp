// =============================================================================
//  DataRecovery/plugins/rar/RarPlugin.cpp
//
//  RAR magic bytes:
//    v4: 52 61 72 21 1A 07 00          ("Rar!" 1A 07 00)
//    v5: 52 61 72 21 1A 07 01 00       ("Rar!" 1A 07 01 00)
// =============================================================================
#include "DataRecovery/plugins/rar/RarPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::rar {

namespace {

std::vector<byte> str_to_bytes_n(const unsigned char* p, std::size_t n) {
    std::vector<byte> r; r.reserve(n);
    for (std::size_t i = 0; i < n; ++i) r.push_back(static_cast<byte>(p[i]));
    return r;
}

const unsigned char kV4[] = {'R','a','r','!', 0x1A, 0x07, 0x00};
const unsigned char kV5[] = {'R','a','r','!', 0x1A, 0x07, 0x01, 0x00};

bool starts_with_v4(ByteView buf) noexcept {
    return buf.size() >= 7 && std::memcmp(buf.data(), kV4, 7) == 0;
}
bool starts_with_v5(ByteView buf) noexcept {
    return buf.size() >= 8 && std::memcmp(buf.data(), kV5, 8) == 0;
}

} // namespace

class RarContext final : public ParserContext {
public:
    bool is_v5 = false;
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class RarCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 8; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "rar";
        if (starts_with_v5(buf)) {
            r.hit = true; r.confidence = 0.96; r.consumed = 8;
            r.detected_subtype = "rar:v5"; return r;
        }
        if (starts_with_v4(buf)) {
            r.hit = true; r.confidence = 0.96; r.consumed = 7;
            r.detected_subtype = "rar:v4"; return r;
        }
        return r;
    }
};

class RarParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<RarContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (!(starts_with_v4(hdr) || starts_with_v5(hdr))) return Status::InvalidArgument;
        auto& c = static_cast<RarContext&>(base);
        c.is_v5 = starts_with_v5(hdr);
        c.add_accepted(hdr.size()); return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<RarContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        // RAR has no easy mid-file marker; accept on faith. False positives
        // are bounded by the carver having already matched the magic.
        v.status = ValidationStatus::Maybe; v.confidence = 0.45;
        v.reason = "opaque (encrypted/compressed RAR payload)";
        return v;
    }
    bool is_complete(const ParserContext& /*base*/) noexcept override { return false; }
};

const Signatures& RarPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h1; h1.pattern = str_to_bytes_n(kV4, 7); h1.label = "Rar!_v4";
        sig.headers.push_back(std::move(h1));
        Signature h2; h2.pattern = str_to_bytes_n(kV5, 8); h2.label = "Rar!_v5";
        sig.headers.push_back(std::move(h2));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> RarPlugin::make_carver() { return std::make_unique<RarCarver>(); }
std::unique_ptr<IFileParser> RarPlugin::make_parser() { return std::make_unique<RarParser>(); }

} // namespace DataRecovery::plugins::rar

namespace DataRecovery::plugins::rar {
DATARECOVERY_REGISTER_PLUGIN(RarPlugin)
} // namespace
