// =============================================================================
//  DataRecovery/plugins/cr2/Cr2Plugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::cr2 {

class Cr2Plugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "cr2"; }
    std::string_view default_extension() const noexcept override { return ".cr2"; }
    std::string_view display_name()      const noexcept override { return "Canon RAW v2"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    // CR2 is a TIFF variant: a size-less, terminator-free RAW container.
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::cr2
