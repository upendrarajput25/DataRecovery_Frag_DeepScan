// =============================================================================
//  DataRecovery/plugins/orf/OrfPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::orf {

class OrfPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "orf"; }
    std::string_view default_extension() const noexcept override { return ".orf"; }
    std::string_view display_name()      const noexcept override { return "Olympus RAW"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;

    bool has_terminator() const noexcept override { return false; }
};

} // namespace DataRecovery::plugins::orf
