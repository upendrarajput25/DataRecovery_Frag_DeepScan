// =============================================================================
//  tests/test_main.cpp
//
//  Self-contained Phase 6 unit tests. No external framework: a tiny
//  REGISTER/TEST_ASSERT macro pair runs every registered case and reports
//  pass/fail. Returns non-zero exit code on any failure so CI can wire it up.
// =============================================================================
#include "DataRecovery/io/LRUCache.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/plugin/SignatureScanner.h"
#include "DataRecovery/recovery/BlockTracker.h"
#include "DataRecovery/recovery/ZeroBlockDetector.h"
#include "DataRecovery/utils/CpuId.h"
#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// -----------------------------------------------------------------------------
//  Mini framework
// -----------------------------------------------------------------------------
struct Test {
    std::string             name;
    std::function<void()>   fn;
};

static std::vector<Test>& registry() {
    static std::vector<Test> r;
    return r;
}

struct AutoReg {
    AutoReg(const char* n, std::function<void()> f) {
        registry().push_back({n, std::move(f)});
    }
};

#define DR_TEST(name)                                                          \
    static void test_##name();                                                 \
    static AutoReg _reg_##name(#name, test_##name);                            \
    static void test_##name()

#define DR_REQUIRE(cond)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::ostringstream oss;                                            \
            oss << __FILE__ << ":" << __LINE__ << " DR_REQUIRE(" #cond ")";    \
            throw std::runtime_error(oss.str());                               \
        }                                                                      \
    } while (0)

#define DR_REQUIRE_EQ(a, b)                                                    \
    do {                                                                       \
        const auto _va = (a); const auto _vb = (b);                            \
        if (!(_va == _vb)) {                                                   \
            std::ostringstream oss;                                            \
            oss << __FILE__ << ":" << __LINE__                                 \
                << " " #a " == " #b "  (lhs=" << _va << " rhs=" << _vb << ")"; \
            throw std::runtime_error(oss.str());                               \
        }                                                                      \
    } while (0)

// -----------------------------------------------------------------------------
//  CpuId
// -----------------------------------------------------------------------------
DR_TEST(cpu_features_lookup) {
    using namespace DataRecovery;
    const auto& f = cpu_features();
    // We don't assert which features are present (varies by CPU), only that
    // the call returns and the cached struct survives a second lookup.
    const auto& f2 = cpu_features();
    DR_REQUIRE(&f == &f2);
}

// -----------------------------------------------------------------------------
//  ZeroBlockDetector
// -----------------------------------------------------------------------------
DR_TEST(zero_block_all_zero) {
    using namespace DataRecovery;
    std::vector<byte> buf(8192, byte{0});
    DR_REQUIRE(ZeroBlockDetector::is_zero(ByteView(buf.data(), buf.size())));
    DR_REQUIRE(ZeroBlockDetector::is_zero_scalar(buf.data(), buf.size()));
    DR_REQUIRE(ZeroBlockDetector::is_zero_avx2(buf.data(), buf.size()));
}

DR_TEST(zero_block_one_nonzero) {
    using namespace DataRecovery;
    std::vector<byte> buf(8192, byte{0});
    buf[5000] = byte{0x42};
    DR_REQUIRE(!ZeroBlockDetector::is_zero(ByteView(buf.data(), buf.size())));
    DR_REQUIRE(!ZeroBlockDetector::is_zero_scalar(buf.data(), buf.size()));
    DR_REQUIRE(!ZeroBlockDetector::is_zero_avx2(buf.data(), buf.size()));
}

DR_TEST(zero_block_small_buffers) {
    using namespace DataRecovery;
    for (std::size_t n : {0u, 1u, 7u, 31u, 33u, 127u, 129u}) {
        std::vector<byte> z(n, byte{0});
        DR_REQUIRE(ZeroBlockDetector::is_zero(ByteView(z.data(), n)));
        if (n > 0) {
            std::vector<byte> nz(n, byte{0});
            nz[n / 2] = byte{1};
            DR_REQUIRE(!ZeroBlockDetector::is_zero(ByteView(nz.data(), n)));
        }
    }
}

// -----------------------------------------------------------------------------
//  BlockTracker
// -----------------------------------------------------------------------------
DR_TEST(block_tracker_basic) {
    using namespace DataRecovery;
    BlockTracker bt(1000);
    DR_REQUIRE_EQ(bt.total_blocks(), 1000ull);
    DR_REQUIRE_EQ(bt.used_blocks(),  0ull);
    DR_REQUIRE(!bt.is_used(500));
    bt.mark_used(500);
    DR_REQUIRE(bt.is_used(500));
    DR_REQUIRE_EQ(bt.used_blocks(), 1ull);
    DR_REQUIRE_EQ(bt.unused_blocks(), 999ull);
}

DR_TEST(block_tracker_merging) {
    using namespace DataRecovery;
    BlockTracker bt(1000);
    bt.mark_used(10, 20);
    bt.mark_used(30, 40);
    DR_REQUIRE_EQ(bt.used_interval_count(), 2u);
    bt.mark_used(20, 30);             // bridges them
    DR_REQUIRE_EQ(bt.used_interval_count(), 1u);
    DR_REQUIRE_EQ(bt.used_blocks(), 30ull);
    bt.mark_used(15, 35);             // overlap — should still be 1 interval
    DR_REQUIRE_EQ(bt.used_interval_count(), 1u);
    DR_REQUIRE_EQ(bt.used_blocks(), 30ull);
}

DR_TEST(block_tracker_unused_ranges_sorted) {
    using namespace DataRecovery;
    BlockTracker bt(1000);
    bt.mark_used(100, 200);
    bt.mark_used(500, 600);
    bt.mark_used(800, 900);
    auto unused = bt.unused_ranges();
    DR_REQUIRE_EQ(unused.size(), 4u);
    DR_REQUIRE_EQ(unused[0].start, 0ull);    DR_REQUIRE_EQ(unused[0].end, 100ull);
    DR_REQUIRE_EQ(unused[1].start, 200ull);  DR_REQUIRE_EQ(unused[1].end, 500ull);
    DR_REQUIRE_EQ(unused[2].start, 600ull);  DR_REQUIRE_EQ(unused[2].end, 800ull);
    DR_REQUIRE_EQ(unused[3].start, 900ull);  DR_REQUIRE_EQ(unused[3].end, 1000ull);
    // Ascending order is the contract Stage 2 relies on.
    for (std::size_t i = 1; i < unused.size(); ++i) {
        DR_REQUIRE(unused[i - 1].end <= unused[i].start);
    }
}

DR_TEST(block_tracker_neighbour_queries) {
    using namespace DataRecovery;
    BlockTracker bt(1000);
    bt.mark_used(100, 200);
    bt.mark_used(500, 600);
    {
        auto r = bt.unused_range_at_or_after(50);
        DR_REQUIRE(r.has_value());
        DR_REQUIRE_EQ(r->start, 50ull);  DR_REQUIRE_EQ(r->end, 100ull);
    }
    {
        auto r = bt.unused_range_at_or_after(150);   // mid-used
        DR_REQUIRE(r.has_value());
        DR_REQUIRE_EQ(r->start, 200ull); DR_REQUIRE_EQ(r->end, 500ull);
    }
    {
        auto r = bt.unused_range_ending_at_or_before(500);
        DR_REQUIRE(r.has_value());
        DR_REQUIRE_EQ(r->start, 200ull); DR_REQUIRE_EQ(r->end, 500ull);
    }
}

DR_TEST(block_tracker_snapshot_round_trip) {
    using namespace DataRecovery;
    const auto path = std::filesystem::temp_directory_path() / "dr_test_bt.bin";
    std::error_code ec; std::filesystem::remove(path, ec);

    BlockTracker a(10000);
    a.mark_used(0, 100);
    a.mark_used(500, 1000);
    a.mark_used(5000, 5050);
    DR_REQUIRE(a.save_snapshot(path) == Status::Ok);

    BlockTracker b(0);
    DR_REQUIRE(b.load_snapshot(path) == Status::Ok);
    DR_REQUIRE_EQ(b.total_blocks(),    10000ull);
    DR_REQUIRE_EQ(b.used_blocks(),     a.used_blocks());
    DR_REQUIRE_EQ(b.used_interval_count(), a.used_interval_count());
    DR_REQUIRE(b.is_used(50));
    DR_REQUIRE(b.is_used(700));
    DR_REQUIRE(!b.is_used(200));

    std::filesystem::remove(path, ec);
}

// -----------------------------------------------------------------------------
//  LRUCache
// -----------------------------------------------------------------------------
DR_TEST(lru_basic_get_put) {
    using namespace DataRecovery;
    LRUCache<int, std::vector<byte>> c(1024);
    std::vector<byte> v(100, byte{0xAB});
    c.put(1, v);
    std::vector<byte> got;
    DR_REQUIRE(c.get(1, got));
    DR_REQUIRE_EQ(got.size(), 100u);
    DR_REQUIRE(static_cast<unsigned char>(got[0]) == 0xAB);
}

DR_TEST(lru_eviction_on_capacity) {
    using namespace DataRecovery;
    LRUCache<int, std::vector<byte>> c(300);
    c.put(1, std::vector<byte>(100));
    c.put(2, std::vector<byte>(100));
    c.put(3, std::vector<byte>(100));
    DR_REQUIRE_EQ(c.entry_count(), 3u);
    c.put(4, std::vector<byte>(100));      // forces eviction of LRU (key 1)
    DR_REQUIRE_EQ(c.entry_count(), 3u);
    std::vector<byte> got;
    DR_REQUIRE(!c.get(1, got));            // evicted
    DR_REQUIRE(c.get(4, got));
}

DR_TEST(lru_pinning_protects_from_eviction) {
    using namespace DataRecovery;
    LRUCache<int, std::vector<byte>> c(300);
    c.put(1, std::vector<byte>(100));
    c.put(2, std::vector<byte>(100));
    c.put(3, std::vector<byte>(100));
    DR_REQUIRE(c.pin(1));                 // pin the LRU
    c.put(4, std::vector<byte>(100));     // would normally evict 1
    std::vector<byte> got;
    DR_REQUIRE(c.get(1, got));            // still there
    DR_REQUIRE(!c.get(2, got));           // 2 evicted instead
    DR_REQUIRE(c.unpin(1));
}

DR_TEST(lru_scoped_pin_raii) {
    using namespace DataRecovery;
    LRUCache<int, std::vector<byte>> c(200);
    c.put(1, std::vector<byte>(100));
    c.put(2, std::vector<byte>(100));
    {
        auto guard = c.scoped_pin(1);
        DR_REQUIRE(guard.valid());
        DR_REQUIRE_EQ(c.pin_count(1), 1u);
    }
    DR_REQUIRE_EQ(c.pin_count(1), 0u);
}

// -----------------------------------------------------------------------------
//  SignatureScanner
// -----------------------------------------------------------------------------
DR_TEST(signature_find_first) {
    using namespace DataRecovery;
    const std::string h = "hello world, the cat sat on the mat";
    const std::string n = "cat";
    ByteView H(reinterpret_cast<const byte*>(h.data()), h.size());
    ByteView N(reinterpret_cast<const byte*>(n.data()), n.size());
    auto pos = SignatureScanner::find_first(H, N);
    DR_REQUIRE(pos.has_value());
    DR_REQUIRE_EQ(*pos, h.find("cat"));
}

DR_TEST(signature_find_first_at_start_and_end) {
    using namespace DataRecovery;
    const std::string h = "needle...needle";
    const std::string n = "needle";
    ByteView H(reinterpret_cast<const byte*>(h.data()), h.size());
    ByteView N(reinterpret_cast<const byte*>(n.data()), n.size());
    auto pos = SignatureScanner::find_first(H, N);
    DR_REQUIRE(pos.has_value());
    DR_REQUIRE_EQ(*pos, 0u);
    auto last = SignatureScanner::find_last(H, N);
    DR_REQUIRE(last.has_value());
    DR_REQUIRE_EQ(*last, 9u);
}

DR_TEST(signature_find_all_non_overlapping) {
    using namespace DataRecovery;
    const std::string h = "aaaa";
    const std::string n = "aa";
    ByteView H(reinterpret_cast<const byte*>(h.data()), h.size());
    ByteView N(reinterpret_cast<const byte*>(n.data()), n.size());
    auto all = SignatureScanner::find_all(H, N);
    DR_REQUIRE_EQ(all.size(), 2u);
    DR_REQUIRE_EQ(all[0], 0u);
    DR_REQUIRE_EQ(all[1], 2u);
}

DR_TEST(signature_find_first_avx2_and_scalar_agree) {
    using namespace DataRecovery;
    // 256 KB random-ish haystack with the needle at known offsets.
    std::vector<byte> h(256 * 1024);
    for (std::size_t i = 0; i < h.size(); ++i) {
        h[i] = static_cast<byte>(static_cast<unsigned char>(i * 7 + 13));
    }
    const std::string nstr = "FoundIt!";
    std::memcpy(h.data() + 100000, nstr.data(), nstr.size());
    ByteView H(h.data(), h.size());
    ByteView N(reinterpret_cast<const byte*>(nstr.data()), nstr.size());

    auto a = SignatureScanner::find_first_scalar_bmh(H, N);
    auto b = SignatureScanner::find_first_avx2(H, N);
    DR_REQUIRE(a.has_value() && b.has_value());
    DR_REQUIRE_EQ(*a, 100000u);
    DR_REQUIRE_EQ(*b, 100000u);
}

DR_TEST(signature_find_first_masked) {
    using namespace DataRecovery;
    // 0xFF Fx where (x & E0) == E0 — MPEG frame sync.
    std::vector<byte> hay = {byte{0x00}, byte{0xFF}, byte{0xFB},
                             byte{0x90}, byte{0x00}};
    std::vector<byte> needle = {byte{0xFF}, byte{0xE0}};
    std::vector<byte> mask   = {byte{0xFF}, byte{0xE0}};
    auto pos = SignatureScanner::find_first_masked(
        ByteView(hay.data(), hay.size()),
        ByteView(needle.data(), needle.size()),
        ByteView(mask.data(),   mask.size()));
    DR_REQUIRE(pos.has_value());
    DR_REQUIRE_EQ(*pos, 1u);
}

// -----------------------------------------------------------------------------
//  Plugin registry
// -----------------------------------------------------------------------------
DR_TEST(plugin_registry_has_25) {
    using namespace DataRecovery;
    auto& pm = PluginManager::instance();
    // The build links DataRecovery_plugins_static with /WHOLEARCHIVE so all
    // 25 static initialisers should have run by now.
    DR_REQUIRE(pm.size() >= 25);

    static const char* kRequired[] = {
        "pdf","docx","xlsx","pptx","csv",
        "jpg","png","gif","webp","svg",
        "mp4","mov","avi","mp3","wav",
        "html","css","js","json","py",
        "zip","rar","exe","iso","msi",
    };
    for (const char* t : kRequired) {
        auto* p = pm.plugin_by_type(t);
        if (!p) {
            std::ostringstream oss;
            oss << "missing plugin: " << t;
            throw std::runtime_error(oss.str());
        }
    }
}

DR_TEST(plugin_pdf_carver_detects_header) {
    using namespace DataRecovery;
    auto& pm = PluginManager::instance();
    auto* p = pm.plugin_by_type("pdf");
    DR_REQUIRE(p != nullptr);
    auto carver = p->make_carver();
    DR_REQUIRE(carver != nullptr);

    const char* pdf = "%PDF-1.4\n...";
    ByteView buf(reinterpret_cast<const byte*>(pdf), 12);
    auto r = carver->detect(buf, 0);
    DR_REQUIRE(r.hit);
    DR_REQUIRE(r.confidence > 0.5);
}

DR_TEST(plugin_png_carver_detects_magic) {
    using namespace DataRecovery;
    auto& pm = PluginManager::instance();
    auto* p = pm.plugin_by_type("png");
    DR_REQUIRE(p != nullptr);
    auto carver = p->make_carver();
    const unsigned char png[] = {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,
                                  'I','H','D','R'};
    auto r = carver->detect(ByteView(reinterpret_cast<const byte*>(png), sizeof(png)), 0);
    DR_REQUIRE(r.hit);
}

DR_TEST(plugin_mp4_carver_detects_ftyp_at_4) {
    using namespace DataRecovery;
    auto& pm = PluginManager::instance();
    auto* p = pm.plugin_by_type("mp4");
    DR_REQUIRE(p != nullptr);
    auto carver = p->make_carver();
    // Synthesize a minimal ftyp box of 32 bytes.
    const unsigned char box[32] = {
        0,0,0,32,'f','t','y','p','i','s','o','m', 0,0,0,1,
        'i','s','o','m','m','p','4','1', 0,0,0,0, 0,0,0,0
    };
    auto r = carver->detect(ByteView(reinterpret_cast<const byte*>(box), sizeof(box)), 0);
    DR_REQUIRE(r.hit);
}

DR_TEST(plugin_zip_carver_detects_lfh) {
    using namespace DataRecovery;
    auto& pm = PluginManager::instance();
    auto* p = pm.plugin_by_type("zip");
    DR_REQUIRE(p != nullptr);
    auto carver = p->make_carver();
    // PK\x03\x04 + minimal LFH (zeros for simplicity).
    std::vector<unsigned char> lfh(64, 0);
    lfh[0] = 'P'; lfh[1] = 'K'; lfh[2] = 0x03; lfh[3] = 0x04;
    auto r = carver->detect(ByteView(reinterpret_cast<const byte*>(lfh.data()), lfh.size()), 0);
    DR_REQUIRE(r.hit);
}

// -----------------------------------------------------------------------------
//  main
// -----------------------------------------------------------------------------
int main() {
    int passed = 0, failed = 0;
    std::cout << "DataRecovery unit tests: " << registry().size() << " cases\n";
    for (const auto& t : registry()) {
        std::cout << "  [TEST] " << t.name << " ... " << std::flush;
        try {
            t.fn();
            std::cout << "OK\n";
            ++passed;
        } catch (const std::exception& e) {
            std::cout << "FAIL\n          " << e.what() << "\n";
            ++failed;
        } catch (...) {
            std::cout << "FAIL  (unknown exception)\n";
            ++failed;
        }
    }
    std::cout << "\nResults: " << passed << " passed, "
              << failed << " failed, " << registry().size() << " total\n";
    return failed == 0 ? 0 : 1;
}
