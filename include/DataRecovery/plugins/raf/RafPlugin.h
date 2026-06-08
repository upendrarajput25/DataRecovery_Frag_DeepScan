// =============================================================================
//  DataRecovery/plugins/raf/RafPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::raf {

class RafPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "raf"; }
    std::string_view default_extension() const noexcept override { return ".raf"; }
    std::string_view display_name()      const noexcept override { return "Fujifilm RAW"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    // RAF is a size-less, terminator-free RAW container: it carries offsets and
    // sizes of the embedded JPEG + CFA data but has no byte-level EOF marker.
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::raf
