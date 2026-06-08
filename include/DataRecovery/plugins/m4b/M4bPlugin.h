// =============================================================================
//  DataRecovery/plugins/m4b/M4bPlugin.h
//
//  MPEG-4 Audiobook (.m4b) - an ISO Base Media File Format container that is
//  structurally identical to .m4a/.mp4 but declares the "M4B " brand in its
//  'ftyp' atom. The audiobook variant adds chapter markers and bookmark
//  metadata, but at the box-walk level it is the same lenient atom walker as
//  the mp4 reference plugin, sharing DataRecovery::plugins::shared::IsoBmffWalker.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::m4b {

class M4bPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "m4b"; }
    std::string_view default_extension() const noexcept override { return ".m4b"; }
    std::string_view display_name()      const noexcept override { return "MPEG-4 Audiobook"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::m4b
