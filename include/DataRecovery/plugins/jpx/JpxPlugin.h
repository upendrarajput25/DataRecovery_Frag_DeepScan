// =============================================================================
//  DataRecovery/plugins/jpx/JpxPlugin.h
//
//  JPEG 2000 Extended (.jpf / .jpx). Same 12-byte JP2 signature box at +0 as
//  .jp2, but the ftyp major brand at +20 is "jpx ". Disambiguated from jp2 by
//  that brand. Parser walks JP2 boxes via the shared IsoBmffWalker.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::jpx {

class JpxPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "jpx"; }
    std::string_view default_extension() const noexcept override { return ".jpf"; }
    std::string_view display_name()      const noexcept override { return "JPEG 2000 Extended"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::jpx
