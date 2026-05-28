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
//  Algorithm
//  ---------
//   1) Sample N evenly-spaced regions of the device (default 8 x 1 MiB).
//   2) Walk each sample at the sector-size stride. At every offset:
//        a) Cheap test: does any plugin's header signature match here?
//        b) STRICT confirmation:
//             - the matching plugin must have at least one >= 4-byte
//               header anchor (filters JSON "{"/"[" 1-byte signatures,
//               EXE "MZ" 2-byte, ID3 3-byte etc. that match random data
//               far too often to be reliable cluster markers);
//             - the plugin's actual carver must return hit=true with
//               confidence >= 0.85.
//   3) For every confirmed hit at absolute offset X, increment
//      scores[c] for every candidate cluster size c that divides X.
//   4) Pick the LARGEST candidate whose score is >= 0.95 * max(score).
//      Reasoning: on a volume whose true cluster size is C, every
//      genuine file header sits at a multiple of C. Such offsets are
//      simultaneously multiples of every divisor of C, so scores tie at
//      max for every divisor of C. Picking the largest divisor in the
//      tie-zone yields C itself. Spurious matches (which the strict
//      filter already nearly eliminates) tend to land off-cluster, so
//      C still wins.
// =============================================================================
#include "DataRecovery/io/BlockSizeDetector.h"
#include "DataRecovery/utils/Logger.h"

#include <algorithm>
#include <array>
#include <cstring>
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

    // ---------- sample geometry ----------
    std::size_t   sample_count    = std::max<std::size_t>(opt.sample_count, 1);
    std::uint64_t bytes_per_sample = std::max<std::uint64_t>(opt.bytes_per_sample, sec);
    bytes_per_sample = round_up(bytes_per_sample, sec);
    while (sample_count * bytes_per_sample > opt.max_total_bytes && bytes_per_sample > sec) {
        bytes_per_sample = round_up(bytes_per_sample / 2, sec);
        if (bytes_per_sample == 0) bytes_per_sample = sec;
    }
    if (bytes_per_sample > g.total_size_bytes) {
        bytes_per_sample = round_down(g.total_size_bytes, sec);
        sample_count     = 1;
    }

    DATARECOVERY_LOG_INFO("BlockSizeDetector: device=" << g.total_size_bytes
        << " sector=" << sec
        << " samples=" << sample_count
        << " bytes/sample=" << bytes_per_sample);

    AlignedBuf buf(static_cast<std::size_t>(bytes_per_sample), sec);
    if (!buf.p) {
        r.block_size           = std::max<std::uint32_t>(sec, 4096u);
        r.fell_back_to_default = true;
        return r;
    }

    // ---------- evenly-spaced sample offsets ----------
    std::vector<std::uint64_t> sample_offsets;
    sample_offsets.reserve(sample_count);
    if (sample_count == 1) {
        sample_offsets.push_back(0);
    } else {
        const std::uint64_t span = g.total_size_bytes - bytes_per_sample;
        for (std::size_t i = 0; i < sample_count; ++i) {
            const std::uint64_t off = round_down(
                (span * i) / (sample_count - 1), sec);
            sample_offsets.push_back(off);
        }
    }

    // ---------- scoring ----------
    std::array<std::uint64_t, kCandidates.size()> scores{};
    std::uint64_t total_hits = 0;
    std::uint64_t bytes_done = 0;

    // Diagnostic: keep a few representative confirmed-hit offsets for the
    // log so users can audit the decision later.
    std::vector<std::uint64_t> sample_hit_offsets;
    sample_hit_offsets.reserve(64);

    for (std::uint64_t base_off : sample_offsets) {
        // Early termination: stop once we have plenty of evidence.
        if (total_hits >= opt.target_hit_count) break;

        std::size_t got = 0;
        const Status st = disk.read_at(base_off,
            ByteSpan(static_cast<byte*>(buf.p),
                     static_cast<std::size_t>(bytes_per_sample)), got);
        if (st != Status::Ok && st != Status::IoEndOfDevice) continue;
        if (got == 0) continue;
        bytes_done += got;

        const auto* base = static_cast<const byte*>(buf.p);
        const std::size_t read_bytes = got;

        for (std::uint64_t local = 0; local + 64 <= read_bytes; local += sec) {
            ByteView view(base + local,
                          static_cast<std::size_t>(read_bytes - local));
            const auto matches = pm.plugins_for_signature(view);
            if (matches.empty()) continue;

            // STRICT confirmation: at least one matching plugin must have a
            // >= 4-byte header anchor AND its carver must say hit && conf >= 0.85.
            bool confirmed = false;
            for (auto* plugin : matches) {
                if (!has_strong_anchor(*plugin)) continue;
                auto cr = plugin->make_carver();
                if (!cr) continue;
                const auto dr = cr->detect(view, base_off + local);
                if (dr.hit && dr.confidence >= 0.85) {
                    confirmed = true;
                    break;
                }
            }
            if (!confirmed) continue;

            ++total_hits;
            const std::uint64_t abs_off = base_off + local;
            if (sample_hit_offsets.size() < 64) {
                sample_hit_offsets.push_back(abs_off);
            }

            for (std::size_t i = 0; i < kCandidates.size(); ++i) {
                const std::uint32_t cand = kCandidates[i];
                if (cand < sec) continue;
                if ((abs_off % cand) == 0) ++scores[i];
            }
        }
    }

    r.bytes_sampled = bytes_done;
    r.header_hits   = total_hits;

    if (total_hits == 0) {
        r.block_size           = std::max<std::uint32_t>(sec, 4096u);
        r.fell_back_to_default = true;
        DATARECOVERY_LOG_INFO("BlockSizeDetector: no strong-anchor hits; "
            "defaulting to " << r.block_size);
        return r;
    }

    // ---------- adaptive threshold ----------
    // With few hits, a single false-positive (e.g. JPG SOI inside an EXIF
    // thumbnail or a PDF embedded as an attachment) shifts ratios a lot.
    // Be lenient when the sample is small; tighten as evidence grows.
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

    std::uint32_t best_size  = std::max<std::uint32_t>(sec, 4096u);
    std::uint64_t best_score = 0;
    for (std::size_t i = 0; i < kCandidates.size(); ++i) {
        const std::uint32_t cand = kCandidates[i];
        if (cand < sec) continue;
        if (static_cast<double>(scores[i]) >= threshold) {
            best_size  = cand;          // ascending order in kCandidates,
            best_score = scores[i];     // so the last hit wins (largest)
        }
    }

    r.block_size = best_size;
    r.confidence = static_cast<double>(best_score) / static_cast<double>(total_hits);

    // Log the score breakdown - lets users (and us) audit borderline cases.
    std::ostringstream score_breakdown;
    for (std::size_t i = 0; i < kCandidates.size(); ++i) {
        if (kCandidates[i] < sec) continue;
        score_breakdown << " " << kCandidates[i] << "=" << scores[i];
    }
    DATARECOVERY_LOG_INFO("BlockSizeDetector: chose block_size="
        << r.block_size
        << " hits=" << total_hits
        << " threshold=" << thr_factor
        << " conf=" << r.confidence
        << " scores:" << score_breakdown.str());

    if (!sample_hit_offsets.empty()) {
        std::ostringstream offsets_str;
        for (std::size_t i = 0; i < sample_hit_offsets.size(); ++i) {
            if (i > 0) offsets_str << ",";
            offsets_str << "0x" << std::hex << sample_hit_offsets[i];
        }
        DATARECOVERY_LOG_DEBUG("BlockSizeDetector: sample confirmed-hit offsets ["
            << offsets_str.str() << "]");
    }

    return r;
}

} // namespace DataRecovery
