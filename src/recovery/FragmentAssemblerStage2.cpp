// =============================================================================
//  DataRecovery/recovery/FragmentAssemblerStage2.cpp
// =============================================================================
#include "DataRecovery/recovery/FragmentAssemblerStage2.h"
#include "DataRecovery/recovery/ZeroBlockDetector.h"
#include "DataRecovery/utils/Logger.h"
#include "DataRecovery/utils/ThreadPool.h"

#include <algorithm>
#include <cstring>
#include <future>
#include <memory>

namespace DataRecovery {

// -----------------------------------------------------------------------------
//  Per-thread sector-aligned scratch (RAII)
// -----------------------------------------------------------------------------
namespace {

struct ThreadScratch {
    void*       p     = nullptr;
    std::size_t bytes = 0;

    void ensure(std::size_t need, std::size_t alignment) {
        if (p && bytes >= need) return;
        if (p) DiskReader::aligned_free(p);
        p = DiskReader::aligned_alloc(need, alignment);
        bytes = p ? need : 0;
    }
    ~ThreadScratch() {
        if (p) DiskReader::aligned_free(p);
    }
};

// One MAYBE candidate stashed during a per-file scan.
struct StashEntry {
    std::uint64_t block = 0;
    BlockBuffer   data;
};

struct Stash {
    std::vector<StashEntry> entries;
    std::size_t             capacity = 64;

    void add(std::uint64_t block, BlockBuffer&& data) {
        if (capacity == 0) return;
        if (entries.size() >= capacity) {
            entries.erase(entries.begin());     // FIFO eviction
        }
        entries.push_back({block, std::move(data)});
    }
};

} // namespace

// -----------------------------------------------------------------------------
//  ctor / dtor
// -----------------------------------------------------------------------------
FragmentAssemblerStage2::FragmentAssemblerStage2(DiskReader&          disk,
                                                 BlockLruCache&       cache,
                                                 BlockTracker&        tracker,
                                                 FragmentedFilesList& frag_list,
                                                 PluginManager&       pm,
                                                 OutputWriter&        output,
                                                 ProgressReporter&    progress,
                                                 Config               cfg)
    : disk_(disk), cache_(cache), tracker_(tracker), frag_list_(frag_list),
      pm_(pm), output_(output), progress_(progress), cfg_(cfg) {}

FragmentAssemblerStage2::~FragmentAssemblerStage2() = default;

// -----------------------------------------------------------------------------
//  read_block - thread-safe, cache-backed
// -----------------------------------------------------------------------------
bool FragmentAssemblerStage2::read_block(std::uint64_t block_id, BlockBuffer& out) {
    static thread_local ThreadScratch scratch;
    const std::uint32_t sec = disk_.sector_size() ? disk_.sector_size() : 512u;
    scratch.ensure(cfg_.block_size, std::max<std::size_t>(sec, 64));
    if (!scratch.p) return false;

    auto loader = [this](std::uint64_t id, BlockBuffer& dst) -> bool {
        ThreadScratch& s = []() -> ThreadScratch& {
            static thread_local ThreadScratch ts;
            return ts;
        }();
        const std::uint32_t sec2 = disk_.sector_size() ? disk_.sector_size() : 512u;
        s.ensure(cfg_.block_size, std::max<std::size_t>(sec2, 64));
        if (!s.p) return false;

        const std::uint64_t off = id * static_cast<std::uint64_t>(cfg_.block_size);
        std::size_t got = 0;
        const Status st = disk_.read_at(off,
            ByteSpan(static_cast<byte*>(s.p), cfg_.block_size), got);
        if (st != Status::Ok && st != Status::IoEndOfDevice) return false;
        if (got > cfg_.block_size) got = cfg_.block_size;
        dst.assign(static_cast<const byte*>(s.p),
                   static_cast<const byte*>(s.p) + got);
        if (got < cfg_.block_size) {
            dst.resize(cfg_.block_size, byte{0});
        }
        return true;
    };

    return cache_.get_or_load(block_id, out, loader);
}

// -----------------------------------------------------------------------------
//  build_candidates - upward + downward bands of unused space, interleaved
// -----------------------------------------------------------------------------
std::vector<std::uint64_t>
FragmentAssemblerStage2::build_candidates(std::uint64_t anchor_first_block,
                                          std::uint64_t tail_block_exclusive,
                                          std::uint64_t delta_blocks,
                                          const std::vector<BlockRange>& unused) const {
    const std::uint64_t total =
        disk_.total_size() / static_cast<std::uint64_t>(cfg_.block_size);

    const std::uint64_t up_hi = anchor_first_block;
    const std::uint64_t up_lo = (anchor_first_block > delta_blocks)
                              ? (anchor_first_block - delta_blocks) : 0;

    const std::uint64_t down_lo = tail_block_exclusive;
    const std::uint64_t down_hi = std::min<std::uint64_t>(
        tail_block_exclusive + delta_blocks, total);

    std::vector<std::uint64_t> upward;     // we'll sort descending (nearest first)
    std::vector<std::uint64_t> downward;   // unused is already ascending

    for (const auto& r : unused) {
        if (r.start >= up_hi) break;       // unused ranges are sorted ascending
        if (r.end   <= up_lo) continue;
        const std::uint64_t s = std::max(r.start, up_lo);
        const std::uint64_t e = std::min(r.end,   up_hi);
        for (std::uint64_t b = s; b < e; ++b) upward.push_back(b);
    }

    for (const auto& r : unused) {
        if (r.end   <= down_lo) continue;
        if (r.start >= down_hi) break;
        const std::uint64_t s = std::max(r.start, down_lo);
        const std::uint64_t e = std::min(r.end,   down_hi);
        for (std::uint64_t b = s; b < e; ++b) downward.push_back(b);
    }

    // upward: nearest is the largest block id, so reverse
    std::reverse(upward.begin(), upward.end());

    std::vector<std::uint64_t> out;
    out.reserve(upward.size() + downward.size());
    const std::size_t n = std::max(upward.size(), downward.size());
    for (std::size_t i = 0; i < n; ++i) {
        if (i < upward.size())   out.push_back(upward[i]);
        if (i < downward.size()) out.push_back(downward[i]);
    }
    return out;
}

// -----------------------------------------------------------------------------
//  process_file - one task per FragmentedFile
// -----------------------------------------------------------------------------
void FragmentAssemblerStage2::process_file(FragmentedFile* f) {
    if (!f || !f->parser || !f->context) return;
    if (f->parser->is_complete(*f->context)) {
        // Already complete from Stage 1's seeding (rare).
        const std::uint64_t bytes_extra = 0;
        output_.finalize_complete(f->output_id);
        f->state = FragmentedFile::State::Complete;
        frag_list_.mark_state(f->id, FragmentedFile::State::Complete);
        progress_.promote_partial_to_complete(bytes_extra);
        std::lock_guard<std::mutex> lk(stats_mutex_);
        ++stats_.files_completed;
        ++stats_.files_processed;
        return;
    }

    const std::uint64_t total_blocks =
        disk_.total_size() / static_cast<std::uint64_t>(cfg_.block_size);
    const std::uint64_t max_delta = (cfg_.max_delta_blocks > 0)
        ? cfg_.max_delta_blocks
        : total_blocks + 1;

    Stash stash;
    stash.capacity = cfg_.max_maybe_stash;

    std::uint64_t delta = std::max<std::uint64_t>(cfg_.initial_delta_blocks, 1);
    std::uint64_t reads = 0;
    const std::uint64_t bytes_at_stage2_start = f->bytes_streamed;

    auto try_accept = [&](std::uint64_t cand_block, BlockBuffer&& buf) -> bool {
        // Re-check used: another worker may have just claimed this block.
        if (tracker_.is_used(cand_block)) return false;

        if (ZeroBlockDetector::is_zero(ByteView(buf.data(), buf.size()))) {
            increment_blocks_zero();
            return false;
        }
        increment_blocks_examined();

        const std::uint64_t abs = cand_block * static_cast<std::uint64_t>(cfg_.block_size);
        Validation v = f->parser->validate_fragment(*f->context,
                                                    ByteView(buf.data(), buf.size()),
                                                    abs);
        if (v.status == ValidationStatus::Accept) {
            const std::size_t take = (v.consumed > 0)
                ? std::min<std::size_t>(v.consumed, buf.size())
                : buf.size();
            output_.append(f->output_id, ByteView(buf.data(), take));
            tracker_.mark_used(cand_block);
            f->bytes_streamed += take;
            f->fragments.push_back(AcceptedFragment{
                cand_block, static_cast<std::uint64_t>(take), v.logical_offset});
            increment_stats_accept(take);

            // Stray-completion revoke: if the parser marked complete but
            // the accumulated bytes are well below the expected minimum
            // size set at seed time (e.g. PNG IHDR-derived lower bound),
            // this is almost certainly a stray footer from a different
            // file the proximity search read by accident. Revoke and
            // keep searching for the real footer.
            if (f->parser->is_complete(*f->context)) {
                const std::uint64_t exp = f->context->expected_size();
                if (exp > 0 && f->bytes_streamed < exp) {
                    DATARECOVERY_LOG_INFO("Stage2: revoking stray complete id="
                        << f->id << " bytes=" << f->bytes_streamed
                        << " < expected=" << exp);
                    f->context->reset_completion();
                }
            }
            return true;
        }
        if (v.status == ValidationStatus::Maybe) {
            increment_stats_maybe();
            stash.add(cand_block, std::move(buf));
            return false;
        }
        increment_stats_reject();
        return false;
    };

    auto reconsider_local = [&]() -> bool {
        if (stash.entries.empty()) return false;
        bool any_changed = false;
        bool round_changed = true;
        while (round_changed) {
            round_changed = false;
            auto it = stash.entries.begin();
            while (it != stash.entries.end()) {
                if (tracker_.is_used(it->block)) {
                    it = stash.entries.erase(it);
                    continue;
                }
                const std::uint64_t abs =
                    it->block * static_cast<std::uint64_t>(cfg_.block_size);
                Validation v = f->parser->validate_fragment(*f->context,
                    ByteView(it->data.data(), it->data.size()), abs);
                if (v.status == ValidationStatus::Accept) {
                    const std::size_t take = (v.consumed > 0)
                        ? std::min<std::size_t>(v.consumed, it->data.size())
                        : it->data.size();
                    output_.append(f->output_id, ByteView(it->data.data(), take));
                    tracker_.mark_used(it->block);
                    f->bytes_streamed += take;
                    f->fragments.push_back(AcceptedFragment{
                        it->block, static_cast<std::uint64_t>(take), v.logical_offset});
                    increment_stats_accept(take);
                    it = stash.entries.erase(it);
                    any_changed = true;
                    round_changed = true;
                    if (f->parser->is_complete(*f->context)) return true;
                } else if (v.status == ValidationStatus::Reject) {
                    it = stash.entries.erase(it);
                } else {
                    ++it;
                }
            }
        }
        return any_changed;
    };

    while (!f->parser->is_complete(*f->context)) {
        if (reads >= cfg_.max_reads_per_file) {
            DATARECOVERY_LOG_WARN("Stage2: file id=" << f->id
                << " reached max_reads_per_file=" << cfg_.max_reads_per_file);
            break;
        }

        // Tail block (exclusive end of the contiguous run from Stage 1 plus
        // anything Stage 2 has already accepted; for delta computation we
        // use the file's currently-accepted size).
        const std::uint64_t logical_blocks =
            (f->bytes_streamed + cfg_.block_size - 1) /
            static_cast<std::uint64_t>(cfg_.block_size);
        const std::uint64_t tail_excl = f->first_block + logical_blocks;

        const auto unused = tracker_.unused_ranges();
        const auto cands  = build_candidates(f->first_block, tail_excl, delta, unused);

        bool any_accept_this_round = false;
        for (std::uint64_t cand : cands) {
            if (reads >= cfg_.max_reads_per_file) break;
            ++reads;

            if (tracker_.is_used(cand)) continue;
            BlockBuffer buf;
            if (!read_block(cand, buf)) continue;

            if (try_accept(cand, std::move(buf))) {
                any_accept_this_round = true;
                if (f->parser->is_complete(*f->context)) break;
                reconsider_local();
                if (f->parser->is_complete(*f->context)) break;
                // Restart proximity scan (delta unchanged) so that newly-
                // unused state and updated parser context are re-applied.
                break;
            }
        }

        if (f->parser->is_complete(*f->context)) break;
        if (any_accept_this_round) continue;

        // No accept this round: widen delta or give up.
        if (delta >= max_delta) {
            DATARECOVERY_LOG_INFO("Stage2: file id=" << f->id
                << " exhausted proximity search (delta=" << delta
                << ", max=" << max_delta << ")");
            break;
        }
        const std::uint64_t next_delta = (delta > (max_delta / 2))
            ? max_delta : delta * 2;
        delta = next_delta;
    }

    // -- Last-ditch fragment recovery for fragmented files ----------------
    // If we exhausted proximity-driven ACCEPTs without is_complete, drain
    // the stashed MAYBE candidates in distance-from-header order. Many
    // formats (PNG IDAT zlib streams, JPEG entropy data, MP4 mdat payload)
    // produce MAYBE for body blocks that the strict parser can't structurally
    // verify but that legitimately belong to the file. Without this step,
    // fragmented files would only ever recover their header + tail and
    // miss the body. The drain re-validates each entry first so a stashed
    // block whose IEND/EOF is now relevant (after enough body is in place)
    // can still mark complete cleanly.
    if (!f->parser->is_complete(*f->context) && !stash.entries.empty()) {
        DATARECOVERY_LOG_INFO("Stage2: file id=" << f->id
            << " draining " << stash.entries.size()
            << " stashed MAYBE candidates in distance order");
        std::sort(stash.entries.begin(), stash.entries.end(),
            [first = f->first_block](const StashEntry& a, const StashEntry& b) {
                const std::uint64_t da = (a.block > first) ? a.block - first
                                                            : first - a.block;
                const std::uint64_t db = (b.block > first) ? b.block - first
                                                            : first - b.block;
                return da < db;
            });
        for (auto& entry : stash.entries) {
            if (f->parser->is_complete(*f->context)) break;
            if (tracker_.is_used(entry.block)) continue;

            const std::uint64_t abs =
                entry.block * static_cast<std::uint64_t>(cfg_.block_size);
            Validation v = f->parser->validate_fragment(*f->context,
                ByteView(entry.data.data(), entry.data.size()), abs);
            if (v.status == ValidationStatus::Reject) continue;

            std::size_t take;
            if (v.status == ValidationStatus::Accept) {
                take = (v.consumed > 0)
                    ? std::min<std::size_t>(v.consumed, entry.data.size())
                    : entry.data.size();
            } else {
                // MAYBE: force-accept the whole block as a body fragment.
                take = entry.data.size();
            }
            output_.append(f->output_id,
                ByteView(entry.data.data(), take));
            tracker_.mark_used(entry.block);
            f->bytes_streamed += take;
            f->fragments.push_back(AcceptedFragment{
                entry.block, static_cast<std::uint64_t>(take), v.logical_offset});
            increment_stats_accept(take);
        }
        stash.entries.clear();
    }

    // Finalise
    if (f->parser->is_complete(*f->context)) {
        output_.finalize_complete(f->output_id);
        f->state = FragmentedFile::State::Complete;
        frag_list_.mark_state(f->id, FragmentedFile::State::Complete);
        const std::uint64_t extra = f->bytes_streamed - bytes_at_stage2_start;
        progress_.promote_partial_to_complete(extra);
        DATARECOVERY_LOG_INFO("Stage2: completed id=" << f->id
            << " type=" << f->type_id
            << " total_bytes=" << f->bytes_streamed
            << " stage2_bytes=" << extra
            << " fragments=" << f->fragments.size());
        std::lock_guard<std::mutex> lk(stats_mutex_);
        ++stats_.files_completed;
        ++stats_.files_processed;
        stats_.bytes_recovered += extra;
    } else {
        output_.finalize_partial(f->output_id);
        f->state = FragmentedFile::State::OverwrittenPartial;
        frag_list_.mark_state(f->id, FragmentedFile::State::OverwrittenPartial);
        DATARECOVERY_LOG_INFO("Stage2: gave up id=" << f->id
            << " type=" << f->type_id
            << " bytes=" << f->bytes_streamed
            << " fragments=" << f->fragments.size());
        std::lock_guard<std::mutex> lk(stats_mutex_);
        ++stats_.files_partial;
        ++stats_.files_processed;
    }
}

// -----------------------------------------------------------------------------
//  run - kick off the ThreadPool
// -----------------------------------------------------------------------------
Status FragmentAssemblerStage2::run() {
    auto in_progress = frag_list_.snapshot(FragmentedFile::State::InProgress);

    progress_.set_phase(ProgressInfo::Phase::Stage2);
    progress_.set_status("Stage 2: assembling " +
        std::to_string(in_progress.size()) + " fragmented files");

    if (in_progress.empty()) {
        DATARECOVERY_LOG_INFO("Stage2: no fragmented files to assemble");
        return Status::Ok;
    }

    DATARECOVERY_LOG_INFO("Stage2: starting "
        << in_progress.size() << " files, "
        << "workers=" << (cfg_.worker_count == 0
            ? std::thread::hardware_concurrency()
            : cfg_.worker_count));

    ThreadPool pool(cfg_.worker_count);
    std::vector<std::future<void>> futures;
    futures.reserve(in_progress.size());
    for (FragmentedFile* f : in_progress) {
        futures.emplace_back(pool.submit([this, f] { process_file(f); }));
    }
    for (auto& fut : futures) {
        try { fut.get(); }
        catch (const std::exception& e) {
            DATARECOVERY_LOG_ERROR("Stage2: worker threw: " << e.what());
        } catch (...) {
            DATARECOVERY_LOG_ERROR("Stage2: worker threw unknown exception");
        }
    }
    pool.shutdown();

    DATARECOVERY_LOG_INFO("Stage2: done. processed=" << stats_.files_processed
        << " completed=" << stats_.files_completed
        << " partial="   << stats_.files_partial
        << " bytes="     << stats_.bytes_recovered
        << " accepted="  << stats_.fragments_accepted
        << " maybe="     << stats_.fragments_maybe
        << " rejected="  << stats_.fragments_rejected);
    return Status::Ok;
}

// -----------------------------------------------------------------------------
//  Stats helpers (locked)
// -----------------------------------------------------------------------------
void FragmentAssemblerStage2::increment_stats_accept(std::uint64_t bytes) {
    std::lock_guard<std::mutex> lk(stats_mutex_);
    ++stats_.fragments_accepted;
    stats_.bytes_recovered += bytes;
}
void FragmentAssemblerStage2::increment_stats_maybe() {
    std::lock_guard<std::mutex> lk(stats_mutex_);
    ++stats_.fragments_maybe;
}
void FragmentAssemblerStage2::increment_stats_reject() {
    std::lock_guard<std::mutex> lk(stats_mutex_);
    ++stats_.fragments_rejected;
}
void FragmentAssemblerStage2::increment_blocks_examined() {
    std::lock_guard<std::mutex> lk(stats_mutex_);
    ++stats_.blocks_examined;
}
void FragmentAssemblerStage2::increment_blocks_zero() {
    std::lock_guard<std::mutex> lk(stats_mutex_);
    ++stats_.blocks_zero_skipped;
}

// `reconsider_stash` is implemented as a local lambda inside process_file; the
// member function is not used directly. Keep a stub here for completeness so
// future phases can hook into it without touching process_file's structure.
bool FragmentAssemblerStage2::reconsider_stash(FragmentedFile* /*f*/) {
    return false;
}

} // namespace DataRecovery
