// =============================================================================
//  DataRecovery/plugins/iiq/IiqPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::iiq {

class IiqPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "iiq"; }
    std::string_view default_extension() const noexcept override { return ".iiq"; }
    std::string_view display_name()      const noexcept override { return "Phase One RAW"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    // Phase One RAW is a size-less, terminator-free TIFF variant.
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::iiq
