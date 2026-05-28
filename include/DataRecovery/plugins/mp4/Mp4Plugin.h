// =============================================================================
//  DataRecovery/plugins/mp4/Mp4Plugin.h
//
//  Reference plugin for the MP4 / ISO Base Media File Format (ISO/IEC 14496-12).
//  Demonstrates the complex end of the spectrum: a hierarchical atom/box
//  structure with no plain-text markers, no terminator atom, and embedded
//  raw media payloads in `mdat`. The Phase-2 parser is a structurally aware
//  but lenient atom walker; deeper validation (sample-table-driven mdat
//  membership) is intentionally deferred to a later phase.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::mp4 {

class Mp4Plugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "mp4"; }
    std::string_view default_extension() const noexcept override { return ".mp4"; }
    std::string_view display_name()      const noexcept override { return "MPEG-4 / ISO BMFF"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::mp4
