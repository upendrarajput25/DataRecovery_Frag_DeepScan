// =============================================================================
//  DataRecovery/plugins/xls/XlsPlugin.h
//
//  Excel 97-2003 (.xls). OLE2/CFBF compound document identified by a "Workbook"
//  (or legacy "Book") stream. Shares OleWalker with the other OLE plugins.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"

namespace DataRecovery::plugins::xls {

class XlsPlugin final : public IFilePlugin {
public:
    std::string_view type_id()           const noexcept override { return "xls"; }
    std::string_view default_extension() const noexcept override { return ".xls"; }
    std::string_view display_name()      const noexcept override { return "Excel 97-2003 Workbook"; }

    Capabilities capabilities() const noexcept override { return Capabilities::Both; }
    bool has_terminator() const noexcept override { return false; }

    const Signatures& signatures() const noexcept override;
    std::unique_ptr<IFileCarver> make_carver() override;
    std::unique_ptr<IFileParser> make_parser() override;
};

} // namespace DataRecovery::plugins::xls
