// =============================================================================
//  DataRecovery/plugins/heic/HeicPlugin.h
//
//  HEIC (HEIF still image, ISO/IEC 23008-12). Like MP4 it is an ISO Base Media
//  File Format container, but the picture data lives under a top-level `meta`
//  box (item-based storage) rather than moov/mdat track storage. The carver
//  keys off the `ftyp` magic at +4 plus an HEIC-family brand; the parser walks
//  top-level boxes via the shared IsoBmffWalker and treats the presence of a
//  `meta` box as the completeness signal for a still image.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::heic {

class HeicPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "heic"; }
    std::string_view default_extension() const noexcept override { return ".heic"; }
    std::string_view display_name()      const noexcept override { return "HEIC Image"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::heic
