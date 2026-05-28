// =============================================================================
//  DataRecovery/plugin/SignatureScanner.h
//
//  General buffer-anywhere pattern search used by Stage 2 footer-style scans
//  and any future code that needs to find a magic anywhere in a block,
//  not just at offset 0.
//
//  - Single-pattern search (find_first / find_all) uses Boyer-Moore-Horspool
//    in the scalar path and AVX2 byte-broadcast + comparison + bit-scan in
//    the SIMD path. Runtime dispatch via cpu_features().avx2.
//  - Multi-pattern search loops over patterns; for the dozen-or-so pattern
//    counts we have, this beats Aho-Corasick setup time.
//
//  Patterns may include a mask (0xFF = must-match, 0x00 = wildcard) so
//  Signature with a mask can be searched directly.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/Common.h"
#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace DataRecovery {

class SignatureScanner {
public:
    // Returns the byte offset within `haystack` where `needle` first occurs,
    // or nullopt if not found. Scalar BMH for unmasked, byte-by-byte for
    // masked. Uses AVX2 broadcast on hot path when needle is non-empty and
    // unmasked.
    static std::optional<std::size_t>
    find_first(ByteView haystack, ByteView needle) noexcept;

    // Same as find_first but with a mask. mask must be empty (= unmasked) or
    // the same length as needle. mask byte 0xFF means "must match exactly",
    // mask byte 0x00 means "wildcard".
    static std::optional<std::size_t>
    find_first_masked(ByteView haystack, ByteView needle, ByteView mask) noexcept;

    // All non-overlapping matches. Useful for counting (e.g. "how many SOI
    // markers are in this block"). max_results clamps the output for
    // pathological inputs.
    static std::vector<std::size_t>
    find_all(ByteView haystack, ByteView needle,
             std::size_t max_results = 1024) noexcept;

    // Returns the byte offset of the LAST occurrence (handy for footer
    // searches — most carvers want the latest %%EOF / EOCD / IEND).
    static std::optional<std::size_t>
    find_last(ByteView haystack, ByteView needle) noexcept;

    // Multi-pattern: returns the first hit across the whole signature set.
    // Useful inside parsers that need to know whether a fragment contains
    // any of several end-markers.
    struct MultiHit {
        std::size_t        position = 0;
        std::size_t        sig_index = 0;
    };
    static std::optional<MultiHit>
    find_first_of(ByteView haystack,
                  const std::vector<Signature>& signatures) noexcept;

    // SIMD/scalar codepaths exposed for tests.
    static std::optional<std::size_t>
    find_first_avx2(ByteView haystack, ByteView needle) noexcept;
    static std::optional<std::size_t>
    find_first_scalar_bmh(ByteView haystack, ByteView needle) noexcept;
};

} // namespace DataRecovery
