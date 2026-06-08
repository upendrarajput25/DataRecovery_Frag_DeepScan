// =============================================================================
//  DataRecovery/plugins/threegp/ThreegpPlugin.h
//
//  3GPP Media (.3gp) - the mobile-telephony profile of the ISO Base Media
//  File Format (3GPP TS 26.244). Structurally identical to MP4: a flat tree
//  of size-prefixed boxes led by an 'ftyp' major-brand box. This plugin claims
//  the 3GPP brands ('3gp4'..'3gr6') and cedes everything else to the generic
//  mp4 plugin. The Phase-2 parser is a lenient ISO-BMFF box walker built on
//  the shared IsoBmffWalker.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::threegp {

class ThreegpPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "threegp"; }
    std::string_view default_extension() const noexcept override { return ".3gp"; }
    std::string_view display_name()      const noexcept override { return "3GPP Media"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::threegp
