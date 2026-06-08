// =============================================================================
//  DataRecovery/plugins/pub/PubPlugin.h
//
//  Microsoft Publisher (.pub). OLE2/CFBF compound document identified by a
//  "Contents" stream together with "Quill"-prefixed streams. Shares OleWalker.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::pub {

class PubPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "pub"; }
    std::string_view default_extension() const noexcept override { return ".pub"; }
    std::string_view display_name()      const noexcept override { return "Microsoft Publisher"; }

    Capabilities capabilities() const noexcept override { return Capabilities::Both; }
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::pub
