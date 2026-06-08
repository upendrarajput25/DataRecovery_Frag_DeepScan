// =============================================================================
//  DataRecovery/plugins/vsd/VsdPlugin.h
//
//  Visio drawing (.vsd). OLE2/CFBF compound document identified by a
//  "VisioDocument" stream. Shares OleWalker with the other OLE plugins.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::vsd {

class VsdPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "vsd"; }
    std::string_view default_extension() const noexcept override { return ".vsd"; }
    std::string_view display_name()      const noexcept override { return "Visio Drawing"; }

    Capabilities capabilities() const noexcept override { return Capabilities::Both; }
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::vsd
