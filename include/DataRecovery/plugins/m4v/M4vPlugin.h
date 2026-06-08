// =============================================================================
//  DataRecovery/plugins/m4v/M4vPlugin.h
//
//  Apple iTunes Video (.m4v) is the ISO Base Media File Format (ISO/IEC
//  14496-12) with a major brand of "M4V ". Structurally identical to .mp4
//  (a hierarchical atom/box tree with no plain-text markers and embedded raw
//  media in `mdat`); only the ftyp brand distinguishes it. This plugin claims
//  exclusively the "M4V " brand and cedes generic mp42 files to the mp4
//  plugin.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::m4v {

class M4vPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "m4v"; }
    std::string_view default_extension() const noexcept override { return ".m4v"; }
    std::string_view display_name()      const noexcept override { return "MPEG-4 Video"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::m4v
