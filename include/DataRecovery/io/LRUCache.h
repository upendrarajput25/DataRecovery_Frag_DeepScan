// =============================================================================
//  DataRecovery/io/LRUCache.h
//
//  Header-only generic LRU cache, byte-capped (not entry-capped). Designed
//  primarily for caching disk blocks: key = block_id, value = vector<byte>
//  of block_size bytes.
//
//  Thread-safety: a single std::mutex guards both the map and the LRU list.
//  Readers and writers are serialised, which is sufficient for Phase 2;
//  Phase 3+ may upgrade to a sharded design if profiling demands it.
//
//  Eviction: O(1) amortised. The least-recently-used entry is evicted until
//  the total bytes in the cache fall below the configured capacity.
//
//  Loader: a user-supplied callback fills the cache on miss. The loader is
//  invoked outside the cache mutex to avoid serialising disk I/O.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace DataRecovery {

template <class Key, class Value>
class LRUCache {
public:
    using key_type   = Key;
    using value_type = Value;

    // The loader returns true on success and fills `out` (whose size is the
    // logical "cost" of the entry in bytes for capacity accounting).
    using Loader = std::function<bool(const Key&, Value& out)>;

    // Cost function: returns the byte cost of a value. Default: value.size()
    // for sequence containers (works for std::vector<byte>, std::string, ...).
    using Coster = std::function<std::size_t(const Value&)>;

    explicit LRUCache(std::size_t capacity_bytes,
                      Coster      coster = default_coster()) noexcept
        : capacity_(capacity_bytes), bytes_(0), coster_(std::move(coster)) {}

    LRUCache(const LRUCache&)            = delete;
    LRUCache& operator=(const LRUCache&) = delete;

    // Lookup. Returns true and copies into `out` on hit (touches LRU).
    bool get(const Key& k, Value& out) {
        std::lock_guard<std::mutex> lk(mutex_);
        return get_locked(k, out);
    }

    // Insert/replace. Cost is computed via coster_. May evict.
    void put(const Key& k, Value v) {
        std::lock_guard<std::mutex> lk(mutex_);
        put_locked(k, std::move(v));
    }

    // Get-or-load. On miss the loader runs **without** holding the mutex,
    // so multiple loaders may execute concurrently for the same key under
    // contention; the last writer wins. This is fine for a content-addressed
    // block cache (where a given block_id always maps to the same bytes).
    bool get_or_load(const Key& k, Value& out, const Loader& loader) {
        if (get(k, out)) return true;
        if (!loader(k, out)) return false;
        // Insert a copy under the lock; `out` keeps the data for the caller.
        Value copy = out;
        put(k, std::move(copy));
        return true;
    }

    void clear() {
        std::lock_guard<std::mutex> lk(mutex_);
        list_.clear();
        map_.clear();
        bytes_ = 0;
    }

    // -------------------------------------------------------------------
    //  Pinning - prevents an entry from being evicted while pinned. Pin
    //  counts nest (pin twice => unpin twice). Use scoped_pin() for RAII.
    // -------------------------------------------------------------------
    bool pin(const Key& k) {
        std::lock_guard<std::mutex> lk(mutex_);
        const auto it = map_.find(k);
        if (it == map_.end()) return false;
        ++it->second->pin_count;
        return true;
    }

    bool unpin(const Key& k) {
        std::lock_guard<std::mutex> lk(mutex_);
        const auto it = map_.find(k);
        if (it == map_.end()) return false;
        if (it->second->pin_count > 0) --it->second->pin_count;
        // If unpinning brought capacity over budget, evict now.
        evict_to_capacity_locked();
        return true;
    }

    std::size_t pin_count(const Key& k) const {
        std::lock_guard<std::mutex> lk(mutex_);
        const auto it = map_.find(k);
        return (it == map_.end()) ? 0 : it->second->pin_count;
    }

    std::size_t pinned_entries() const {
        std::lock_guard<std::mutex> lk(mutex_);
        std::size_t n = 0;
        for (const auto& e : list_) {
            if (e.pin_count > 0) ++n;
        }
        return n;
    }

    // RAII pin: holds a pin while the guard is alive. Returns a guard whose
    // valid() flag indicates whether the underlying key was actually present.
    class ScopedPin {
    public:
        ScopedPin() noexcept = default;
        ScopedPin(LRUCache* owner, Key k) noexcept
            : owner_(owner), key_(std::move(k)),
              valid_(owner ? owner->pin(key_) : false) {}
        ~ScopedPin() { release(); }

        ScopedPin(const ScopedPin&)            = delete;
        ScopedPin& operator=(const ScopedPin&) = delete;
        ScopedPin(ScopedPin&& o) noexcept
            : owner_(o.owner_), key_(std::move(o.key_)), valid_(o.valid_) {
            o.owner_ = nullptr;
            o.valid_ = false;
        }
        ScopedPin& operator=(ScopedPin&& o) noexcept {
            if (this != &o) {
                release();
                owner_   = o.owner_;
                key_     = std::move(o.key_);
                valid_   = o.valid_;
                o.owner_ = nullptr;
                o.valid_ = false;
            }
            return *this;
        }

        [[nodiscard]] bool valid() const noexcept { return valid_; }
        explicit operator bool() const noexcept { return valid_; }

        void release() noexcept {
            if (owner_ && valid_) {
                owner_->unpin(key_);
            }
            owner_ = nullptr;
            valid_ = false;
        }

    private:
        LRUCache* owner_{nullptr};
        Key       key_{};
        bool      valid_{false};
    };

    [[nodiscard]] ScopedPin scoped_pin(const Key& k) {
        return ScopedPin(this, k);
    }

    // Diagnostics
    std::size_t capacity_bytes() const noexcept { return capacity_; }
    std::size_t size_bytes()     const noexcept {
        std::lock_guard<std::mutex> lk(mutex_);
        return bytes_;
    }
    std::size_t entry_count()    const noexcept {
        std::lock_guard<std::mutex> lk(mutex_);
        return map_.size();
    }
    std::uint64_t hits()   const noexcept { return hits_.load(); }
    std::uint64_t misses() const noexcept { return misses_.load(); }
    void reset_stats() noexcept {
        hits_.store(0);
        misses_.store(0);
    }

    void set_capacity(std::size_t bytes) {
        std::lock_guard<std::mutex> lk(mutex_);
        capacity_ = bytes;
        evict_to_capacity_locked();
    }

private:
    struct Entry {
        Key         key;
        Value       value;
        std::size_t cost{0};
        std::size_t pin_count{0};   // > 0 means "do not evict while in use"
    };
    using ListIt = typename std::list<Entry>::iterator;

    static Coster default_coster() {
        return [](const Value& v) -> std::size_t {
            // Works for vector<byte>, vector<T>, string, string_view, ...
            // For exotic types, callers can supply a custom coster.
            return static_cast<std::size_t>(v.size());
        };
    }

    bool get_locked(const Key& k, Value& out) {
        const auto it = map_.find(k);
        if (it == map_.end()) {
            misses_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        // Move to front (most recently used).
        list_.splice(list_.begin(), list_, it->second);
        out = it->second->value;
        hits_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void put_locked(const Key& k, Value v) {
        const std::size_t cost = coster_(v);

        const auto it = map_.find(k);
        if (it != map_.end()) {
            bytes_ -= it->second->cost;
            it->second->value = std::move(v);
            it->second->cost  = cost;
            bytes_ += cost;
            list_.splice(list_.begin(), list_, it->second);
        } else {
            list_.push_front(Entry{k, std::move(v), cost});
            map_.emplace(k, list_.begin());
            bytes_ += cost;
        }
        evict_to_capacity_locked();
    }

    void evict_to_capacity_locked() {
        while (bytes_ > capacity_) {
            // Walk reverse (LRU end) and pick the first unpinned entry.
            auto rit = list_.rbegin();
            for (; rit != list_.rend(); ++rit) {
                if (rit->pin_count == 0) break;
            }
            if (rit == list_.rend()) break;     // every remaining entry is pinned
            // Convert reverse iterator to a forward iterator for erase().
            auto victim = std::prev(rit.base());
            bytes_ -= victim->cost;
            map_.erase(victim->key);
            list_.erase(victim);
        }
    }

    mutable std::mutex                                  mutex_;
    std::list<Entry>                                    list_;
    std::unordered_map<Key, ListIt>                     map_;
    std::size_t                                         capacity_;
    std::size_t                                         bytes_;
    Coster                                              coster_;
    std::atomic<std::uint64_t>                          hits_{0};
    std::atomic<std::uint64_t>                          misses_{0};
};

// -----------------------------------------------------------------------------
//  Specialisation typedef for the most common case: caching disk blocks.
// -----------------------------------------------------------------------------
using BlockBuffer    = std::vector<byte>;
using BlockLruCache  = LRUCache<std::uint64_t, BlockBuffer>;

} // namespace DataRecovery
