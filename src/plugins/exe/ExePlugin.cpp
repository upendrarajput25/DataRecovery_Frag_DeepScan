// =============================================================================
//  DataRecovery/plugins/exe/ExePlugin.cpp
//
//  PE layout:
//    [ "MZ" : 2 ][ DOS stub ... ]
//    At offset 0x3C: u32 LE pointer to "PE\0\0" + COFF header.
//
//  We accept a candidate as PE iff:
//    - bytes 0..1 are 'M','Z'
//    - the e_lfanew at +0x3C points within the buffer
//    - bytes at e_lfanew are "PE\0\0"
// =============================================================================
#include "DataRecovery/plugins/exe/ExePlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <cstdint>
#include <cstring>

namespace DataRecovery::plugins::exe {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

inline std::uint32_t le32(const byte* p) noexcept {
    return  static_cast<std::uint32_t>(static_cast<unsigned char>(p[0]))        |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[2])) << 16)|
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[3])) << 24);
}

bool looks_like_pe(ByteView buf) noexcept {
    if (buf.size() < 0x40) return false;
    if (!(buf[0] == byte{'M'} && buf[1] == byte{'Z'})) return false;
    const std::uint32_t e_lfanew = le32(buf.data() + 0x3C);
    if (e_lfanew == 0 || e_lfanew + 4 > buf.size()) return false;
    return  buf[e_lfanew + 0] == byte{'P'} && buf[e_lfanew + 1] == byte{'E'}
         && buf[e_lfanew + 2] == byte{0}   && buf[e_lfanew + 3] == byte{0};
}

} // namespace

class ExeContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class ExeCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 0x100; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "exe";
        if (!looks_like_pe(buf)) return r;
        r.hit = true; r.confidence = 0.94; r.consumed = 0x40;
        return r;
    }
};

class ExeParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<ExeContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (!looks_like_pe(hdr)) return Status::InvalidArgument;
        auto& c = static_cast<ExeContext&>(base);
        c.add_accepted(hdr.size()); return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<ExeContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        // PE bodies have no mid-file structural markers we can rely on without
        // walking the section table - that's a Phase 5 refinement. Accept on
        // faith with low confidence.
        v.status = ValidationStatus::Maybe; v.confidence = 0.40;
        v.reason = "opaque PE body fragment";
        return v;
    }
    bool is_complete(const ParserContext& /*base*/) noexcept override { return false; }
};

const Signatures& ExePlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h; h.pattern = str_to_bytes("MZ"); h.label = "MZ";
        sig.headers.push_back(std::move(h));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> ExePlugin::make_carver() { return std::make_unique<ExeCarver>(); }
std::unique_ptr<IFileParser> ExePlugin::make_parser() { return std::make_unique<ExeParser>(); }

} // namespace DataRecovery::plugins::exe

namespace DataRecovery::plugins::exe {
DATARECOVERY_REGISTER_PLUGIN(ExePlugin)
} // namespace
