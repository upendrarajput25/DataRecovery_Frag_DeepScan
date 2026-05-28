// =============================================================================
//  DataRecovery/recovery/ZeroBlockDetector.h
//
//  Returns true iff every byte in the buffer is zero. Stage 1 calls this on
//  every block; an all-zero block is marked USED and skipped without further
//  plugin work. The check is on the hot path - it must be fast.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

namespace DataRecovery {

class ZeroBlockDetector {
public:
    // Picks AVX2 or scalar at runtime via cpu_features().
    static bool is_zero(ByteView buf) noexcept;

    // Force a particular implementation - exposed for tests / benchmarks.
    static bool is_zero_avx2(const byte* p, std::size_t n) noexcept;
    static bool is_zero_scalar(const byte* p, std::size_t n) noexcept;
};

} // namespace DataRecovery
