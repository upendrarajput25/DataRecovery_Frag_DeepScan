// =============================================================================
//  DataRecovery/plugins/docx/DocxPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::docx {

class DocxPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "docx"; }
    std::string_view default_extension() const noexcept override { return ".docx"; }
    std::string_view display_name()      const noexcept override { return "Word OOXML Document"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::docx
