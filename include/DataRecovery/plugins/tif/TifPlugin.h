// =============================================================================
//  DataRecovery/plugins/tif/TifPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::tif {

class TifPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "tif"; }
    std::string_view default_extension() const noexcept override { return ".tif"; }
    std::string_view display_name()      const noexcept override { return "TIFF Image"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    // TIFF / RAW streams carry no byte EOF marker; size is derived structurally.
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::tif
