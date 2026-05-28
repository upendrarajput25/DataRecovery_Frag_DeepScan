// =============================================================================
//  DataRecovery/plugin/IFilePlugin.h
//
//  The top-level file-type interface. One IFilePlugin instance per supported
//  format (pdf, mp4, png, ...). Engine talks to plugins exclusively through
//  this interface; concrete formats subclass it.
//
//  Built-in plugins register themselves via DATARECOVERY_REGISTER_PLUGIN.
//  External plugins live in DLLs that export DataRecoveryCreatePlugin.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/Common.h"
#include "DataRecovery/plugin/IFileCarver.h"
#include "DataRecovery/plugin/IFileParser.h"
#include "DataRecovery/utils/Common.h"

#include <memory>
#include <string_view>

namespace DataRecovery {

class IFilePlugin {
public:
    IFilePlugin()                              = default;
    virtual ~IFilePlugin()                     = default;
    IFilePlugin(const IFilePlugin&)            = delete;
    IFilePlugin& operator=(const IFilePlugin&) = delete;

    // Lowercase, dot-free identifier ("pdf", "mp4", "docx", ...). Used as
    // the key in PluginManager and as a tag in logs and recovered-file names.
    virtual std::string_view type_id() const noexcept = 0;

    // Default file extension to apply to recovered files, including the dot.
    virtual std::string_view default_extension() const noexcept = 0;

    // Header / footer signatures used by Stage 1 to flag candidate offsets.
    virtual const Signatures& signatures() const noexcept = 0;

    // Bitmask of supported recovery modes.
    virtual Capabilities capabilities() const noexcept = 0;

    // Factory methods. A fresh carver / parser per call. Both must be safe
    // to run on different threads (the engine creates one carver per Stage 1
    // worker; one parser per fragmented file in Stage 2).
    virtual std::unique_ptr<IFileCarver> make_carver() = 0;
    virtual std::unique_ptr<IFileParser> make_parser() = 0;

    // Optional: human-readable name for UI ("Portable Document Format").
    virtual std::string_view display_name() const noexcept {
        return type_id();
    }

    // Does this format have an end-of-file marker that the parser can
    // detect (e.g. PNG IEND, JPEG EOI, PDF %%EOF, MP4 well-formed atoms)?
    // Returns false for formats whose stream has no terminator (MP3, CSV,
    // JSON, plain text). For terminator-less plugins, Stage 1 finalises
    // a file as "complete" when the run ends naturally (REJECT or another
    // strong-anchor header) instead of enrolling the file as fragmented.
    virtual bool has_terminator() const noexcept { return true; }
};

} // namespace DataRecovery

// -----------------------------------------------------------------------------
//  External-plugin DLL ABI
//
//  A DLL plugin exports exactly one function:
//
//      extern "C" __declspec(dllexport)
//      DataRecovery::IFilePlugin*
//      DataRecoveryCreatePlugin(std::uint32_t abi_version);
//
//  The function returns a heap-allocated plugin if the requested ABI matches
//  ::DataRecovery::kPluginAbiVersion, or nullptr otherwise. Ownership
//  transfers to the manager, which deletes via std::unique_ptr.
// -----------------------------------------------------------------------------
extern "C" {
    // Forward typedef for callers that need the function-pointer signature.
    typedef DataRecovery::IFilePlugin* (*DataRecoveryCreatePlugin_fn)(std::uint32_t abi_version);
}
