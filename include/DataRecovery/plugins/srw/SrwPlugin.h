// =============================================================================
//  DataRecovery/plugins/srw/SrwPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::srw {

class SrwPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "srw"; }
    std::string_view default_extension() const noexcept override { return ".srw"; }
    std::string_view display_name()      const noexcept override { return "Samsung RAW"; }
    Capabilities     capabilities()      const noexcept override { return Capabilities::Both; }

    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::srw
