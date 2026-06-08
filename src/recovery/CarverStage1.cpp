// =============================================================================
//  DataRecovery/recovery/CarverStage1.cpp
// =============================================================================
#include "DataRecovery/recovery/CarverStage1.h"
#include "DataRecovery/recovery/ZeroBlockDetector.h"
#include "DataRecovery/utils/Logger.h"
#include "DataRecovery/utils/ThreadPool.h"

#include <algorithm>
#include <cstring>
#include <future>
#include <thread>

namespace DataRecovery {

// -----------------------------------------------------------------------------
//  Per-thread sector-aligned scratch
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

} // namespace

// -----------------------------------------------------------------------------
//  ctor
// -----------------------------------------------------------------------------
CarverStage1::CarverStage1(DiskReader&          disk,
                           BlockLruCache&       cache,
                           BlockTracker&        tracker,
                           FragmentedFilesList& frag_list,
                           PluginManager&       pm,
                           OutputWriter&        output,
                           ProgressReporter&    progress,
                           Config               cfg)
    : disk_(disk),
      cache_(cache),
      tracker_(tracker),
      frag_list_(frag_list),
      pm_(pm),
      output_(output),
      progress_(progress),
      cfg_(cfg) {}

// -----------------------------------------------------------------------------
//  read_block - cache-backed, thread-local aligned scratch
// -----------------------------------------------------------------------------
bool CarverStage1::read_block(std::uint64_t block_id, BlockBuffer& out) {
    auto loader = [this](std::uint64_t id, BlockBuffer& dst) -> bool {
        static thread_local ThreadScratch scratch;
        const std::uint32_t sec = disk_.sector_size() ? disk_.sector_size() : 512u;
        scratch.ensure(cfg_.block_size, std::max<std::size_t>(sec, 64));
        if (!scratch.p) return false;

        const std::uint64_t off = id * static_cast<std::uint64_t>(cfg_.block_size);
        std::size_t got = 0;
        const Status st = disk_.read_at(off,
                                        ByteSpan(static_cast<byte*>(scratch.p),
                                                 cfg_.block_size),
                                        got);
        if (st != Status::Ok && st != Status::IoEndOfDevice) return false;
        if (got > cfg_.block_size) got = cfg_.block_size;
        dst.assign(static_cast<const byte*>(scratch.p),
                   static_cast<const byte*>(scratch.p) + got);
        if (got < cfg_.block_size) {
            dst.resize(cfg_.block_size, byte{0});
        }
        return true;
    };

    return cache_.get_or_load(block_id, out, loader);
}

// -----------------------------------------------------------------------------
//  run() - sets up partitioning and dispatches workers
// -----------------------------------------------------------------------------
Status CarverStage1::run() {
    if (!disk_.is_open()) {
        DATARECOVERY_LOG_ERROR("CarverStage1::run called with no disk open");
        return Status::IoNotOpen;
    }
    if (cfg_.block_size == 0) return Status::InvalidArgument;

    const std::uint64_t bs    = cfg_.block_size;
    const std::uint64_t total = disk_.total_size() / bs;
    a_blocks_total_.store(total, std::memory_order_relaxed);

    std::size_t threads = cfg_.worker_count;
    if (threads == 0) {
        threads = std::max<std::size_t>(1u, std::thread::hardware_concurrency());
    }
    if (threads == 0) threads = 1;
    if (total == 0)   threads = 1;

    DATARECOVERY_LOG_INFO("Stage1: starting scan, blocks=" << total
        << " block_size=" << bs
        << " workers=" << threads
        << " plugins=" << pm_.size()
        << " zero_elim=" << (cfg_.enable_zero_elimination ? "on" : "off"));

    progress_.set_phase(ProgressInfo::Phase::Stage1);
    progress_.set_status("Stage 1: continuous scan");

    Status overall = Status::Ok;

    if (threads <= 1 || total <= 1) {
        overall = run_span(0, total);
    } else {
        ThreadPool pool(threads);
        const std::uint64_t span = (total + threads - 1) / threads;
        std::vector<std::future<Status>> futures;
        futures.reserve(threads);

        for (std::size_t i = 0; i < threads; ++i) {
            const std::uint64_t start = i * span;
            const std::uint64_t end   = std::min(start + span, total);
            if (start >= end) break;
            futures.emplace_back(pool.submit([this, start, end] {
                return run_span(start, end);
            }));
        }
        for (auto& f : futures) {
            try {
                const Status s = f.get();
                if (s != Status::Ok && overall == Status::Ok) overall = s;
            } catch (const std::exception& e) {
                DATARECOVERY_LOG_ERROR("Stage1 worker threw: " << e.what());
                if (overall == Status::Ok) overall = Status::Unknown;
            } catch (...) {
                DATARECOVERY_LOG_ERROR("Stage1 worker threw unknown exception");
                if (overall == Status::Ok) overall = Status::Unknown;
            }
        }
        pool.shutdown();
    }

    DATARECOVERY_LOG_INFO("Stage1: done. visited="
        << a_blocks_visited_.load(std::memory_order_relaxed)
        << " zero=" << a_blocks_zero_.load(std::memory_order_relaxed)
        << " already_used=" << a_blocks_already_used_skipped_.load(std::memory_order_relaxed)
        << " signatures="   << a_blocks_signature_hit_.load(std::memory_order_relaxed)
        << " continuous="   << a_files_continuous_.load(std::memory_order_relaxed)
        << " fragmented="   << a_files_fragmented_.load(std::memory_order_relaxed)
        << " bytes_continuous=" << a_bytes_recovered_continuous_.load(std::memory_order_relaxed)
        << " bytes_fragmented=" << a_bytes_streamed_fragmented_.load(std::memory_order_relaxed));
    return overall;
}

// -----------------------------------------------------------------------------
//  run_span - iterate one contiguous range of blocks
// -----------------------------------------------------------------------------
Status CarverStage1::run_span(std::uint64_t start_block, std::uint64_t end_block) {
    if (start_block >= end_block) return Status::Ok;

    std::uint64_t prev_used = tracker_.used_blocks();

    for (std::uint64_t b = start_block; b < end_block; ++b) {
        a_blocks_visited_.fetch_add(1, std::memory_order_relaxed);

        if (tracker_.is_used(b)) {
            a_blocks_already_used_skipped_.fetch_add(1, std::memory_order_relaxed);
        } else {
            BlockBuffer block;
            if (!read_block(b, block)) {
                DATARECOVERY_LOG_WARN("Stage1: read failed for block " << b
                    << ", marking USED and continuing");
                tracker_.mark_used(b);
            } else {
                const ByteView view(block.data(), block.size());

                if (cfg_.enable_zero_elimination
                    && ZeroBlockDetector::is_zero(view)) {
                    tracker_.mark_used(b);
                    a_blocks_zero_.fetch_add(1, std::memory_order_relaxed);
                    progress_.on_zero_blocks(1);
                } else {
                    process_signature_hits(b, view);
                }
            }
        }

        // Report progress as the *delta* in tracker.used_blocks() since the
        // last iteration on this thread. The progress reporter aggregates
        // across threads via its own internal mutex.
        const std::uint64_t now_used = tracker_.used_blocks();
        if (now_used > prev_used) {
            progress_.on_blocks_processed(now_used - prev_used);
            prev_used = now_used;
        }
    }
    return Status::Ok;
}

// -----------------------------------------------------------------------------
//  process_signature_hits
// -----------------------------------------------------------------------------
Status CarverStage1::process_signature_hits(std::uint64_t block_id, ByteView block_data) {
    const auto candidates = pm_.plugins_for_signature(block_data);
    if (candidates.empty()) return Status::Ok;

    a_blocks_signature_hit_.fetch_add(1, std::memory_order_relaxed);

    // Probe every candidate's carver; pick the one with the HIGHEST
    // confidence. Fixes the priority issue where two plugins share a
    // header signature (e.g. mp4 / mov both register "ftyp@+4"): we
    // want the higher-confidence one to claim the file, not whichever
    // happened to be registered first.
    IFilePlugin*  best_plugin = nullptr;
    DetectResult  best_dr;
    double        best_conf   = -1.0;

    const std::uint64_t abs_off =
        block_id * static_cast<std::uint64_t>(cfg_.block_size);

    for (IFilePlugin* plugin : candidates) {
        auto carver = plugin->make_carver();
        if (!carver) continue;
        const DetectResult dr = carver->detect(block_data, abs_off);
        if (!dr.hit) continue;
        if (dr.confidence > best_conf) {
            best_conf   = dr.confidence;
            best_dr     = dr;
            best_plugin = plugin;
        }
    }

    if (!best_plugin) return Status::Ok;
    if (tracker_.is_used(block_id)) return Status::Ok;

    DATARECOVERY_LOG_DEBUG("Stage1: header hit type=" << best_plugin->type_id()
        << " block=" << block_id
        << " conf=" << best_conf);

    return try_recover(best_plugin, block_id, best_dr, block_data);
}

// -----------------------------------------------------------------------------
//  try_recover
// -----------------------------------------------------------------------------
Status CarverStage1::try_recover(IFilePlugin*       plugin,
                                 std::uint64_t       header_block,
                                 const DetectResult& dr,
                                 ByteView            header_block_data) {
    auto parser = plugin->make_parser();
    if (!parser) return Status::Unknown;

    auto ctx = parser->make_context();
    if (!ctx) return Status::Unknown;

    const std::uint64_t header_offset =
        header_block * static_cast<std::uint64_t>(cfg_.block_size);

    auto open_r = output_.begin_file(plugin->type_id(),
                                     plugin->default_extension(),
                                     header_offset);
    if (!open_r) {
        DATARECOVERY_LOG_WARN("Stage1: begin_file failed for type="
            << plugin->type_id() << " block=" << header_block);
        return open_r.ec;
    }
    const OutputWriter::FileId out_id = open_r.value;

    Status sst = parser->seed_with_header(*ctx, header_block_data, header_offset);
    if (sst != Status::Ok) {
        DATARECOVERY_LOG_DEBUG("Stage1: parser rejected header for type="
            << plugin->type_id() << " block=" << header_block);
        output_.abort_file(out_id);
        return sst;
    }
    if (output_.append(out_id, header_block_data) != Status::Ok) {
        output_.abort_file(out_id);
        return Status::IoReadFailed;
    }

    std::uint64_t blocks_in_run  = 1;
    std::uint64_t bytes_streamed = header_block_data.size();
    bool          hit_completion = parser->is_complete(*ctx);

    if (hit_completion) {
        tracker_.mark_used(header_block, header_block + blocks_in_run);
        output_.finalize_complete(out_id);
        progress_.on_file_complete(bytes_streamed);
        a_files_continuous_.fetch_add(1, std::memory_order_relaxed);
        a_bytes_recovered_continuous_.fetch_add(bytes_streamed, std::memory_order_relaxed);
        DATARECOVERY_LOG_INFO("Stage1: continuous (header-complete) type="
            << plugin->type_id() << " block=" << header_block
            << " bytes=" << bytes_streamed);
        return Status::Ok;
    }

    const std::uint64_t bs         = cfg_.block_size;
    const std::uint64_t total_blks = disk_.total_size() / bs;
    const std::uint64_t max_blks_run =
        std::max<std::uint64_t>(1, cfg_.max_continuous_bytes / bs);

    BlockBuffer next_block;
    for (std::uint64_t i = 1; i <= max_blks_run; ++i) {
        const std::uint64_t cur = header_block + i;
        if (cur >= total_blks) break;
        if (tracker_.is_used(cur)) break;

        if (!read_block(cur, next_block)) break;

        const ByteView v(next_block.data(), next_block.size());

        // Ask the current plugin's parser FIRST. The parser is the
        // authority on its own format; we don't second-guess an explicit
        // ACCEPT.
        Validation res = parser->validate_fragment(*ctx, v, cur * bs);
        if (res.status == ValidationStatus::Reject) break;

        // On MAYBE, peek at neighbours BEFORE taking the bytes. If another
        // plugin's strong-anchor signature matches this block AND its
        // carver confirms (>= 0.85), this block almost certainly belongs
        // to the next file, not ours.
        if (res.status == ValidationStatus::Maybe) {
            const auto cands = pm_.plugins_for_signature(v);
            bool other_plugin_starts_here = false;
            for (auto* p : cands) {
                if (p == plugin) continue;
                bool has_strong_anchor = false;
                for (const auto& sig : p->signatures().headers) {
                    if (sig.pattern.size() >= 4) { has_strong_anchor = true; break; }
                }
                if (!has_strong_anchor) continue;
                auto cr = p->make_carver();
                if (!cr) continue;
                const auto ndr = cr->detect(v, cur * bs);
                if (ndr.hit && ndr.confidence >= 0.85) {
                    other_plugin_starts_here = true;
                    break;
                }
            }
            if (other_plugin_starts_here) break;
        }

        // ACCEPT or MAYBE that survived the neighbour check: take the bytes.
        const std::size_t take = (res.consumed > 0)
            ? std::min<std::size_t>(res.consumed, v.size())
            : v.size();
        if (output_.append(out_id, ByteView(v.data(), take)) != Status::Ok) break;
        bytes_streamed += take;
        ++blocks_in_run;

        if (res.status == ValidationStatus::Accept && parser->is_complete(*ctx)) {
            hit_completion = true;
            break;
        }
    }

    if (hit_completion) {
        tracker_.mark_used(header_block, header_block + blocks_in_run);
        output_.finalize_complete(out_id);
        progress_.on_file_complete(bytes_streamed);
        a_files_continuous_.fetch_add(1, std::memory_order_relaxed);
        a_bytes_recovered_continuous_.fetch_add(bytes_streamed, std::memory_order_relaxed);
        DATARECOVERY_LOG_INFO("Stage1: continuous type=" << plugin->type_id()
            << " block=" << header_block
            << " blocks=" << blocks_in_run
            << " bytes=" << bytes_streamed);
        return Status::Ok;
    }

    // Terminator-less formats (MP3, CSV, JSON, etc.) have no end-of-file
    // magic. The run already ended naturally - either at a REJECT, or at
    // another plugin's strong-anchor signature (= the next file). For
    // these, treat the natural run end as the file end and finalise
    // complete instead of enrolling as fragmented.
    if (!plugin->has_terminator() && blocks_in_run > 1 && bytes_streamed > 0) {
        tracker_.mark_used(header_block, header_block + blocks_in_run);
        output_.finalize_complete(out_id);
        progress_.on_file_complete(bytes_streamed);
        a_files_continuous_.fetch_add(1, std::memory_order_relaxed);
        a_bytes_recovered_continuous_.fetch_add(bytes_streamed, std::memory_order_relaxed);
        DATARECOVERY_LOG_INFO("Stage1: continuous (no-terminator) type="
            << plugin->type_id()
            << " block=" << header_block
            << " blocks=" << blocks_in_run
            << " bytes=" << bytes_streamed);
        return Status::Ok;
    }

    // ---- Fragmented enrolment ----
    tracker_.mark_used(header_block, header_block + blocks_in_run);

    auto ff = std::make_unique<FragmentedFile>();
    ff->type_id              = std::string(plugin->type_id());
    ff->plugin               = plugin;
    ff->parser               = std::move(parser);
    ff->context              = std::move(ctx);
    ff->first_block          = header_block;
    ff->header_size          = header_block_data.size();
    ff->declared_total_size  = dr.predicted_size;
    ff->subtype              = dr.detected_subtype;
    ff->output_id            = out_id;
    ff->bytes_streamed       = bytes_streamed;
    ff->fragments.push_back(AcceptedFragment{
        header_block, bytes_streamed, /*logical_offset=*/0
    });
    ff->state                = FragmentedFile::State::InProgress;

    const std::uint64_t fid = frag_list_.add(std::move(ff));

    progress_.on_file_partial(bytes_streamed);
    a_files_fragmented_.fetch_add(1, std::memory_order_relaxed);
    a_bytes_streamed_fragmented_.fetch_add(bytes_streamed, std::memory_order_relaxed);

    DATARECOVERY_LOG_INFO("Stage1: fragmented enrol id=" << fid
        << " type=" << plugin->type_id()
        << " header_block=" << header_block
        << " run_blocks=" << blocks_in_run
        << " streamed=" << bytes_streamed);

    return Status::Ok;
}

// -----------------------------------------------------------------------------
//  stats() - snapshot
// -----------------------------------------------------------------------------
CarverStage1::Stats CarverStage1::stats() const noexcept {
    Stats s;
    s.blocks_total                = a_blocks_total_.load(std::memory_order_relaxed);
    s.blocks_visited              = a_blocks_visited_.load(std::memory_order_relaxed);
    s.blocks_zero                 = a_blocks_zero_.load(std::memory_order_relaxed);
    s.blocks_already_used_skipped = a_blocks_already_used_skipped_.load(std::memory_order_relaxed);
    s.blocks_signature_hit        = a_blocks_signature_hit_.load(std::memory_order_relaxed);
    s.files_continuous            = a_files_continuous_.load(std::memory_order_relaxed);
    s.files_fragmented            = a_files_fragmented_.load(std::memory_order_relaxed);
    s.bytes_recovered_continuous  = a_bytes_recovered_continuous_.load(std::memory_order_relaxed);
    s.bytes_streamed_fragmented   = a_bytes_streamed_fragmented_.load(std::memory_order_relaxed);
    return s;
}

} // namespace DataRecovery
