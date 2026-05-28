// =============================================================================
//  DataRecovery/utils/CpuId.cpp
// =============================================================================
#include "DataRecovery/utils/CpuId.h"

#if defined(_MSC_VER)
  #include <intrin.h>
#endif

namespace DataRecovery {

namespace {

CpuFeatures probe() noexcept {
    CpuFeatures f;
#if defined(_MSC_VER)
    int regs[4] = {0, 0, 0, 0};

    // Maximum supported leaf
    __cpuid(regs, 0);
    const int max_leaf = regs[0];

    if (max_leaf >= 1) {
        __cpuid(regs, 1);
        const unsigned int ecx1 = static_cast<unsigned int>(regs[2]);
        const unsigned int edx1 = static_cast<unsigned int>(regs[3]);
        f.sse2  = (edx1 & (1u << 26)) != 0;
        f.sse42 = (ecx1 & (1u << 20)) != 0;
        f.avx   = (ecx1 & (1u << 28)) != 0;
    }

    if (max_leaf >= 7) {
        __cpuidex(regs, 7, 0);
        const unsigned int ebx7 = static_cast<unsigned int>(regs[1]);
        f.avx2     = (ebx7 & (1u <<  5)) != 0;
        f.avx512f  = (ebx7 & (1u << 16)) != 0;
        f.avx512bw = (ebx7 & (1u << 30)) != 0;
    }
#endif
    return f;
}

} // namespace

const CpuFeatures& cpu_features() noexcept {
    static const CpuFeatures kFeatures = probe();
    return kFeatures;
}

} // namespace DataRecovery
