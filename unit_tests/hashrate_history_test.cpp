// Deterministic tests for the historical hashrate (src/hashrate_history.h).
// Run: ctest --test-dir <build-dir> -R hashrate_history --output-on-failure

#include "../src/hashrate_history.h"

#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace xmreg::hashrate_history;

namespace
{

int failures = 0;

void check(bool ok, const std::string& what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok)
        ++failures;
}

bool near(double a, double b, double rel = 1e-12)
{
    return std::fabs(a - b) <= rel * std::max(std::fabs(a), std::fabs(b));
}

ChainPoint pt(uint64_t h, work_t cd, uint64_t ts)
{
    ChainPoint p;
    p.height = h;
    p.cumulative_difficulty = cd;
    p.timestamp = ts;
    return p;
}

// In-memory chain: per-block difficulty and timestamp; cumulative difficulty
// is built like the daemon does (genesis difficulty 1).
struct FakeChain
{
    std::vector<work_t> cd;
    std::vector<uint64_t> ts;
    std::string hash = "tip-a";
    size_t reads = 0;

    void add(work_t difficulty, uint64_t timestamp)
    {
        cd.push_back(cd.empty() ? difficulty : cd.back() + difficulty);
        ts.push_back(timestamp);
    }

    ChainView view()
    {
        ChainView v;
        v.tip = [this](uint64_t& h, std::string& th) {
            if (cd.empty())
                return false;
            h = cd.size() - 1;
            th = hash + ":" + std::to_string(h);
            return true;
        };
        v.point = [this](uint64_t h, ChainPoint& p) {
            if (h >= cd.size())
                return false;
            ++reads;
            p = pt(h, cd[h], ts[h]);
            return true;
        };
        return v;
    }
};

} // namespace

int main()
{
    // --- section math: work / time -------------------------------------
    {
        // 2 blocks of difficulty 970662 in 120 s -> 16177.7 H/s ("16.178 kH/s")
        Section s = section_between(pt(10, 5000, 1000), pt(12, 5000 + 2 * work_t(970662), 1120));
        check(s.valid && near(s.hashrate_hs, 970662.0 / 60.0),
              "970662 per 60 s -> " + xmreg::format_hashrate_hs(s.hashrate_hs));
        check(xmreg::format_hashrate_hs(s.hashrate_hs) == "16.178 kH/s", "formatted 16.178 kH/s");
    }
    {
        // Why not the mean of difficulty/solve_time: two blocks of D, solved in
        // 1 s and 119 s. Work/time = 2D/120; the old mean would be ~0.504 D.
        const double D = 970662.0;
        Section s = section_between(pt(0, 0, 0), pt(2, 2 * work_t(970662), 120));
        const double mean_of_ratios = (D / 1.0 + D / 119.0) / 2.0;
        check(s.valid && near(s.hashrate_hs, 2.0 * D / 120.0), "short + long block: work/time = 2D/120");
        check(mean_of_ratios > 30.0 * s.hashrate_hs, "old mean of ratios would be inflated > 30x");
    }
    {
        // difficulty changes inside a section: 5 blocks of 100, 5 of 1000, 10 s each
        FakeChain c;
        c.add(1, 0);
        uint64_t t = 1000;
        for (int i = 0; i < 5; ++i) c.add(100, t += 10);
        for (int i = 0; i < 5; ++i) c.add(1000, t += 10);
        Section s = section_between(pt(0, c.cd[0], 1000), pt(10, c.cd[10], c.ts[10]));
        check(s.valid && near(s.hashrate_hs, 5500.0 / 100.0), "difficulty change: 5500 work / 100 s = 55 H/s");
    }

    // --- gaps: equal, falling, implausibly short, no work ----------------
    check(!section_between(pt(10, 100, 5000), pt(20, 200, 5000)).valid, "equal timestamps -> gap");
    check(!section_between(pt(10, 100, 5000), pt(20, 200, 4000)).valid, "falling timestamps -> gap");
    check(!section_between(pt(10, 100, 5000), pt(20, 200, 5009)).valid, "10 blocks in 9 s (< 1 s/block) -> gap");
    check(section_between(pt(10, 100, 5000), pt(20, 200, 5010)).valid, "10 blocks in 10 s -> valid");
    check(!section_between(pt(10, 100, 5000), pt(20, 100, 6000)).valid, "no work -> gap");
    check(!section_between(pt(10, 100, 5000), pt(10, 100, 6000)).valid, "empty section -> gap");
    {
        // A gap is never filled with a minimum time: hashrate stays 0, flag invalid
        Section s = section_between(pt(1, 10, 100), pt(2, 20, 100));
        check(!s.valid && s.hashrate_hs == 0.0 && s.seconds == 0, "gap keeps no value (no 1 s substitute)");
    }
    {
        // extremely short single blocks inside a section do not matter
        FakeChain c;
        c.add(1, 0);
        uint64_t t = 1000;
        for (int i = 0; i < 20; ++i) c.add(600, t += (i % 2 ? 119 : 1)); // 1 s / 119 s alternating
        Section s = section_between(pt(0, c.cd[0], 1000), pt(20, c.cd[20], c.ts[20]));
        check(s.valid && near(s.hashrate_hs, 20.0 * 600.0 / 1200.0), "alternating 1 s/119 s blocks -> 10 H/s");
    }

    // --- 128-bit work, conversion only at the end -------------------------
    {
        const work_t base = work_t(1) << 100;
        const work_t work = work_t(1) << 70;
        Section s = section_between(pt(1, base, 0), pt(1001, base + work, 1000));
        check(s.valid && near(s.hashrate_hs, std::ldexp(1.0, 70) / 1000.0), "cumulative difficulty > 2^100");
        const work_t big = (work_t(1) << 127) + 12345;
        Section s2 = section_between(pt(1, big, 10), pt(2, big + 600, 70));
        check(s2.valid && near(s2.hashrate_hs, 10.0), "cumulative difficulty near 2^127, small delta exact");
        check(near(work_per_second((work_t(1) << 64) + 1, 3), std::ldexp(1.0, 64) / 3.0), "work_per_second 2^64+1 / 3");
    }

    // --- genesis --------------------------------------------------------
    check(!genesis_timestamp_is_real(1772928000, 1773060452), "mainnet genesis (block 1 after 36.8 h) -> excluded");
    check(!genesis_timestamp_is_real(0, 1771530290), "testnet genesis timestamp 0 -> excluded");
    check(genesis_timestamp_is_real(1000000, 1000060), "genesis 60 s before block 1 -> real");
    check(!genesis_timestamp_is_real(1000060, 1000000), "block 1 before genesis -> excluded");

    // --- section layout (incomplete sections) ----------------------------
    {
        Layout l = make_layout(1, 25, 200, 10);
        check(l.section_blocks == 10 && l.boundaries == std::vector<uint64_t>({5, 15, 25}),
              "tip 25: oldest partial of 4 blocks (< n/2) left out, newest complete");
        Layout l2 = make_layout(1, 26, 200, 10);
        check(l2.boundaries == std::vector<uint64_t>({1, 6, 16, 26}), "tip 26: oldest partial of 5 blocks kept");
        Layout l3 = make_layout(0, 353462, 200, 10);
        bool newest_full = l3.boundaries.size() >= 2
                && l3.boundaries.back() - l3.boundaries[l3.boundaries.size() - 2] == l3.section_blocks;
        check(l3.section_blocks == 1768 && l3.boundaries.size() - 1 <= 201 && newest_full,
              "mainnet-sized chain: 1768 blocks per section, <= 201 sections, newest complete");
        check(make_layout(1, 1).boundaries.empty(), "no blocks after the excluded genesis -> no sections");
        check(make_layout(0, 4, 200, 10).boundaries.empty(), "4 blocks (< n/2) -> no sections");
    }

    // --- empty data sets ---------------------------------------------------
    {
        FakeChain empty;
        History h;
        check(!compute_history(empty.view(), h), "empty chain -> no history (false)");
        FakeChain one;
        one.add(1, 0);
        check(compute_history(one.view(), h) && h.sections.empty(), "genesis only -> no sections");
        check(render_svg(h).empty() && !h.latest() && !h.average(), "no sections -> no chart, no latest/average");
        Cache cache;
        check(cache.get() == nullptr, "cache empty before first refresh");
        ChainView broken;
        check(!cache.refresh(broken), "refresh with unusable chain view -> false");
    }

    // --- full history on a synthetic chain ------------------------------
    {
        FakeChain c;
        c.add(1, 1772928000);                      // fixed genesis constant
        uint64_t t = 1773060452;                   // first block 36.8 h later
        c.add(1, t);
        for (int i = 2; i <= 3000; ++i) c.add(6000, t += 60);
        History h;
        check(compute_history(c.view(), h), "synthetic chain computed");
        check(h.genesis_excluded && h.first_before == 1, "genesis interval excluded");
        check(h.gap_count() == 0 && h.valid_count() == h.sections.size(), "no gaps on a regular chain");
        check(near(*h.latest(), 100.0), "latest = 6000 / 60 s = 100 H/s");
        check(h.reads <= h.sections.size() + 3, "reads only section boundaries (" + std::to_string(h.reads) + ")");
        // section that contains block 1 (difficulty 1) and block 2 is fine; no 36.8 h interval in any section
        bool none_huge = true;
        for (const Section& s : h.sections) none_huge = none_huge && s.seconds < 36 * 3600;
        check(none_huge, "no section spans the genesis delay");
        std::string svg = render_svg(h);
        check(svg.find("<polyline") != std::string::npos && svg.find("NaN") == std::string::npos
              && svg.find("nan") == std::string::npos, "svg rendered without NaN");
    }

    // --- gaps break the chart line ----------------------------------------
    {
        FakeChain c;
        c.add(1, 0);
        uint64_t t = 1000000;
        for (int i = 1; i <= 100; ++i) c.add(600, t += 60);
        // freeze timestamps for blocks 41..60 -> boundary 50 equals boundary 40? use falling ts
        for (int i = 41; i <= 60; ++i) c.ts[i] = c.ts[40];
        History h;
        compute_history(c.view(), h);
        check(h.gap_count() >= 1, "frozen timestamps produce gaps (" + std::to_string(h.gap_count()) + ")");
        std::string svg = render_svg(h);
        size_t lines = 0;
        for (size_t pos = svg.find("<polyline"); pos != std::string::npos; pos = svg.find("<polyline", pos + 1)) ++lines;
        check(lines >= 2, "gap splits the line into separate polylines");
        // average = work / time summed over the valid sections only
        work_t w {0};
        uint64_t secs {0};
        for (const Section& s : h.sections)
            if (s.valid) { w += s.work; secs += s.seconds; }
        check(h.average() && near(*h.average(), w.convert_to<double>() / static_cast<double>(secs), 1e-12),
              "average = work / time over valid sections (gaps excluded)");
    }

    // --- cache bound to tip height AND hash (reorg) ----------------------
    {
        FakeChain c;
        c.add(1, 0);
        uint64_t t = 1000000;
        for (int i = 1; i <= 200; ++i) c.add(600, t += 60);
        Cache cache;
        check(cache.refresh(c.view()), "first refresh computes");
        auto first = cache.get();
        const size_t reads_after_first = c.reads;
        check(!cache.refresh(c.view()), "same tip -> no recompute");
        check(c.reads == reads_after_first, "no chain reads beyond the tip check when unchanged");
        // reorg: same height, different hash, different timestamps at the tip
        c.hash = "tip-b";
        c.ts.back() += 600;
        check(cache.refresh(c.view()), "reorg at same height -> recompute");
        auto second = cache.get();
        check(second->history.tip_hash != first->history.tip_hash
              && second->history.tip_height == first->history.tip_height, "snapshot keyed to new tip hash");
        check(*second->history.latest() < *first->history.latest(), "reorg values replace old values");
        c.add(600, c.ts.back() + 60);
        check(cache.refresh(c.view()), "new block -> recompute");
        check(first->history.tip_hash == "tip-a:200", "old snapshot unchanged for readers holding it");
    }

    if (failures)
    {
        std::printf("%d test(s) failed\n", failures);
        return 1;
    }
    std::printf("all hashrate history tests passed\n");
    return 0;
}
