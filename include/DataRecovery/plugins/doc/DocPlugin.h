// =============================================================================
//  DataRecovery/plugins/doc/DocPlugin.h
//
//  Word 97-2003 (.doc). OLE2/CFBF compound document identified by a
//  "WordDocument" stream in the root directory. Shares OleWalker with the other
//  legacy-Office, Outlook, Publisher, Visio and Works plugins.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::doc {

class DocPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "doc"; }
    std::string_view default_extension() const noexcept override { return ".doc"; }
    std::string_view display_name()      const noexcept override { return "Word 97-2003 Document"; }

    Capabilities capabilities() const noexcept override { return Capabilities::Both; }
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::doc
