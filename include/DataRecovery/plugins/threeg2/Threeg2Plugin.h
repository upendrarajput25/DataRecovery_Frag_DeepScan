// =============================================================================
//  DataRecovery/plugins/threeg2/Threeg2Plugin.h
//
//  3GPP2 Media (.3g2) - the CDMA-side sibling of 3GP, built on the ISO Base
//  Media File Format (ISO/IEC 14496-12). Like mp4 it is a hierarchical
//  atom/box container with no plain-text markers and raw media payloads in
//  `mdat`; what distinguishes a .3g2 is its ftyp major / compatible brand
//  ("3g2a", "3g2b", "3g2c"). The Phase-2 parser is a structurally aware but
//  lenient atom walker shared via shared::IsoBmffWalker.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::threeg2 {

class Threeg2Plugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "threeg2"; }
    std::string_view default_extension() const noexcept override { return ".3g2"; }
    std::string_view display_name()      const noexcept override { return "3GPP2 Media"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::threeg2
