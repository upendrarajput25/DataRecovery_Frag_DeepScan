// =============================================================================
//  DataRecovery/utils/ZlibStreamValidator.h
//
//  Incremental zlib (RFC 1950) stream validator. Consumes input bytes and
//  reports whether they form a syntactically valid continuation of a zlib
//  stream. Used by Stage 2 to test candidate fragments for fragmented files
//  whose payload is zlib-compressed (PNG IDAT, ZIP/DOCX/XLSX/PPTX deflate
//  streams).
//
//  Key feature: snapshot / restore. Stage 2 takes a snapshot, feeds a
//  candidate's bytes; if the validator returns Error, restore the snapshot
//  and try the next candidate. This is what makes byte-exact recovery
//  possible without filesystem metadata: only the *correct* next fragment
//  produces a valid continuation of the zlib stream.
//
//  Internally backed by miniz tinfl. Output bytes are decompressed into a
//  32 KB sliding window and discarded - we only care about validity.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace DataRecovery {

class ZlibStreamValidator {
public:
    enum class Status : std::uint8_t {
        Init,         // never fed any bytes
        InProgress,   // some bytes consumed, decoder needs more input
        Complete,     // zlib stream finished cleanly
        Error,        // bad data - candidate doesn't continue the stream
    };

    ZlibStreamValidator();
    ~ZlibStreamValidator();

    ZlibStreamValidator(const ZlibStreamValidator&)            = delete;
    ZlibStreamValidator& operator=(const ZlibStreamValidator&) = delete;
    ZlibStreamValidator(ZlibStreamValidator&&) noexcept;
    ZlibStreamValidator& operator=(ZlibStreamValidator&&) noexcept;

    // Reset to a fresh zlib stream (clears decoder + dictionary).
    void reset();

    // Feed input bytes. Returns the status after consumption.
    // Output bytes are discarded into a 32 KB circular dictionary buffer;
    // we never expose them to the caller.
    Status feed(ByteView input);

    // Lightweight state snapshot for try-and-revert. Cost: ~2.5 KB of
    // tinfl state + 32 KB dictionary copy.
    struct Snapshot {
        std::vector<unsigned char> blob;
    };
    Snapshot save() const;
    void     restore(const Snapshot& snap);

    [[nodiscard]] Status         status()    const noexcept;
    [[nodiscard]] std::uint64_t  bytes_in()  const noexcept;
    [[nodiscard]] std::uint64_t  bytes_out() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace DataRecovery
