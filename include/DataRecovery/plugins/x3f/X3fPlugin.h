// =============================================================================
//  DataRecovery/plugins/x3f/X3fPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::x3f {

class X3fPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "x3f"; }
    std::string_view default_extension() const noexcept override { return ".x3f"; }
    std::string_view display_name()      const noexcept override { return "Sigma Foveon RAW"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;

    bool has_terminator() const noexcept override { return false; }
};

} // namespace DataRecovery::plugins::x3f
