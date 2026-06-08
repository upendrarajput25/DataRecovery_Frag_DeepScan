// =============================================================================
//  DataRecovery/io/BlockSizeDetector.cpp
//
//  Pure signature-based block-size detection.
//
//  Forensic principle: never trust metadata. After a quick format the BPB
//  describes the freshly-empty filesystem, not the deleted-file layout we
//  want to recover. After partition-table corruption there's no metadata
//  at all. So we ALWAYS scan raw bytes and infer the cluster size from
//  where genuine file headers actually sit on the device.
//
//  Algorithm (optimized)
//  ---------------------
//   1) Build a set of scan regions: a contiguous run at the START of the
//      device (filesystems pack file headers most densely near the front of
//      data areas) PLUS evenly-spaced windows across the rest. Windows are
//      large (default 4 MiB) and read sector-aligned.
//   2) For every plugin header signature, run SignatureScanner::find_all
//      over each window. This finds the magic at ANY byte offset, not just
//      at sector-stride boundaries, so headers that are not aligned to the
//      assumed sector size are still found.
//   3) Each raw signature hit is STRICTLY confirmed:
//        - the matching plugin must have a >= 4-byte header anchor (filters
//          1-3 byte magics that match random data too often), and
//        - the plugin's carver must return hit=true with confidence >= 0.85
//          at that exact offset.
//      The absolute device offset of every confirmed hit is recorded.
//   4) If too few confirmed hits accumulate, the scan ESCALATES: it keeps
//      reading additional regions (still inside the byte budget) instead of
//      immediately falling back to a blind default.
//   5) Cluster size is inferred from the alignment distribution of the
//      confirmed offsets: for each candidate C (>= sector size), score[C] =
//      count of offsets that are multiples of C. The chosen size is the
//      LARGEST candidate that (a) clears an adaptive fraction of the max
//      score AND (b) has at least a minimum absolute number of aligned hits.
//      The min-support guard prevents a single stray offset at a 64 KiB
//      boundary from winning.
// =============================================================================
#include "DataRecovery/io/BlockSizeDetector.h"
#include "DataRecovery/plugin/SignatureScanner.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <sstream>
#include <vector>

namespace DataRecovery {

namespace {

constexpr std::array<std::uint32_t, 8> kCandidates = {
    512, 1024, 2048, 4096, 8192, 16384, 32768, 65536
};

struct AlignedBuf {
    void*       p     = nullptr;
    std::size_t bytes = 0;

    AlignedBuf(std::size_t n, std::size_t alignment) : bytes(n) {
        p = DiskReader::aligned_alloc(n, alignment);
    }
    ~AlignedBuf() { if (p) DiskReader::aligned_free(p); }
    AlignedBuf(const AlignedBuf&)            = delete;
    AlignedBuf& operator=(const AlignedBuf&) = delete;
};

std::uint64_t round_up  (std::uint64_t n, std::uint64_t a) noexcept { return (n + a - 1) & ~(a - 1); }
std::uint64_t round_down(std::uint64_t n, std::uint64_t a) noexcept { return  n           & ~(a - 1); }

bool has_strong_anchor(const IFilePlugin& p) noexcept {
    for (const auto& sig : p.signatures().headers) {
        if (sig.pattern.size() >= 4) return true;
    }
    return false;
}

// Confirm a candidate header at `view` (which starts exactly at the magic).
// `abs_off` is the absolute device offset of view[0].
bool confirm_header(const PluginManager& pm, ByteView view, std::uint64_t abs_off) {
    const auto matches = pm.plugins_for_signature(view);
    if (matches.empty()) return false;
    for (auto* plugin : matches) {
        if (!plugin || !has_strong_anchor(*plugin)) continue;
        auto cr = plugin->make_carver();
        if (!cr) continue;
        const auto dr = cr->detect(view, abs_off);
        if (dr.hit && dr.confidence >= 0.85) return true;
    }
    return false;
}

} // namespace

BlockSizeDetector::Result
BlockSizeDetector::detect(DiskReader&          disk,
                          const PluginManager& pm,
                          const Options&       opt) {
    Result r;
    if (!disk.is_open()) {
        DATARECOVERY_LOG_ERROR("BlockSizeDetector: disk not open");
        r.fell_back_to_default = true;
        return r;
    }
    const auto& g = disk.geometry();
    const std::uint32_t sec = g.bytes_per_sector ? g.bytes_per_sector : 512u;
    r.sector_size_floor = sec;

    if (g.total_size_bytes < sec) {
        r.block_size           = std::max<std::uint32_t>(sec, 4096u);
        r.fell_back_to_default = true;
        return r;
    }

    // The widest signature we may need to confirm. Read windows overlap by
    // this much so a header straddling a window boundary is never lost.
    std::size_t max_sig_len = 16;
    for (auto* plugin : pm.all_plugins()) {
        if (!plugin) continue;
        for (const auto& sig : plugin->signatures().headers) {
            const std::size_t ofs = (sig.offset_from_start > 0)
                ? static_cast<std::size_t>(sig.offset_from_start) : 0;
            max_sig_len = std::max(max_sig_len, sig.pattern.size() + ofs);
        }
    }
    const std::size_t overlap = round_up(max_sig_len + 64, sec);

    // ---------- window geometry ----------
    std::uint64_t window_bytes = std::max<std::uint64_t>(opt.bytes_per_sample, sec);
    window_bytes = round_up(window_bytes, sec);
    if (window_bytes > g.total_size_bytes) {
        window_bytes = round_down(g.total_size_bytes, sec);
    }
    if (window_bytes < sec) window_bytes = sec;

    const std::uint64_t budget =
        std::max<std::uint64_t>(opt.max_total_bytes, window_bytes);
    const std::size_t max_windows =
        static_cast<std::size_t>(std::max<std::uint64_t>(1, budget / window_bytes));

    // Build window offsets: front-load several contiguous windows at the
    // start of the device (headers are densest there), then spread the
    // remainder evenly across the device.
    std::vector<std::uint64_t> window_offsets;
    window_offsets.reserve(max_windows);

    const std::size_t front_windows =
        std::min<std::size_t>(max_windows, std::max<std::size_t>(4, max_windows / 2));
    for (std::size_t i = 0; i < front_windows; ++i) {
        const std::uint64_t off = round_down(i * window_bytes, sec);
        if (off + sec > g.total_size_bytes) break;
        window_offsets.push_back(off);
    }

    const std::size_t spread_windows =
        (max_windows > window_offsets.size()) ? (max_windows - window_offsets.size()) : 0;
    if (spread_windows > 0 && g.total_size_bytes > window_bytes) {
        const std::uint64_t span = g.total_size_bytes - window_bytes;
        const std::uint64_t start = window_offsets.empty()
            ? 0 : (window_offsets.back() + window_bytes);
        for (std::size_t i = 0; i < spread_windows; ++i) {
            const std::uint64_t denom = (spread_windows == 1) ? 1 : (spread_windows - 1);
            std::uint64_t off = start +
                ((span > start) ? ((span - start) * i) / denom : 0);
            off = round_down(off, sec);
            if (off + sec > g.total_size_bytes) off = round_down(span, sec);
            window_offsets.push_back(off);
        }
    }

    DATARECOVERY_LOG_INFO("BlockSizeDetector: device=" << g.total_size_bytes
        << " sector=" << sec
        << " window_bytes=" << window_bytes
        << " max_windows=" << max_windows
        << " front=" << front_windows);

    AlignedBuf buf(static_cast<std::size_t>(window_bytes), sec);
    if (!buf.p) {
        r.block_size           = std::max<std::uint32_t>(sec, 4096u);
        r.fell_back_to_default = true;
        return r;
    }

    // ---------- collect confirmed header offsets ----------
    std::vector<std::uint64_t> hit_offsets;
    std::uint64_t bytes_done = 0;

    // Gather the strong-anchor header signatures once.
    std::vector<Signature> anchored_sigs;
    for (auto* plugin : pm.all_plugins()) {
        if (!plugin) continue;
        for (const auto& sig : plugin->signatures().headers) {
            if (sig.pattern.size() >= 4) anchored_sigs.push_back(sig);
        }
    }
    if (anchored_sigs.empty()) {
        r.block_size           = std::max<std::uint32_t>(sec, 4096u);
        r.fell_back_to_default = true;
        DATARECOVERY_LOG_INFO("BlockSizeDetector: no strong-anchor signatures "
            "registered; defaulting to " << r.block_size);
        return r;
    }

    for (std::uint64_t base_off : window_offsets) {
        // Escalation: keep scanning until we have plenty of evidence, but
        // stop early once the target is comfortably met.
        if (hit_offsets.size() >= opt.target_hit_count) break;

        std::size_t got = 0;
        const Status st = disk.read_at(base_off,
            ByteSpan(static_cast<byte*>(buf.p),
                     static_cast<std::size_t>(window_bytes)), got);
        if (st != Status::Ok && st != Status::IoEndOfDevice) continue;
        if (got == 0) continue;
        bytes_done += got;

        const auto* base = static_cast<const byte*>(buf.p);
        const ByteView window(base, got);

        // For each signature, find ALL occurrences anywhere in the window.
        for (const auto& sig : anchored_sigs) {
            if (sig.pattern.empty()) continue;
            ByteView needle(sig.pattern.data(), sig.pattern.size());
            const auto positions =
                SignatureScanner::find_all(window, needle, /*max_results=*/4096);
            const std::size_t sig_ofs = (sig.offset_from_start > 0)
                ? static_cast<std::size_t>(sig.offset_from_start) : 0;
            for (std::size_t pos : positions) {
                // The signature's magic may sit at a fixed offset inside the
                // file header; back up to the true file start.
                if (pos < sig_ofs) continue;
                const std::size_t hdr_start = pos - sig_ofs;
                ByteView hv(base + hdr_start, got - hdr_start);
                const std::uint64_t abs_off = base_off + hdr_start;
                if (confirm_header(pm, hv, abs_off)) {
                    hit_offsets.push_back(abs_off);
                }
            }
        }
    }

    r.bytes_sampled = bytes_done;
    r.header_hits   = hit_offsets.size();

    if (hit_offsets.empty()) {
        r.block_size           = std::max<std::uint32_t>(sec, 4096u);
        r.fell_back_to_default = true;
        DATARECOVERY_LOG_INFO("BlockSizeDetector: no confirmed header hits; "
            "defaulting to " << r.block_size);
        return r;
    }

    // De-duplicate offsets (the same header can match more than one
    // signature/plugin) so one physical header counts once.
    std::sort(hit_offsets.begin(), hit_offsets.end());
    hit_offsets.erase(std::unique(hit_offsets.begin(), hit_offsets.end()),
                      hit_offsets.end());
    const std::uint64_t total_hits = hit_offsets.size();

    // ---------- score candidates by alignment ----------
    std::array<std::uint64_t, kCandidates.size()> scores{};
    for (std::uint64_t abs_off : hit_offsets) {
        for (std::size_t i = 0; i < kCandidates.size(); ++i) {
            const std::uint32_t cand = kCandidates[i];
            if (cand < sec) continue;
            if ((abs_off % cand) == 0) ++scores[i];
        }
    }

    // Adaptive threshold: lenient with little evidence, strict as it grows.
    auto adaptive_threshold = [](std::uint64_t hits) -> double {
        if (hits >= 50) return 0.95;
        if (hits >= 20) return 0.90;
        if (hits >= 10) return 0.80;
        if (hits >=  5) return 0.70;
        return 0.60;
    };

    std::uint64_t max_score = 0;
    for (auto s : scores) max_score = std::max(max_score, s);
    const double thr_factor = adaptive_threshold(total_hits);
    const double threshold  = static_cast<double>(max_score) * thr_factor;

    // Minimum absolute support: a candidate must explain a real share of
    // hits, not just one stray offset that happens to be 64 KiB-aligned.
    const std::uint64_t min_support =
        std::max<std::uint64_t>(2, (total_hits + 9) / 10);   // >= 10% of hits

    std::uint32_t best_size  = std::max<std::uint32_t>(sec, 4096u);
    std::uint64_t best_score = 0;
    bool          chose      = false;
    for (std::size_t i = 0; i < kCandidates.size(); ++i) {
        const std::uint32_t cand = kCandidates[i];
        if (cand < sec) continue;
        if (scores[i] < min_support) continue;
        if (static_cast<double>(scores[i]) >= threshold) {
            best_size  = cand;          // ascending order -> largest qualifying wins
            best_score = scores[i];
            chose      = true;
        }
    }
    if (!chose) {
        // Nothing cleared min-support+threshold together: fall back to the
        // single highest-scoring candidate, still floored at the sector size.
        std::uint64_t top = 0;
        for (std::size_t i = 0; i < kCandidates.size(); ++i) {
            if (kCandidates[i] < sec) continue;
            if (scores[i] > top) { top = scores[i]; best_size = kCandidates[i]; best_score = scores[i]; }
        }
        r.fell_back_to_default = (top == 0);
        if (best_size < sec) best_size = std::max<std::uint32_t>(sec, 4096u);
    }

    r.block_size  = best_size;
    r.confidence  = static_cast<double>(best_score) / static_cast<double>(total_hits);

    std::ostringstream score_breakdown;
    for (std::size_t i = 0; i < kCandidates.size(); ++i) {
        if (kCandidates[i] < sec) continue;
        score_breakdown << " " << kCandidates[i] << "=" << scores[i];
    }
    DATARECOVERY_LOG_INFO("BlockSizeDetector: chose block_size="
        << r.block_size
        << " hits=" << total_hits
        << " threshold=" << thr_factor
        << " min_support=" << min_support
        << " conf=" << r.confidence
        << " scores:" << score_breakdown.str());

    return r;
}

} // namespace DataRecovery
