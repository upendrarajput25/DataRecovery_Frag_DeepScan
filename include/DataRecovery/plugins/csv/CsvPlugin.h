// =============================================================================
//  DataRecovery/plugins/csv/CsvPlugin.h
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::csv {

class CsvPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "csv"; }
    std::string_view default_extension() const noexcept override { return ".csv"; }
    std::string_view display_name()      const noexcept override { return "CSV (text-heuristic)"; }
    Capabilities      capabilities()      const noexcept override { return Capabilities::Both; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::csv
