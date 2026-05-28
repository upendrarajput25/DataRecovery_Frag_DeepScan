// =============================================================================
//  DataRecovery/recovery/BlockTracker.h
//
//  Single source of truth for "USED" vs. "UNUSED" disk blocks. Backed by a
//  sorted interval set (std::map<start, end-exclusive>) rather than a flat
//  bitmap, because used regions on real-world drives tend to coalesce - a
//  zero-block sweep alone collapses huge null swaths into one interval.
//
//  All operations are thread-safe (shared_mutex). Reads share, writes are
//  exclusive.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <shared_mutex>
#include <vector>

namespace DataRecovery {

struct BlockRange {
    std::uint64_t start = 0;   // inclusive (in blocks)
    std::uint64_t end   = 0;   // exclusive (in blocks)

    constexpr std::uint64_t length() const noexcept { return end - start; }
    constexpr bool          empty()  const noexcept { return start >= end; }

    constexpr bool operator==(const BlockRange& o) const noexcept {
        return start == o.start && end == o.end;
    }
};

class BlockTracker {
public:
    explicit BlockTracker(std::uint64_t total_blocks) noexcept;

    // Mark block(s) as USED. Overlaps and adjacencies are merged automatically.
    void mark_used(std::uint64_t block);
    void mark_used(std::uint64_t start, std::uint64_t end);
    void mark_used(const BlockRange& r) { mark_used(r.start, r.end); }

    [[nodiscard]] bool is_used(std::uint64_t block) const;
    [[nodiscard]] bool is_range_fully_used(std::uint64_t start, std::uint64_t end) const;

    [[nodiscard]] std::uint64_t total_blocks()  const noexcept { return total_; }
    [[nodiscard]] std::uint64_t used_blocks()   const;
    [[nodiscard]] std::uint64_t unused_blocks() const;

    // Sorted ascending. Stage 2 consumes this directly for proximity search.
    [[nodiscard]] std::vector<BlockRange> unused_ranges() const;
    [[nodiscard]] std::vector<BlockRange> used_ranges()   const;

    // Returns the contiguous unused range containing or beginning at `block`,
    // or nullopt if `block` is at/beyond the end of the device.
    [[nodiscard]] std::optional<BlockRange> unused_range_at_or_after(std::uint64_t block) const;

    // Returns the contiguous unused range that ends at or just before `block`,
    // or nullopt if there is no unused space below `block`.
    [[nodiscard]] std::optional<BlockRange> unused_range_ending_at_or_before(std::uint64_t block) const;

    // Diagnostics: number of disjoint USED intervals currently held.
    [[nodiscard]] std::size_t used_interval_count() const;

    // Wipe and start over (e.g. when restarting a scan).
    void clear() noexcept;

    // -----------------------------------------------------------------
    //  Snapshot persistence
    //
    //  File layout:
    //     [ "DRBT" : 4 ][ version : u32_le ][ total_blocks : u64_le ]
    //     [ interval_count : u64_le ]
    //     interval_count * { [ start : u64_le ][ end : u64_le ] }
    //     [ "TBRD" : 4 ]    -- magic footer for sanity
    // -----------------------------------------------------------------
    Status save_snapshot(const std::filesystem::path& path) const;
    Status load_snapshot(const std::filesystem::path& path);

    static constexpr std::uint32_t kSnapshotVersion = 1;

private:
    void mark_used_locked(std::uint64_t start, std::uint64_t end);

    mutable std::shared_mutex                  mutex_;
    std::map<std::uint64_t, std::uint64_t>     used_;        // start -> end (exclusive)
    std::uint64_t                              total_;
    std::uint64_t                              used_count_{0};
};

} // namespace DataRecovery
