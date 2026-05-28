// =============================================================================
//  DataRecovery/recovery/BlockTracker.cpp
// =============================================================================
#include "DataRecovery/recovery/BlockTracker.h"

#include <algorithm>

namespace DataRecovery {

// -----------------------------------------------------------------------------
//  Construction
// -----------------------------------------------------------------------------
BlockTracker::BlockTracker(std::uint64_t total_blocks) noexcept
    : total_(total_blocks) {}

// -----------------------------------------------------------------------------
//  mark_used
// -----------------------------------------------------------------------------
void BlockTracker::mark_used(std::uint64_t block) {
    if (block >= total_) return;
    std::unique_lock<std::shared_mutex> lk(mutex_);
    mark_used_locked(block, block + 1);
}

void BlockTracker::mark_used(std::uint64_t start, std::uint64_t end) {
    if (start >= end) return;
    std::unique_lock<std::shared_mutex> lk(mutex_);
    mark_used_locked(start, end);
}

void BlockTracker::mark_used_locked(std::uint64_t s, std::uint64_t e) {
    if (s >= e) return;
    if (s >= total_) return;
    if (e > total_)  e = total_;

    std::uint64_t new_start = s;
    std::uint64_t new_end   = e;
    std::uint64_t removed   = 0;

    // Check the interval immediately before for overlap/adjacency.
    auto it = used_.lower_bound(new_start);
    if (it != used_.begin()) {
        auto pv = std::prev(it);
        if (pv->second >= new_start) {
            new_start = pv->first;
            new_end   = std::max(new_end, pv->second);
            removed  += (pv->second - pv->first);
            used_.erase(pv);
            it = used_.lower_bound(new_start);
        }
    }

    // Absorb every interval that starts within [new_start, new_end].
    while (it != used_.end() && it->first <= new_end) {
        new_end = std::max(new_end, it->second);
        removed += (it->second - it->first);
        it = used_.erase(it);
    }

    used_.emplace(new_start, new_end);

    const std::uint64_t added = new_end - new_start;
    // added is always >= removed because we only union; the difference is
    // the genuinely new bytes contributed by this insertion.
    used_count_ += (added - removed);
    if (used_count_ > total_) used_count_ = total_;
}

// -----------------------------------------------------------------------------
//  Lookup
// -----------------------------------------------------------------------------
bool BlockTracker::is_used(std::uint64_t block) const {
    std::shared_lock<std::shared_mutex> lk(mutex_);
    if (block >= total_) return true;     // beyond device counts as "do not scan"
    auto it = used_.upper_bound(block);
    if (it == used_.begin()) return false;
    auto pv = std::prev(it);
    return pv->second > block;
}

bool BlockTracker::is_range_fully_used(std::uint64_t start, std::uint64_t end) const {
    if (start >= end) return true;
    std::shared_lock<std::shared_mutex> lk(mutex_);
    auto it = used_.upper_bound(start);
    if (it == used_.begin()) return false;
    auto pv = std::prev(it);
    return pv->first <= start && pv->second >= end;
}

// -----------------------------------------------------------------------------
//  Counts
// -----------------------------------------------------------------------------
std::uint64_t BlockTracker::used_blocks() const {
    std::shared_lock<std::shared_mutex> lk(mutex_);
    return used_count_;
}

std::uint64_t BlockTracker::unused_blocks() const {
    std::shared_lock<std::shared_mutex> lk(mutex_);
    return (total_ > used_count_) ? (total_ - used_count_) : 0;
}

std::size_t BlockTracker::used_interval_count() const {
    std::shared_lock<std::shared_mutex> lk(mutex_);
    return used_.size();
}

// -----------------------------------------------------------------------------
//  Range queries
// -----------------------------------------------------------------------------
std::vector<BlockRange> BlockTracker::unused_ranges() const {
    std::shared_lock<std::shared_mutex> lk(mutex_);
    std::vector<BlockRange> out;
    out.reserve(used_.size() + 1);

    std::uint64_t cursor = 0;
    for (const auto& kv : used_) {
        if (cursor < kv.first) {
            out.push_back({cursor, kv.first});
        }
        cursor = kv.second;
    }
    if (cursor < total_) {
        out.push_back({cursor, total_});
    }
    return out;
}

std::vector<BlockRange> BlockTracker::used_ranges() const {
    std::shared_lock<std::shared_mutex> lk(mutex_);
    std::vector<BlockRange> out;
    out.reserve(used_.size());
    for (const auto& kv : used_) {
        out.push_back({kv.first, kv.second});
    }
    return out;
}

std::optional<BlockRange>
BlockTracker::unused_range_at_or_after(std::uint64_t block) const {
    std::shared_lock<std::shared_mutex> lk(mutex_);
    if (block >= total_) return std::nullopt;

    std::uint64_t start_unused = block;

    // If `block` is currently inside a used interval, jump past its end.
    auto it = used_.upper_bound(block);  // first interval with start > block
    if (it != used_.begin()) {
        auto pv = std::prev(it);
        if (pv->second > block) {
            start_unused = pv->second;
        }
    }
    if (start_unused >= total_) return std::nullopt;

    const std::uint64_t end_unused =
        (it == used_.end()) ? total_ : it->first;

    if (start_unused >= end_unused) return std::nullopt;
    return BlockRange{start_unused, end_unused};
}

std::optional<BlockRange>
BlockTracker::unused_range_ending_at_or_before(std::uint64_t block) const {
    std::shared_lock<std::shared_mutex> lk(mutex_);
    if (block == 0) return std::nullopt;

    // The unused range we want ends at min(block, prev_used.start) or at the
    // end of the previous unused gap. Walk the map descending from `block`.
    auto it = used_.lower_bound(block);   // first interval with start >= block
    if (it == used_.begin()) {
        // No used interval below `block` - everything below is unused.
        return BlockRange{0, std::min(block, total_)};
    }

    auto pv = std::prev(it);
    if (pv->second >= block) {
        // `block` sits inside a used interval. The unused range "below" it is
        // the gap below `pv`.
        if (pv == used_.begin()) {
            if (pv->first == 0) return std::nullopt;
            return BlockRange{0, pv->first};
        }
        auto pv2 = std::prev(pv);
        if (pv->first <= pv2->second) return std::nullopt;
        return BlockRange{pv2->second, pv->first};
    }

    // pv->second < block: the gap [pv->second, block) is unused.
    return BlockRange{pv->second, std::min(block, total_)};
}

// -----------------------------------------------------------------------------
//  clear
// -----------------------------------------------------------------------------
void BlockTracker::clear() noexcept {
    std::unique_lock<std::shared_mutex> lk(mutex_);
    used_.clear();
    used_count_ = 0;
}

// -----------------------------------------------------------------------------
//  Snapshot persistence
// -----------------------------------------------------------------------------
namespace {

void write_u32_le(std::ostream& os, std::uint32_t v) {
    char b[4];
    b[0] = static_cast<char>( v        & 0xFF);
    b[1] = static_cast<char>((v >>  8) & 0xFF);
    b[2] = static_cast<char>((v >> 16) & 0xFF);
    b[3] = static_cast<char>((v >> 24) & 0xFF);
    os.write(b, 4);
}

void write_u64_le(std::ostream& os, std::uint64_t v) {
    char b[8];
    for (int i = 0; i < 8; ++i) b[i] = static_cast<char>((v >> (8 * i)) & 0xFF);
    os.write(b, 8);
}

bool read_u32_le(std::istream& is, std::uint32_t& out) {
    char b[4];
    if (!is.read(b, 4)) return false;
    out =  static_cast<std::uint32_t>(static_cast<unsigned char>(b[0]))        |
          (static_cast<std::uint32_t>(static_cast<unsigned char>(b[1])) <<  8) |
          (static_cast<std::uint32_t>(static_cast<unsigned char>(b[2])) << 16) |
          (static_cast<std::uint32_t>(static_cast<unsigned char>(b[3])) << 24);
    return true;
}

bool read_u64_le(std::istream& is, std::uint64_t& out) {
    char b[8];
    if (!is.read(b, 8)) return false;
    out = 0;
    for (int i = 0; i < 8; ++i) {
        out |= static_cast<std::uint64_t>(static_cast<unsigned char>(b[i])) << (8 * i);
    }
    return true;
}

} // namespace
} // namespace DataRecovery

#include <fstream>
namespace DataRecovery {

Status BlockTracker::save_snapshot(const std::filesystem::path& path) const {
    std::shared_lock<std::shared_mutex> lk(mutex_);
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return Status::IoOpenFailed;

    f.write("DRBT", 4);
    write_u32_le(f, kSnapshotVersion);
    write_u64_le(f, total_);
    write_u64_le(f, static_cast<std::uint64_t>(used_.size()));
    for (const auto& kv : used_) {
        write_u64_le(f, kv.first);
        write_u64_le(f, kv.second);
    }
    f.write("TBRD", 4);
    if (!f.good()) return Status::IoReadFailed;     // closest existing code
    return Status::Ok;
}

Status BlockTracker::load_snapshot(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return Status::IoOpenFailed;

    char head[4];
    if (!f.read(head, 4) || std::string(head, 4) != "DRBT") return Status::InvalidArgument;

    std::uint32_t ver = 0;
    if (!read_u32_le(f, ver)) return Status::IoReadFailed;
    if (ver != kSnapshotVersion) return Status::Unsupported;

    std::uint64_t total_in = 0, count_in = 0;
    if (!read_u64_le(f, total_in)) return Status::IoReadFailed;
    if (!read_u64_le(f, count_in)) return Status::IoReadFailed;

    std::map<std::uint64_t, std::uint64_t> incoming;
    std::uint64_t used_sum = 0;
    for (std::uint64_t i = 0; i < count_in; ++i) {
        std::uint64_t s = 0, e = 0;
        if (!read_u64_le(f, s) || !read_u64_le(f, e)) return Status::IoReadFailed;
        if (s >= e) return Status::InvalidArgument;
        if (e > total_in) return Status::InvalidArgument;
        incoming.emplace(s, e);
        used_sum += (e - s);
    }
    char tail[4];
    if (!f.read(tail, 4) || std::string(tail, 4) != "TBRD") return Status::InvalidArgument;

    std::unique_lock<std::shared_mutex> lk(mutex_);
    total_      = total_in;
    used_       = std::move(incoming);
    used_count_ = used_sum;
    return Status::Ok;
}

} // namespace DataRecovery
