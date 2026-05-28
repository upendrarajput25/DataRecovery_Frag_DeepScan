// =============================================================================
//  DataRecovery/plugin/IFileParser.h
//
//  Stage 2 interface. A parser owns the structural validation logic for one
//  file type and decides, given a candidate block of bytes, whether that
//  block plausibly belongs to the in-progress file represented by `ctx`.
//
//  Parsers may be expensive (they're per-file, not per-block) and may
//  maintain rich state via their concrete ParserContext subclass.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/Common.h"
#include "DataRecovery/utils/Common.h"

#include <memory>

namespace DataRecovery {

class IFileParser {
public:
    IFileParser()                              = default;
    virtual ~IFileParser()                     = default;
    IFileParser(const IFileParser&)            = delete;
    IFileParser& operator=(const IFileParser&) = delete;

    // Construct a fresh per-file parser context. The engine owns the lifetime;
    // parsers must not retain the pointer.
    virtual std::unique_ptr<ParserContext> make_context() = 0;

    // Seed the context with the file's header (the bytes that triggered
    // Stage 1 detection). After this call, ctx.accepted_bytes() > 0.
    virtual Status seed_with_header(ParserContext& ctx,
                                    ByteView header_bytes,
                                    std::uint64_t abs_offset) = 0;

    // Decide whether `candidate` (one block, generally at `abs_offset`)
    // belongs to this file at this point in its assembly. See the
    // ValidationStatus enum for the full semantics.
    virtual Validation validate_fragment(ParserContext& ctx,
                                         ByteView candidate,
                                         std::uint64_t abs_offset) = 0;

    // True once the parser believes the file is structurally complete.
    virtual bool is_complete(const ParserContext& ctx) noexcept = 0;

    // Optional hint to help the proximity scanner narrow its search.
    virtual Hint predict_next(const ParserContext& ctx) noexcept {
        (void)ctx;
        return Hint{};
    }

    // Re-evaluate stashed MAYBE candidates. Some formats accumulate enough
    // state over time to retroactively accept earlier suspicious fragments.
    virtual void reconsider_maybes(ParserContext& ctx) {
        (void)ctx;
    }
};

} // namespace DataRecovery
