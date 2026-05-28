// =============================================================================
//  DataRecovery/utils/CpuId.h
//
//  Tiny CPUID-based feature probe. Initialised once on first call and cached.
//  Lets the engine pick AVX2-accelerated paths only when the host supports
//  them, falling back to scalar code otherwise.
// =============================================================================
#pragma once

namespace DataRecovery {

struct CpuFeatures {
    bool sse2     = false;
    bool sse42    = false;
    bool avx      = false;
    bool avx2     = false;
    bool avx512f  = false;     // foundation
    bool avx512bw = false;     // byte/word ops - what byte-wise scanners want
};

// Lazily initialised on first call; subsequent calls are O(1) and lock-free.
const CpuFeatures& cpu_features() noexcept;

} // namespace DataRecovery
