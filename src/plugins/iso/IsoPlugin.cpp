// =============================================================================
//  DataRecovery/plugins/iso/IsoPlugin.cpp
//
//  ISO 9660: the Primary Volume Descriptor sits at sector 16 (file offset
//  0x8000). The descriptor begins with one byte of type (1 = primary)
//  followed by the 5-byte standard identifier "CD001" then a 1-byte version
//  (1). We detect "CD001" at +1 of a block.
//
//  Limitation: an ISO file actually begins at the very start of the device
//  / image, NOT at the sector where CD001 was found. A future phase will
//  add a "back up by 16 sectors" hook to the engine; for Phase 4 we record
//  the detection with a clear log message and recover from the descriptor
//  block forward.
// =============================================================================
#include "DataRecovery/plugins/iso/IsoPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::iso {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

bool has_cd001_at_offset_1(ByteView buf) noexcept {
    if (buf.size() < 7) return false;
    const auto type = static_cast<unsigned char>(buf[0]);
    if (type > 0xFF) return false;        // any byte allowed; PVD = 1, BVD = 0, etc.
    return  buf[1] == byte{'C'} && buf[2] == byte{'D'}
         && buf[3] == byte{'0'} && buf[4] == byte{'0'}
         && buf[5] == byte{'1'};
}

} // namespace

class IsoContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class IsoCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 7; }
    DetectResult detect(ByteView buf, std::uint64_t abs_off) noexcept override {
        DetectResult r; r.type_id = "iso";
        if (!has_cd001_at_offset_1(buf)) return r;
        r.hit = true; r.confidence = 0.85; r.consumed = 7;
        std::string sub = "iso:vd-type-";
        sub += std::to_string(static_cast<unsigned int>(static_cast<unsigned char>(buf[0])));
        r.detected_subtype = std::move(sub);
        DATARECOVERY_LOG_DEBUG("Iso: CD001 found at abs_offset=" << abs_off
            << " - actual file start is 16 sectors earlier");
        return r;
    }
};

class IsoParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<IsoContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (!has_cd001_at_offset_1(hdr)) return Status::InvalidArgument;
        auto& c = static_cast<IsoContext&>(base);
        c.add_accepted(hdr.size()); return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<IsoContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        // ISO bodies are largely opaque file data; mid-file CD001 occurrences
        // appear in nested volume descriptors which is reassuring.
        if (has_cd001_at_offset_1(buf)) {
            v.status = ValidationStatus::Accept; v.confidence = 0.80;
            v.reason = "additional volume descriptor"; c.add_accepted(buf.size());
            return v;
        }
        v.status = ValidationStatus::Maybe; v.confidence = 0.35;
        v.reason = "opaque ISO payload"; return v;
    }
    bool is_complete(const ParserContext& /*base*/) noexcept override { return false; }
};

const Signatures& IsoPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h; h.pattern = str_to_bytes("CD001"); h.offset_from_start = 1;
        h.label = "CD001@+1";
        sig.headers.push_back(std::move(h));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> IsoPlugin::make_carver() { return std::make_unique<IsoCarver>(); }
std::unique_ptr<IFileParser> IsoPlugin::make_parser() { return std::make_unique<IsoParser>(); }

} // namespace DataRecovery::plugins::iso

namespace DataRecovery::plugins::iso {
DATARECOVERY_REGISTER_PLUGIN(IsoPlugin)
} // namespace
