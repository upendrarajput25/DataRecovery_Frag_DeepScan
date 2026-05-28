// =============================================================================
//  DataRecovery/plugins/py/PyPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::py {

class PyPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "py"; }
    std::string_view default_extension() const noexcept override { return ".py"; }
    std::string_view display_name()      const noexcept override { return "Python source"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::py
