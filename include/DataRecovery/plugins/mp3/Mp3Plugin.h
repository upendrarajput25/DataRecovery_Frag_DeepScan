// =============================================================================
//  DataRecovery/plugins/mp3/Mp3Plugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::mp3 {

class Mp3Plugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "mp3"; }
    std::string_view default_extension() const noexcept override { return ".mp3"; }
    std::string_view display_name()      const noexcept override { return "MPEG-1/2 Audio Layer III"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }
    bool              has_terminator()    const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::mp3
