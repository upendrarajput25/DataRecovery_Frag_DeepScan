// =============================================================================
//  DataRecovery/plugins/pdf/PdfPlugin.h
//
//  Reference plugin for the PDF format. Demonstrates the simple end of the
//  spectrum: text-based file with %PDF- header and %%EOF footer.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::pdf {

class PdfPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "pdf"; }
    std::string_view default_extension() const noexcept override { return ".pdf"; }
    std::string_view display_name()      const noexcept override { return "Portable Document Format"; }

    Capabilities capabilities() const noexcept override {
        return Capabilities::Both;
    }

    const Signatures& signatures() const noexcept override;

    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::pdf
