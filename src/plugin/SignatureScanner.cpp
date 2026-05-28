// =============================================================================
//  DataRecovery/plugin/SignatureScanner.cpp
// =============================================================================
#include "DataRecovery/plugin/SignatureScanner.h"
#include "DataRecovery/utils/CpuId.h"

#include <array>
#include <cstring>

#if defined(_MSC_VER)
  #include <immintrin.h>
  #include <intrin.h>
#endif

namespace DataRecovery {

// -----------------------------------------------------------------------------
//  Scalar Boyer-Moore-Horspool
// -----------------------------------------------------------------------------
std::optional<std::size_t>
SignatureScanner::find_first_scalar_bmh(ByteView haystack, ByteView needle) noexcept {
    const std::size_t n = haystack.size();
    const std::size_t m = needle.size();
    if (m == 0)        return std::size_t{0};
    if (m > n)         return std::nullopt;

    if (m == 1) {
        const auto target = static_cast<unsigned char>(needle[0]);
        for (std::size_t i = 0; i < n; ++i) {
            if (static_cast<unsigned char>(haystack[i]) == target) return i;
        }
        return std::nullopt;
    }

    // Bad-character shift table.
    std::array<std::size_t, 256> shift;
    shift.fill(m);
    for (std::size_t i = 0; i + 1 < m; ++i) {
        shift[static_cast<unsigned char>(needle[i])] = m - 1 - i;
    }

    std::size_t i = 0;
    while (i + m <= n) {
        const auto last_h = static_cast<unsigned char>(haystack[i + m - 1]);
        const auto last_n = static_cast<unsigned char>(needle[m - 1]);
        if (last_h == last_n
            && std::memcmp(haystack.data() + i, needle.data(), m - 1) == 0) {
            return i;
        }
        i += shift[last_h];
    }
    return std::nullopt;
}

// -----------------------------------------------------------------------------
//  AVX2 byte-broadcast search.
//
//  Strategy: broadcast first byte of needle into a YMM register, scan 32
//  bytes of haystack at a time with _mm256_cmpeq_epi8, build a movemask
//  bitmask of equal positions, and verify each candidate with memcmp on
//  the remaining bytes.
// -----------------------------------------------------------------------------
std::optional<std::size_t>
SignatureScanner::find_first_avx2(ByteView haystack, ByteView needle) noexcept {
#if defined(_MSC_VER)
    const std::size_t n = haystack.size();
    const std::size_t m = needle.size();
    if (m == 0)  return std::size_t{0};
    if (m > n)   return std::nullopt;
    if (m == 1)  return find_first_scalar_bmh(haystack, needle);

    const auto* hp = reinterpret_cast<const std::uint8_t*>(haystack.data());
    const auto* np = reinterpret_cast<const std::uint8_t*>(needle.data());

    const __m256i first = _mm256_set1_epi8(static_cast<char>(np[0]));
    std::size_t i = 0;

    // Need m bytes available beyond i for the trailing memcmp.
    while (i + 32 + (m - 1) <= n) {
        const __m256i blk = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(hp + i));
        const __m256i eq  = _mm256_cmpeq_epi8(blk, first);
        unsigned int mask = static_cast<unsigned int>(_mm256_movemask_epi8(eq));
        while (mask) {
            unsigned long bit = 0;
            _BitScanForward(&bit, mask);
            const std::size_t pos = i + static_cast<std::size_t>(bit);
            if (std::memcmp(hp + pos, np, m) == 0) return pos;
            mask &= (mask - 1);   // clear lowest set bit
        }
        i += 32;
    }
    // Tail handled by the scalar path.
    if (i >= n) return std::nullopt;
    auto r = find_first_scalar_bmh(
        ByteView(haystack.data() + i, n - i), needle);
    if (r) return *r + i;
    return std::nullopt;
#else
    return find_first_scalar_bmh(haystack, needle);
#endif
}

// -----------------------------------------------------------------------------
//  find_first dispatcher
// -----------------------------------------------------------------------------
std::optional<std::size_t>
SignatureScanner::find_first(ByteView haystack, ByteView needle) noexcept {
    static const bool s_avx2 = cpu_features().avx2;
    if (s_avx2) return find_first_avx2(haystack, needle);
    return find_first_scalar_bmh(haystack, needle);
}

// -----------------------------------------------------------------------------
//  Masked search (no SIMD - small wins not worth the complexity here)
// -----------------------------------------------------------------------------
std::optional<std::size_t>
SignatureScanner::find_first_masked(ByteView haystack, ByteView needle, ByteView mask) noexcept {
    if (mask.empty()) return find_first(haystack, needle);
    const std::size_t n = haystack.size();
    const std::size_t m = needle.size();
    if (m == 0)              return std::size_t{0};
    if (m > n)               return std::nullopt;
    if (mask.size() != m)    return std::nullopt;

    for (std::size_t i = 0; i + m <= n; ++i) {
        bool ok = true;
        for (std::size_t k = 0; k < m; ++k) {
            const auto h = static_cast<unsigned char>(haystack[i + k]);
            const auto p = static_cast<unsigned char>(needle[k]);
            const auto u = static_cast<unsigned char>(mask[k]);
            if ((h & u) != (p & u)) { ok = false; break; }
        }
        if (ok) return i;
    }
    return std::nullopt;
}

// -----------------------------------------------------------------------------
//  find_all
// -----------------------------------------------------------------------------
std::vector<std::size_t>
SignatureScanner::find_all(ByteView haystack, ByteView needle, std::size_t max_results) noexcept {
    std::vector<std::size_t> out;
    if (needle.empty() || max_results == 0) return out;
    out.reserve(16);

    std::size_t cursor = 0;
    while (cursor < haystack.size() && out.size() < max_results) {
        const ByteView sub(haystack.data() + cursor, haystack.size() - cursor);
        const auto r = find_first(sub, needle);
        if (!r) break;
        const std::size_t abs = cursor + *r;
        out.push_back(abs);
        cursor = abs + needle.size();   // non-overlapping
    }
    return out;
}

// -----------------------------------------------------------------------------
//  find_last
// -----------------------------------------------------------------------------
std::optional<std::size_t>
SignatureScanner::find_last(ByteView haystack, ByteView needle) noexcept {
    if (needle.empty())                    return haystack.size();
    if (needle.size() > haystack.size())   return std::nullopt;

    // Naive backwards scan; good enough for footer searches.
    const std::size_t m = needle.size();
    const std::size_t n = haystack.size();
    for (std::size_t i = n - m; ; --i) {
        if (std::memcmp(haystack.data() + i, needle.data(), m) == 0) return i;
        if (i == 0) break;
    }
    return std::nullopt;
}

// -----------------------------------------------------------------------------
//  Multi-pattern: first hit across signature set
// -----------------------------------------------------------------------------
std::optional<SignatureScanner::MultiHit>
SignatureScanner::find_first_of(ByteView haystack,
                                const std::vector<Signature>& signatures) noexcept {
    std::optional<MultiHit> best;
    for (std::size_t i = 0; i < signatures.size(); ++i) {
        const auto& sig = signatures[i];
        if (sig.pattern.empty()) continue;
        std::optional<std::size_t> pos;
        if (sig.mask.empty()) {
            pos = find_first(haystack,
                ByteView(sig.pattern.data(), sig.pattern.size()));
        } else {
            pos = find_first_masked(haystack,
                ByteView(sig.pattern.data(), sig.pattern.size()),
                ByteView(sig.mask.data(),    sig.mask.size()));
        }
        if (!pos) continue;
        if (!best || *pos < best->position) {
            best = MultiHit{*pos, i};
        }
    }
    return best;
}

} // namespace DataRecovery
