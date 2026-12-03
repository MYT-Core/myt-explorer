// Network hashrate shown on the front page card.
//
// The card uses the same formula as /api/networkinfo (MempoolStatus):
// current difficulty divided by the target block time reported by the
// daemon. The quotient is formatted from the exact value, so for example a
// difficulty of 970662 with a 60 s target is shown as "16.178 kH/s".
//
// Header-only and free of daemon/explorer dependencies, so it can be unit
// tested on its own (unit_tests/network_hashrate_test.cpp).

#ifndef XMREG_NETWORK_HASHRATE_H
#define XMREG_NETWORK_HASHRATE_H

#include <boost/multiprecision/cpp_int.hpp>

#include <cstdint>
#include <cstdio>
#include <string>

namespace xmreg
{

// Shown when no valid value can be computed (no network info yet, or a
// target of zero from the daemon).
static const char* const NETWORK_HASHRATE_UNKNOWN = "\xE2\x80\x94"; // U+2014

// Formats a hashrate in H/s with a metric prefix and three decimals
// ("16.178 kH/s"); values below 1000 H/s are shown without decimals.
// Non-finite or negative values are shown as unknown.
inline std::string
format_hashrate_hs(long double hs)
{
    if (!(hs >= 0.0L) || hs > 1e30L)
        return NETWORK_HASHRATE_UNKNOWN;

    static const char* const units[] = {"H/s", "kH/s", "MH/s", "GH/s",
                                        "TH/s", "PH/s", "EH/s"};
    const size_t last_unit = sizeof(units) / sizeof(units[0]) - 1;

    size_t unit = 0;
    while (hs >= 1000.0L && unit < last_unit)
    {
        hs /= 1000.0L;
        ++unit;
    }

    // Rounding can reach 1000 (e.g. 999.6 H/s -> "1000 H/s", 999999.9 H/s
    // -> "1000.000 kH/s"); move to the next unit in that case.
    const long double round_up_at = (unit == 0) ? 999.5L : 999.9995L;
    if (unit < last_unit && hs >= round_up_at)
    {
        hs /= 1000.0L;
        ++unit;
    }

    char buf[64];
    if (unit == 0)
        std::snprintf(buf, sizeof(buf), "%.0Lf %s", hs, units[unit]);
    else
        std::snprintf(buf, sizeof(buf), "%.3Lf %s", hs, units[unit]);

    return std::string(buf);
}

// hash_rate field of /api/networkinfo: integer H/s, difficulty / target.
// A target of 0 yields 0 instead of a division by zero.
inline boost::multiprecision::uint128_t
api_network_hash_rate(const boost::multiprecision::uint128_t& difficulty,
                      uint64_t target_seconds)
{
    if (target_seconds == 0)
        return 0;
    return difficulty / target_seconds;
}

// Front page card: the same quotient, shown with three decimals.
inline std::string
format_network_hashrate(const boost::multiprecision::uint128_t& difficulty,
                        uint64_t target_seconds)
{
    if (target_seconds == 0 || difficulty == 0)
        return NETWORK_HASHRATE_UNKNOWN;

    // The quotient is taken from the 128-bit difficulty; only the final
    // value is converted to floating point.
    long double hs = difficulty.convert_to<long double>()
                     / static_cast<long double>(target_seconds);

    return format_hashrate_hs(hs);
}

} // namespace xmreg

#endif // XMREG_NETWORK_HASHRATE_H
