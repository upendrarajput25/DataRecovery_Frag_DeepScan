// =============================================================================
//  DataRecovery/plugins/mov/MovPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::mov {

class MovPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "mov"; }
    std::string_view default_extension() const noexcept override { return ".mov"; }
    std::string_view display_name()      const noexcept override { return "QuickTime / ISO BMFF (mov)"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::mov
