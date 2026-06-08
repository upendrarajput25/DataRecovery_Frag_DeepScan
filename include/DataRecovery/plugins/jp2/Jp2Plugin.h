// =============================================================================
//  DataRecovery/plugins/jp2/Jp2Plugin.h
//
//  JPEG 2000 (.jp2). Unlike bare-ftyp ISO-BMFF types, a JP2 file begins with a
//  12-byte JPEG-2000 signature box ('jP  ' + 0D 0A 87 0A) at +0, immediately
//  followed by an ftyp box at +12 whose major brand is "jp2 ". The carver keys
//  off the signature box plus the brand; the parser walks JP2 boxes via the
//  shared IsoBmffWalker and treats the codestream box (jp2c) as completeness.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::jp2 {

class Jp2Plugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "jp2"; }
    std::string_view default_extension() const noexcept override { return ".jp2"; }
    std::string_view display_name()      const noexcept override { return "JPEG 2000 Image"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::jp2
