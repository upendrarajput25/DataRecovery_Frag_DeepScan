// =============================================================================
//  DataRecovery/plugins/nrw/NrwPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::nrw {

class NrwPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "nrw"; }
    std::string_view default_extension() const noexcept override { return ".nrw"; }
    std::string_view display_name()      const noexcept override { return "Nikon RAW (compact)"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;

    // TIFF-based RAW: no byte-level EOF marker. Completion is size-driven.
    bool has_terminator() const noexcept override { return false; }
};

} // namespace DataRecovery::plugins::nrw
