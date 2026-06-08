// =============================================================================
//  DataRecovery/plugins/msg/MsgPlugin.h
//
//  Outlook message (.msg). OLE2/CFBF compound document identified by the
//  "__substg1.0_" / "__properties_version1.0" property streams. Shares
//  OleWalker with the other OLE plugins.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::msg {

class MsgPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "msg"; }
    std::string_view default_extension() const noexcept override { return ".msg"; }
    std::string_view display_name()      const noexcept override { return "Outlook Message"; }

    Capabilities capabilities() const noexcept override { return Capabilities::Both; }
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::msg
