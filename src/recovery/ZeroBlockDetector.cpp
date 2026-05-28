// =============================================================================
//  DataRecovery/recovery/ZeroBlockDetector.cpp
// =============================================================================
#include "DataRecovery/recovery/ZeroBlockDetector.h"
#include "DataRecovery/utils/CpuId.h"

#include <cstdint>
#include <cstring>

#if defined(_MSC_VER)
  #include <immintrin.h>
#endif

namespace DataRecovery {

// -----------------------------------------------------------------------------
//  Scalar path. Reads up to 8 bytes at a time as uint64_t and ORs them
//  together; the final test against zero costs one comparison.
// -----------------------------------------------------------------------------
bool ZeroBlockDetector::is_zero_scalar(const byte* p, std::size_t n) noexcept {
    if (!p || n == 0) return true;

    const auto* u8 = reinterpret_cast<const std::uint8_t*>(p);

    // Align to 8 bytes.
    while (n > 0 && (reinterpret_cast<std::uintptr_t>(u8) & 7u) != 0) {
        if (*u8 != 0) return false;
        ++u8; --n;
    }

    const auto* u64 = reinterpret_cast<const std::uint64_t*>(u8);
    std::size_t qcount = n / 8;
    std::uint64_t acc = 0;
    for (std::size_t i = 0; i < qcount; ++i) {
        acc |= u64[i];
    }
    if (acc != 0) return false;

    u8 = reinterpret_cast<const std::uint8_t*>(u64 + qcount);
    n  -= qcount * 8;
    for (std::size_t i = 0; i < n; ++i) {
        if (u8[i] != 0) return false;
    }
    return true;
}

// -----------------------------------------------------------------------------
//  AVX2 path. Each iteration ORs four 256-bit lanes together (= 128 bytes per
//  loop) and checks the accumulator against zero. Tail handled by scalar.
// -----------------------------------------------------------------------------
bool ZeroBlockDetector::is_zero_avx2(const byte* p, std::size_t n) noexcept {
#if defined(_MSC_VER)
    if (!p || n == 0) return true;

    const auto* u8 = reinterpret_cast<const std::uint8_t*>(p);

    // Process 128 bytes per iteration.
    constexpr std::size_t kStride = 128;
    while (n >= kStride) {
        __m256i a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(u8));
        __m256i b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(u8 + 32));
        __m256i c = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(u8 + 64));
        __m256i d = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(u8 + 96));
        __m256i ab = _mm256_or_si256(a, b);
        __m256i cd = _mm256_or_si256(c, d);
        __m256i acc = _mm256_or_si256(ab, cd);
        if (!_mm256_testz_si256(acc, acc)) return false;
        u8 += kStride;
        n  -= kStride;
    }

    // 32-byte chunks
    while (n >= 32) {
        __m256i a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(u8));
        if (!_mm256_testz_si256(a, a)) return false;
        u8 += 32;
        n  -= 32;
    }

    return is_zero_scalar(reinterpret_cast<const byte*>(u8), n);
#else
    return is_zero_scalar(p, n);
#endif
}

// -----------------------------------------------------------------------------
//  Dispatcher
// -----------------------------------------------------------------------------
bool ZeroBlockDetector::is_zero(ByteView buf) noexcept {
    const byte*       p = buf.data();
    const std::size_t n = buf.size();

    static const bool s_use_avx2 = cpu_features().avx2;
    if (s_use_avx2) {
        return is_zero_avx2(p, n);
    }
    return is_zero_scalar(p, n);
}

} // namespace DataRecovery
