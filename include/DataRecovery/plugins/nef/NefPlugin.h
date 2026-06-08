// =============================================================================
//  DataRecovery/plugins/nef/NefPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::nef {

class NefPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "nef"; }
    std::string_view default_extension() const noexcept override { return ".nef"; }
    std::string_view display_name()      const noexcept override { return "Nikon RAW"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    // TIFF-based RAW: no byte EOF marker, so the run ends on a strong anchor.
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::nef
