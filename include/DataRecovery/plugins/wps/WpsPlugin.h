// =============================================================================
//  DataRecovery/plugins/wps/WpsPlugin.h
//
//  Microsoft Works document (.wps). OLE2/CFBF compound document identified by a
//  "CONTENTS" stream or a Works-specific stream. Shares OleWalker.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::wps {

class WpsPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "wps"; }
    std::string_view default_extension() const noexcept override { return ".wps"; }
    std::string_view display_name()      const noexcept override { return "Microsoft Works Document"; }

    Capabilities capabilities() const noexcept override { return Capabilities::Both; }
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::wps
