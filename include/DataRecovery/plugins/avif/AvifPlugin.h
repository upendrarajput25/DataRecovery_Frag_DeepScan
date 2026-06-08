// =============================================================================
//  DataRecovery/plugins/avif/AvifPlugin.h
//
//  AVIF (AV1 Image File Format) is an ISO Base Media File Format container
//  (ISO/IEC 14496-12) holding AV1-coded still images ('avif' brand) or image
//  sequences ('avis' brand). Like the MP4 reference plugin, the carver detects
//  the 'ftyp' box at offset +4 and confirms one of the AVIF brands; the
//  Phase-2 parser is a structurally aware but lenient box walker built on the
//  shared IsoBmffWalker. The image payload lives in 'mdat', referenced from
//  the 'meta' box, whose presence marks the file structurally complete.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::avif {

class AvifPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "avif"; }
    std::string_view default_extension() const noexcept override { return ".avif"; }
    std::string_view display_name()      const noexcept override { return "AVIF Image"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::avif
