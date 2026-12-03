// Deterministic tests for the front page network hashrate card.
// Build and run: see the "network_hashrate_test" target in CMakeLists.txt
// (ctest -R network_hashrate).

#include "../src/network_hashrate.h"

#include <cstdio>
#include <string>

namespace
{

int failures = 0;

void expect(const boost::multiprecision::uint128_t& difficulty,
            uint64_t target, const std::string& expected)
{
    const std::string got = xmreg::format_network_hashrate(difficulty, target);
    const bool ok = (got == expected);
    std::printf("%s difficulty=%s target=%llu -> \"%s\" (expected \"%s\")\n",
                ok ? "PASS" : "FAIL", difficulty.str().c_str(),
                static_cast<unsigned long long>(target),
                got.c_str(), expected.c_str());
    if (!ok)
        ++failures;
}

} // namespace

int main()
{
    using boost::multiprecision::uint128_t;
    const std::string unknown = xmreg::NETWORK_HASHRATE_UNKNOWN;

    // Reference value from the task: 970662 / 60 = 16177.7 H/s.
    expect(970662, 60, "16.178 kH/s");
    // Live mainnet sample (2026-12-03): difficulty 939738, API hash_rate 15662.
    expect(939738, 60, "15.662 kH/s");
    // Same value as /api/networkinfo for an exact multiple.
    expect(960000, 60, "16.000 kH/s");

    // Small values stay in H/s without decimals.
    expect(60, 60, "1 H/s");
    expect(59940, 60, "999 H/s");
    // Rounding must not produce "1000 H/s" / "1000.000 kH/s".
    expect(59994, 60, "1.000 kH/s");
    expect(uint128_t(59999994), 60, "1.000 MH/s");

    // Larger units.
    expect(uint128_t(60000000), 60, "1.000 MH/s");
    expect(uint128_t(123456789012ULL), 60, "2.058 GH/s");

    // Difficulty above 64 bits (multiprecision path): 2^64 / 60.
    expect(uint128_t(1) << 64, 60, "307.446 PH/s");

    // No data yet / invalid target.
    expect(0, 60, unknown);
    expect(970662, 0, unknown);

    // Other target times use the daemon's value, not a fixed 60 s.
    expect(970662, 120, "8.089 kH/s");

    // /api/networkinfo hash_rate (integer H/s) uses the same quotient as the
    // card: 970662 / 60 = 16177.7 -> API 16177, card "16.178 kH/s".
    struct api_case { uint128_t difficulty; uint64_t target; uint128_t api; };
    const api_case api_cases[] = {
        {970662, 60, 16177},
        {939738, 60, 15662},
        {uint128_t(1) << 64, 60, (uint128_t(1) << 64) / 60},
        {970662, 0, 0},
    };
    for (const api_case& c : api_cases)
    {
        const uint128_t got = xmreg::api_network_hash_rate(c.difficulty, c.target);
        const bool ok = (got == c.api);
        std::printf("%s api difficulty=%s target=%llu -> %s (expected %s)\n",
                    ok ? "PASS" : "FAIL", c.difficulty.str().c_str(),
                    static_cast<unsigned long long>(c.target),
                    got.str().c_str(), c.api.str().c_str());
        if (!ok)
            ++failures;
        // card and API agree to the displayed precision
        if (c.target != 0)
        {
            const std::string card = xmreg::format_network_hashrate(c.difficulty, c.target);
            const std::string from_api = xmreg::format_hashrate_hs(
                    static_cast<long double>(got.convert_to<long double>()));
            const bool close = card.substr(card.size() - 4) == from_api.substr(from_api.size() - 4);
            std::printf("%s card \"%s\" / api \"%s\" same unit\n",
                        close ? "PASS" : "FAIL", card.c_str(), from_api.c_str());
            if (!close)
                ++failures;
        }
    }

    if (failures)
    {
        std::printf("%d test(s) failed\n", failures);
        return 1;
    }
    std::printf("all network hashrate tests passed\n");
    return 0;
}
