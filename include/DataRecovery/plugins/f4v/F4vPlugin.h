// =============================================================================
//  DataRecovery/plugins/f4v/F4vPlugin.h
//
//  Adobe Flash MP4 Video (.f4v). An ISO Base Media File Format container
//  (ISO/IEC 14496-12) whose 'ftyp' major / compatible brand is "f4v " (or
//  "F4V "). Structurally identical to .mp4; the brand is what distinguishes
//  it, so this plugin reuses the shared ISO-BMFF atom walker and cedes any
//  buffer whose brand is not one of ours to the generic mp4 plugin.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::f4v {

class F4vPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "f4v"; }
    std::string_view default_extension() const noexcept override { return ".f4v"; }
    std::string_view display_name()      const noexcept override { return "Flash MP4 Video"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::f4v
