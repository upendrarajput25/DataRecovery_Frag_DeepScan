// =============================================================================
//  DataRecovery/plugins/css/CssPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::css {

class CssPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "css"; }
    std::string_view default_extension() const noexcept override { return ".css"; }
    std::string_view display_name()      const noexcept override { return "Cascading Style Sheets"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::css
