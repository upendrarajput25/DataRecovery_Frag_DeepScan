// =============================================================================
//  DataRecovery/plugins/ppt/PptPlugin.h
//
//  PowerPoint 97-2003 (.ppt). OLE2/CFBF compound document identified by a
//  "PowerPoint Document" stream. Shares OleWalker with the other OLE plugins.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::ppt {

class PptPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "ppt"; }
    std::string_view default_extension() const noexcept override { return ".ppt"; }
    std::string_view display_name()      const noexcept override { return "PowerPoint 97-2003"; }

    Capabilities capabilities() const noexcept override { return Capabilities::Both; }
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::ppt
