// =============================================================================
//  DataRecovery/plugins/rw2/Rw2Plugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::rw2 {

class Rw2Plugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "rw2"; }
    std::string_view default_extension() const noexcept override { return ".rw2"; }
    std::string_view display_name()      const noexcept override { return "Panasonic RAW"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    // RW2 is a TIFF variant: a size-less, terminator-free RAW container.
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::rw2
