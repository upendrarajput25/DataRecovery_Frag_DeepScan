// =============================================================================
//  DataRecovery/plugins/pef/PefPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::pef {

class PefPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "pef"; }
    std::string_view default_extension() const noexcept override { return ".pef"; }
    std::string_view display_name()      const noexcept override { return "Pentax RAW"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    // PEF is a TIFF container holding opaque sensor data; there is no byte-level
    // end-of-file marker, so Stage 1 finalises on natural run end.
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::pef
