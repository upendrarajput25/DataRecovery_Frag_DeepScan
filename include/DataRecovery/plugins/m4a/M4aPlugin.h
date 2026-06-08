// =============================================================================
//  DataRecovery/plugins/m4a/M4aPlugin.h
//
//  M4A (MPEG-4 Audio) is an ISO Base Media File Format (ISO/IEC 14496-12)
//  container carrying iTunes-style AAC audio. Structurally it is identical to
//  MP4 - the only distinguishing marker is the 'ftyp' major / compatible brand
//  "M4A ". This plugin reuses the shared IsoBmffWalker box-walk and cedes any
//  ftyp candidate whose brand is not M4A to the generic mp4 (or another
//  sibling) plugin.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::m4a {

class M4aPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "m4a"; }
    std::string_view default_extension() const noexcept override { return ".m4a"; }
    std::string_view display_name()      const noexcept override { return "MPEG-4 Audio"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::m4a
