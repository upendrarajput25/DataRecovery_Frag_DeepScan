// =============================================================================
//  DataRecovery/plugins/heif/HeifPlugin.h
//
//  HEIF (High Efficiency Image File Format, ISO/IEC 23008-12) image container.
//  Like MP4, HEIF is an ISO Base Media File Format file: a hierarchical
//  atom/box structure with no plain-text markers. The image-specific brands
//  this plugin claims are 'mif1' / 'msf1' / 'heif'; the HEVC-coded brands
//  ('heic', 'heix', ...) belong to the heic sibling plugin. The Phase-2
//  parser is a structurally aware but lenient box walker built on the shared
//  IsoBmffWalker; the top-level 'meta' box is what makes a HEIF file complete.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::heif {

class HeifPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "heif"; }
    std::string_view default_extension() const noexcept override { return ".heif"; }
    std::string_view display_name()      const noexcept override { return "HEIF Image"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::heif
