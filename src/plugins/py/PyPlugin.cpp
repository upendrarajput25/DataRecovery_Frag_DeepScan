// =============================================================================
//  DataRecovery/plugins/py/PyPlugin.cpp
// =============================================================================
#include "DataRecovery/plugins/py/PyPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::py {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

bool starts_with(ByteView buf, std::string_view s) noexcept {
    if (buf.size() < s.size()) return false;
    return std::memcmp(buf.data(), s.data(), s.size()) == 0;
}

double printable_ratio(ByteView buf) noexcept {
    if (buf.empty()) return 0.0;
    std::size_t p = 0;
    for (auto b : buf) {
        const auto c = static_cast<unsigned char>(b);
        if ((c >= 0x20 && c <= 0x7E) || c == '\r' || c == '\n' || c == '\t') ++p;
    }
    return double(p) / double(buf.size());
}

} // namespace

class PyContext final : public ParserContext {
public:
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class PyCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 16; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "py";
        if (starts_with(buf, "#!/usr/bin/env python")
         || starts_with(buf, "#!/usr/bin/python")
         || starts_with(buf, "# -*- coding")
         || starts_with(buf, "import ")
         || starts_with(buf, "from ")
         || starts_with(buf, "def ")
         || starts_with(buf, "class ")
         || starts_with(buf, "if __name__")) {
            if (printable_ratio(buf) < 0.90) return r;
            r.hit = true; r.confidence = 0.55; r.consumed = 8;
            return r;
        }
        return r;
    }
};

class PyParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<PyContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (printable_ratio(hdr) < 0.85) return Status::InvalidArgument;
        auto& c = static_cast<PyContext&>(base);
        c.add_accepted(hdr.size()); return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<PyContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        const double pr = printable_ratio(buf);
        if (pr < 0.80) {
            v.status = ValidationStatus::Reject; v.reason = "non-text"; return v;
        }
        v.status = ValidationStatus::Accept; v.confidence = 0.62;
        v.reason = "printable-text fragment"; c.add_accepted(buf.size());
        return v;
    }
    bool is_complete(const ParserContext& /*base*/) noexcept override { return false; }
};

const Signatures& PyPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        for (auto kw : { "#!/usr/bin/env python", "#!/usr/bin/python",
                         "# -*- coding", "import ", "from ", "def ",
                         "class ", "if __name__" }) {
            Signature h; h.pattern = str_to_bytes(kw); h.label = kw;
            sig.headers.push_back(std::move(h));
        }
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> PyPlugin::make_carver() { return std::make_unique<PyCarver>(); }
std::unique_ptr<IFileParser> PyPlugin::make_parser() { return std::make_unique<PyParser>(); }

} // namespace DataRecovery::plugins::py

namespace DataRecovery::plugins::py {
DATARECOVERY_REGISTER_PLUGIN(PyPlugin)
} // namespace
