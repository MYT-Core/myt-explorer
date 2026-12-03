// Historical network hashrate for the front page chart.
//
// Method: for each section of blocks (before, last] the estimate is the
// accumulated work divided by the elapsed time:
//
//     (cumulative_difficulty[last] - cumulative_difficulty[before])
//   / (timestamp[last] - timestamp[before])
//
// The difficulty of a block is the expected number of hashes needed to find
// it, so the difference of cumulative difficulties is the expected number of
// hashes performed in the section, and the timestamp difference is the time
// they took. This is the hashrate averaged over the section's time. It is not
// the mean of per-block difficulty / solve_time values: block times are
// roughly exponential, the mean of 1/t over such times is unbounded, and a
// few very short blocks inflate such a mean by orders of magnitude.
//
// Only the two boundary blocks of each section are read, so the target block
// time plays no role (historical protocol changes are covered) and a full
// history needs about two reads per section instead of two per block.
//
// Gaps: a section whose elapsed time is <= 0 or implausibly small (less than
// MIN_SECONDS_PER_BLOCK per block on average) is a gap. It is never filled
// with a minimum time.
//
// The computation is done from a background thread (MempoolStatus) and kept
// in a cache bound to the height AND hash of the chain tip; page requests only
// read the cached result.
//
// Header-only; the chain is accessed through ChainView so the code can be
// unit tested with fixed data (unit_tests/hashrate_history_test.cpp).

#ifndef XMREG_HASHRATE_HISTORY_H
#define XMREG_HASHRATE_HISTORY_H

#include "network_hashrate.h"

#include <boost/multiprecision/cpp_int.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace xmreg
{
namespace hashrate_history
{

using work_t = boost::multiprecision::uint128_t;

// Upper bound for the number of sections (chart points).
constexpr size_t MAX_SECTIONS = 200;
// Smallest section size; avoids per-block noise on short chains.
constexpr uint64_t MIN_SECTION_BLOCKS = 10;
// A section that advances less than this per block on average is a gap.
constexpr uint64_t MIN_SECONDS_PER_BLOCK = 1;
// The genesis timestamp counts as real only if block 1 follows within this
// time. Genesis timestamps are usually fixed constants (0 or a round date);
// the time from such a constant to block 1 is not mining time.
constexpr uint64_t MAX_GENESIS_TO_FIRST_BLOCK_SECONDS = 2 * 3600;

struct ChainPoint
{
    uint64_t height {0};
    work_t cumulative_difficulty {0};
    uint64_t timestamp {0};
};

// Read access to the chain. tip() returns height and hash of the top block.
struct ChainView
{
    std::function<bool(uint64_t& tip_height, std::string& tip_hash)> tip;
    std::function<bool(uint64_t height, ChainPoint& out)> point;
};

struct Section
{
    uint64_t before_height {0};   // boundary block before the section
    uint64_t last_height {0};     // last block of the section
    bool valid {false};           // false: gap
    work_t work {0};
    uint64_t seconds {0};
    double hashrate_hs {0.0};

    uint64_t blocks() const { return last_height - before_height; }
};

inline bool
genesis_timestamp_is_real(uint64_t genesis_ts, uint64_t block1_ts)
{
    return genesis_ts > 0
           && block1_ts > genesis_ts
           && block1_ts - genesis_ts <= MAX_GENESIS_TO_FIRST_BLOCK_SECONDS;
}

// work / seconds, computed in 128-bit integers (quotient and remainder);
// converted to double only at the end.
inline double
work_per_second(const work_t& work, uint64_t seconds)
{
    if (seconds == 0)
        return 0.0;
    const work_t q = work / seconds;
    const work_t r = work % seconds;   // < seconds, fits in 64 bit
    return q.convert_to<double>()
           + static_cast<double>(r.convert_to<uint64_t>())
             / static_cast<double>(seconds);
}

// Estimate for the blocks (before.height, end.height].
inline Section
section_between(const ChainPoint& before, const ChainPoint& end)
{
    Section s;
    s.before_height = before.height;
    s.last_height = end.height;

    if (end.height <= before.height)
        return s;                                  // empty section
    if (end.cumulative_difficulty <= before.cumulative_difficulty)
        return s;                                  // no work: invalid data
    if (end.timestamp <= before.timestamp)
        return s;                                  // equal or falling time

    const uint64_t seconds = end.timestamp - before.timestamp;
    const uint64_t blocks = end.height - before.height;

    if (seconds / MIN_SECONDS_PER_BLOCK < blocks)
        return s;                                  // implausibly short

    s.work = end.cumulative_difficulty - before.cumulative_difficulty;
    s.seconds = seconds;
    s.hashrate_hs = work_per_second(s.work, seconds);
    s.valid = std::isfinite(s.hashrate_hs) && s.hashrate_hs > 0.0;
    return s;
}

// Section boundaries, ascending. Section i covers
// (boundaries[i], boundaries[i + 1]]. Sections are anchored at the tip, so
// the newest section is always complete. The oldest one can be shorter; it
// is kept if it has at least half a section of blocks, otherwise left out.
struct Layout
{
    uint64_t section_blocks {0};
    std::vector<uint64_t> boundaries;
};

inline Layout
make_layout(uint64_t first_before, uint64_t tip,
            size_t max_sections = MAX_SECTIONS,
            uint64_t min_section_blocks = MIN_SECTION_BLOCKS)
{
    Layout l;
    if (tip <= first_before || max_sections == 0)
        return l;

    const uint64_t usable = tip - first_before;
    uint64_t n = usable / max_sections + ((usable % max_sections) ? 1 : 0);
    n = std::max<uint64_t>(std::max<uint64_t>(n, min_section_blocks), 1);
    l.section_blocks = n;

    std::vector<uint64_t> b;
    b.push_back(tip);
    uint64_t end = tip;
    while (end - first_before >= n)
    {
        end -= n;
        b.push_back(end);
    }
    if (end > first_before && end - first_before >= (n + 1) / 2)
        b.push_back(first_before);

    std::reverse(b.begin(), b.end());
    if (b.size() >= 2)
        l.boundaries = std::move(b);
    return l;
}

struct History
{
    uint64_t tip_height {0};
    std::string tip_hash;
    uint64_t section_blocks {0};
    uint64_t first_before {0};      // 1 if the genesis interval is excluded
    bool genesis_excluded {false};
    std::vector<Section> sections;
    size_t reads {0};

    size_t
    valid_count() const
    {
        return static_cast<size_t>(std::count_if(
                sections.begin(), sections.end(),
                [](const Section& s) { return s.valid; }));
    }

    size_t gap_count() const { return sections.size() - valid_count(); }

    std::optional<double>
    latest() const
    {
        for (auto it = sections.rbegin(); it != sections.rend(); ++it)
            if (it->valid)
                return it->hashrate_hs;
        return std::nullopt;
    }

    // Work / time over all valid sections (time-weighted average).
    std::optional<double>
    average() const
    {
        work_t work {0};
        uint64_t seconds {0};
        for (const Section& s : sections)
        {
            if (!s.valid)
                continue;
            work += s.work;
            seconds += s.seconds;
        }
        if (seconds == 0)
            return std::nullopt;
        return work_per_second(work, seconds);
    }
};

// Reads the boundary blocks and computes all sections. Returns false if the
// chain could not be read (the caller keeps its previous result).
inline bool
compute_history(const ChainView& chain, History& out)
{
    History h;
    if (!chain.tip || !chain.point || !chain.tip(h.tip_height, h.tip_hash))
        return false;

    if (h.tip_height >= 1)
    {
        ChainPoint genesis, first;
        if (!chain.point(0, genesis) || !chain.point(1, first))
            return false;
        h.reads += 2;
        h.genesis_excluded = !genesis_timestamp_is_real(genesis.timestamp,
                                                        first.timestamp);
    }
    h.first_before = h.genesis_excluded ? 1 : 0;

    const Layout layout = make_layout(h.first_before, h.tip_height);
    h.section_blocks = layout.section_blocks;

    ChainPoint prev;
    for (size_t i = 0; i < layout.boundaries.size(); ++i)
    {
        ChainPoint p;
        if (!chain.point(layout.boundaries[i], p))
            return false;
        ++h.reads;
        if (i > 0)
            h.sections.push_back(section_between(prev, p));
        prev = p;
    }

    out = std::move(h);
    return true;
}

// Server-side SVG of the valid sections. Gaps break the line. x is
// proportional to height, y spans the min..max of the valid values.
inline std::string
render_svg(const History& h)
{
    const double svg_w = 660.0, svg_h = 170.0;
    const double pad_l = 52.0, pad_r = 10.0, pad_t = 12.0, pad_b = 24.0;
    const double plot_w = svg_w - pad_l - pad_r;
    const double plot_h = svg_h - pad_t - pad_b;

    double min_v = 0.0, max_v = 0.0;
    bool any = false;
    for (const Section& s : h.sections)
    {
        if (!s.valid)
            continue;
        min_v = any ? std::min(min_v, s.hashrate_hs) : s.hashrate_hs;
        max_v = any ? std::max(max_v, s.hashrate_hs) : s.hashrate_hs;
        any = true;
    }
    if (!any)
        return std::string();

    const double x0 = static_cast<double>(h.first_before);
    const double x_span = std::max(1.0, static_cast<double>(h.tip_height) - x0);
    const double y_span = std::max(max_v - min_v, std::max(1e-9, max_v * 1e-9));

    auto px = [&](const Section& s) {
        // place the point at the middle of its section
        const double mid = 0.5 * (static_cast<double>(s.before_height)
                                  + static_cast<double>(s.last_height));
        return pad_l + plot_w * (mid - x0) / x_span;
    };
    auto py = [&](double v) {
        return pad_t + (1.0 - (v - min_v) / y_span) * plot_h;
    };

    char num[64];
    auto f1 = [&](double v) {
        std::snprintf(num, sizeof(num), "%.1f", v);
        return std::string(num);
    };

    std::ostringstream svg;
    svg << "<svg viewBox='0 0 660 170' width='660' height='170' role='img' "
           "aria-label='Historical hashrate estimate: work divided by time per section'>";
    svg << "<rect x='0' y='0' width='660' height='170' fill='none' stroke='#2a2a2a' />";
    for (int g = 0; g <= 4; ++g)
    {
        const double gy = pad_t + plot_h * g / 4.0;
        svg << "<line x1='" << f1(pad_l) << "' y1='" << f1(gy)
            << "' x2='" << f1(pad_l + plot_w) << "' y2='" << f1(gy)
            << "' stroke='#1f1f1f' stroke-width='1' />";
    }

    // one polyline per run of consecutive valid sections
    std::vector<std::vector<std::pair<double, double>>> runs(1);
    for (const Section& s : h.sections)
    {
        if (!s.valid)
        {
            if (!runs.back().empty())
                runs.emplace_back();
            continue;
        }
        runs.back().emplace_back(px(s), py(s.hashrate_hs));
    }
    for (const auto& run : runs)
    {
        if (run.empty())
            continue;
        if (run.size() == 1)
        {
            svg << "<circle cx='" << f1(run[0].first) << "' cy='" << f1(run[0].second)
                << "' r='2' fill='#5de3ff' />";
            continue;
        }
        svg << "<polyline points='";
        for (const auto& p : run)
            svg << f1(p.first) << "," << f1(p.second) << " ";
        svg << "' fill='none' stroke='#5de3ff' stroke-width='2' />";
    }

    svg << "<text x='" << f1(pad_l) << "' y='" << f1(svg_h - 4.0)
        << "' fill='#a9a9a9' font-size='10'>H" << h.first_before << "</text>";
    svg << "<text x='" << f1(pad_l + plot_w) << "' y='" << f1(svg_h - 4.0)
        << "' fill='#a9a9a9' font-size='10' text-anchor='end'>H" << h.tip_height << "</text>";
    svg << "<text x='4' y='" << f1(pad_t + 8.0) << "' fill='#a9a9a9' font-size='10'>"
        << format_hashrate_hs(max_v) << "</text>";
    svg << "<text x='4' y='" << f1(pad_t + plot_h * 0.5 + 4.0) << "' fill='#a9a9a9' font-size='10'>"
        << format_hashrate_hs(0.5 * (min_v + max_v)) << "</text>";
    svg << "<text x='4' y='" << f1(pad_t + plot_h) << "' fill='#a9a9a9' font-size='10'>"
        << format_hashrate_hs(min_v) << "</text>";
    svg << "</svg>";
    return svg.str();
}

// Result shown on the page: history plus pre-rendered strings.
struct Snapshot
{
    History history;
    std::string svg;
    std::string latest;
    std::string average;
    double compute_ms {0.0};
};

// Cache bound to height and hash of the tip. get() never touches the chain.
class Cache
{
public:
    std::shared_ptr<const Snapshot>
    get() const
    {
        std::lock_guard<std::mutex> lck(m_mutex);
        return m_current;
    }

    // Recomputes only if height or hash of the tip changed (new block or
    // reorganization). Returns true if a new snapshot was stored.
    bool
    refresh(const ChainView& chain)
    {
        std::lock_guard<std::mutex> refresh_lck(m_refresh_mutex);

        uint64_t tip_height {0};
        std::string tip_hash;
        if (!chain.tip || !chain.tip(tip_height, tip_hash))
            return false;

        {
            std::lock_guard<std::mutex> lck(m_mutex);
            if (m_current
                && m_current->history.tip_height == tip_height
                && m_current->history.tip_hash == tip_hash)
                return false;
        }

        const auto t0 = std::chrono::steady_clock::now();
        auto snap = std::make_shared<Snapshot>();
        if (!compute_history(chain, snap->history))
            return false;
        snap->svg = render_svg(snap->history);
        const auto latest = snap->history.latest();
        const auto average = snap->history.average();
        snap->latest = latest ? format_hashrate_hs(*latest) : NETWORK_HASHRATE_UNKNOWN;
        snap->average = average ? format_hashrate_hs(*average) : NETWORK_HASHRATE_UNKNOWN;
        snap->compute_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();

        std::lock_guard<std::mutex> lck(m_mutex);
        m_current = std::move(snap);
        return true;
    }

private:
    mutable std::mutex m_mutex;
    std::mutex m_refresh_mutex;
    std::shared_ptr<const Snapshot> m_current;
};

inline Cache&
global_cache()
{
    static Cache cache;
    return cache;
}

} // namespace hashrate_history
} // namespace xmreg

#endif // XMREG_HASHRATE_HISTORY_H
