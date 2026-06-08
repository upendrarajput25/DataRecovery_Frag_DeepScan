// =============================================================================
//  DataRecovery/plugins/sr2/Sr2Plugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::sr2 {

class Sr2Plugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "sr2"; }
    std::string_view default_extension() const noexcept override { return ".sr2"; }
    std::string_view display_name()      const noexcept override { return "Sony RAW (legacy)"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    // size-less, terminator-free RAW: completion is driven by predicted size.
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::sr2
