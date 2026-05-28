// =============================================================================
//  DataRecovery/plugin/Common.h
//
//  Types shared between the engine and every file-type plugin. Frozen as part
//  of the plugin ABI: changes here require bumping kPluginAbiVersion.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace DataRecovery {

// -----------------------------------------------------------------------------
//  Plugin ABI version
//
//  Bump this whenever any class layout, function signature, or struct in this
//  header (or in IFileCarver / IFileParser / IFilePlugin) changes. The DLL
//  factory (DataRecoveryCreatePlugin) takes this value as an argument; the
//  manager refuses to load a plugin that reports a different version.
// -----------------------------------------------------------------------------
inline constexpr std::uint32_t kPluginAbiVersion = 1;

// -----------------------------------------------------------------------------
//  Signatures - byte patterns that identify a file type
// -----------------------------------------------------------------------------
struct Signature {
    std::vector<byte> pattern;          // exact bytes to match
    std::vector<byte> mask;             // empty = exact match; otherwise 0xFF=must-match, 0x00=wildcard
    std::int64_t      offset_from_start = 0;   // expected offset within the file (e.g. mp4 'ftyp' is at +4)
    std::string       label;                   // human-readable, for logging
};

struct Signatures {
    std::vector<Signature> headers;     // beginning-of-file markers
    std::vector<Signature> footers;     // end-of-file markers (may be empty for size-bounded formats)
};

// -----------------------------------------------------------------------------
//  Capabilities flags (bitmask)
// -----------------------------------------------------------------------------
enum class Capabilities : std::uint32_t {
    None       = 0,
    Continuous = 1u << 0,    // plugin can recover continuous instances of this type
    Fragmented = 1u << 1,    // plugin's parser can validate individual fragments
    Both       = Continuous | Fragmented
};

constexpr Capabilities operator|(Capabilities a, Capabilities b) noexcept {
    return static_cast<Capabilities>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}
constexpr Capabilities operator&(Capabilities a, Capabilities b) noexcept {
    return static_cast<Capabilities>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}
constexpr bool has(Capabilities mask, Capabilities flag) noexcept {
    return (static_cast<std::uint32_t>(mask) & static_cast<std::uint32_t>(flag)) != 0;
}

// -----------------------------------------------------------------------------
//  DetectResult - returned by IFileCarver::detect()
// -----------------------------------------------------------------------------
struct DetectResult {
    bool         hit        = false;
    double       confidence = 0.0;     // [0..1]
    std::size_t  consumed   = 0;       // how many bytes from the buffer the carver consumed
    std::string  type_id;              // copy of the plugin's type_id for downstream identification

    std::optional<std::uint64_t> predicted_size;   // bytes, if the format declares it (e.g. RIFF length)
    std::optional<std::string>   detected_subtype; // e.g. "mp4:isom" vs. "mp4:mp42"
};

// -----------------------------------------------------------------------------
//  ValidationStatus / Validation - returned by IFileParser::validate_fragment()
//
//  ACCEPT: the parser is confident this fragment belongs to the file at the
//          given logical offset. Engine streams the bytes to the partial
//          file and marks the source block USED.
//
//  REJECT: definitively not part of the file. Engine moves on; never retries.
//
//  MAYBE : structurally plausible but not yet provable in isolation. Engine
//          stashes the candidate; re-evaluates after more fragments land.
//          This is the lever that unlocks 100% recovery on heavily
//          fragmented files.
// -----------------------------------------------------------------------------
enum class ValidationStatus : std::uint8_t {
    Reject = 0,
    Maybe  = 1,
    Accept = 2,
};

struct Validation {
    ValidationStatus status         = ValidationStatus::Reject;
    double           confidence     = 0.0;     // [0..1]
    std::uint64_t    logical_offset = 0;       // where this fragment fits in the reconstructed file
    std::size_t      consumed       = 0;       // bytes of the candidate the parser advanced through
    std::string      reason;                   // optional human-readable reason (logged on REJECT/MAYBE)
};

// -----------------------------------------------------------------------------
//  Hint - parser's prediction of where the next fragment is likely to be
// -----------------------------------------------------------------------------
struct Hint {
    bool                          have_prediction = false;
    std::optional<std::uint64_t>  expected_size;          // total size if known
    std::optional<std::uint64_t>  next_logical_offset;    // where in the file we are
    std::string                   note;                    // free-form, for diagnostics
};

// -----------------------------------------------------------------------------
//  ParserContext - opaque per-file state owned by the engine, written by
//  the parser. Plugins derive concrete contexts; the engine handles them
//  through this base.
// -----------------------------------------------------------------------------
class ParserContext {
public:
    ParserContext()                                = default;
    virtual ~ParserContext()                       = default;
    ParserContext(const ParserContext&)            = delete;
    ParserContext& operator=(const ParserContext&) = delete;

    // Logical bytes accepted so far. Updated by the parser via mutators in
    // its concrete subclass; read-only from outside.
    std::uint64_t accepted_bytes() const noexcept { return accepted_bytes_; }
    std::uint64_t expected_size()  const noexcept { return expected_size_; }
    bool          marked_complete() const noexcept { return complete_; }

    // Stage 2 only: revoke a "complete" mark made by a stray footer that
    // belongs to a different file (e.g. a PNG IEND chunk from another image).
    // The parser will continue assembling fragments after this is called.
    void          reset_completion() noexcept { complete_ = false; }

protected:
    std::uint64_t accepted_bytes_ = 0;
    std::uint64_t expected_size_  = 0;     // 0 = unknown
    bool          complete_       = false;
};

// -----------------------------------------------------------------------------
//  FileMetadata - what a successful detect() yields to the engine
// -----------------------------------------------------------------------------
struct FileMetadata {
    std::string                  type_id;
    std::string                  extension;          // including leading dot, e.g. ".pdf"
    std::uint64_t                first_block_offset = 0;
    std::optional<std::uint64_t> declared_total_size;
    std::optional<std::string>   subtype;
    double                       header_confidence = 0.0;
};

} // namespace DataRecovery
