// =============================================================================
//  DataRecovery/plugins/zip/ZipPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::zip {

class ZipPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "zip"; }
    std::string_view default_extension() const noexcept override { return ".zip"; }
    std::string_view display_name()      const noexcept override { return "ZIP archive"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::zip
