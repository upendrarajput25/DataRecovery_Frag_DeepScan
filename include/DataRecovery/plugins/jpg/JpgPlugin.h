// =============================================================================
//  DataRecovery/plugins/jpg/JpgPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::jpg {

class JpgPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "jpg"; }
    std::string_view default_extension() const noexcept override { return ".jpg"; }
    std::string_view display_name()      const noexcept override { return "JPEG / JFIF / EXIF"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::jpg
