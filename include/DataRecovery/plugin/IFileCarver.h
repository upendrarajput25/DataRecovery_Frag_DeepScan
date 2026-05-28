// =============================================================================
//  DataRecovery/plugin/IFileCarver.h
//
//  Stage 1 interface. A carver is asked to look at a byte buffer (typically
//  one disk block) and decide whether it begins a file of its associated
//  type. Carvers should be cheap; they run on the hot Stage 1 loop.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/Common.h"
#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <optional>

namespace DataRecovery {

class IFileCarver {
public:
    IFileCarver()                              = default;
    virtual ~IFileCarver()                     = default;
    IFileCarver(const IFileCarver&)            = delete;
    IFileCarver& operator=(const IFileCarver&) = delete;

    // Smallest number of bytes the carver needs to make a confident decision.
    // The engine guarantees at least this many bytes when calling detect().
    virtual std::size_t header_min_size() const noexcept = 0;

    // Examine `buf` (whose first byte sits at absolute offset `abs_offset`
    // on the device) and decide whether a file of this type begins here.
    //
    // Implementations must NOT assume buf.size() >= block_size; only
    // header_min_size() is guaranteed.
    virtual DetectResult detect(ByteView buf, std::uint64_t abs_offset) noexcept = 0;

    // If the format encodes its total size in the header (RIFF, ZIP EOCD
    // when reachable, etc.), return it. Otherwise nullopt.
    virtual std::optional<std::uint64_t> predict_size(ByteView header_bytes) noexcept {
        (void)header_bytes;
        return std::nullopt;
    }
};

} // namespace DataRecovery
