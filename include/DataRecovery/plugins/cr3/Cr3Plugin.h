// =============================================================================
//  DataRecovery/plugins/cr3/Cr3Plugin.h
//
//  Canon RAW v3 (.cr3). A Canon-specific container built on the ISO Base Media
//  File Format (ISO/IEC 14496-12): a 'ftyp' atom whose major brand is "crx ",
//  followed by the familiar moov / mdat / uuid top-level box mix. The carver
//  detects the 'ftyp' fourcc at +4 and requires the "crx " brand so the
//  generic mp4 / mov siblings cede the candidate; the Phase-2 parser reuses
//  the shared ISO-BMFF box walker (see Mp4Plugin for the reference pattern).
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::cr3 {

class Cr3Plugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "cr3"; }
    std::string_view default_extension() const noexcept override { return ".cr3"; }
    std::string_view display_name()      const noexcept override { return "Canon RAW v3"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::cr3
