#include "time_units.hpp"

#include <chrono>
#include <cmath>
#include <format>

#include "utils.hpp"

str time_units::format_tdb_epoch(const double simulated_seconds) {
    using namespace std::chrono;

    if (!std::isfinite(simulated_seconds)) return "TDB epoch unavailable";

    // JD 2451545.0 is 2000-01-01 at noon
    // Calendar arithmetic gives the midnight offset
    constexpr sys_days j2000_midnight = year{2000} / January / 1;
    constexpr double initial_jd = 2'451'544.5 + (INITIAL_EPOCH - j2000_midnight).count();
    const double jd = initial_jd + simulated_seconds / seconds{days{1}}.count();

    // Limit calendar conversion to the representable range of std::chrono::year
    constexpr sys_days first_day = year::min() / January / 1;
    constexpr sys_days last_day = year::max() / December / 31;
    if (simulated_seconds < seconds{first_day - INITIAL_EPOCH}.count() ||
        simulated_seconds >= seconds{last_day - INITIAL_EPOCH + days{1}}.count()) {
        return std::format("{:.9f} JDTDB", jd);
    }

    // Use elapsed seconds directly so rounding the Julian date cannot change the displayed second.
    const auto calendar = INITIAL_EPOCH + floor<seconds>(duration<double>{simulated_seconds});
    return std::format("{:.9f} JDTDB\n{:%Y-%m-%d %H:%M:%S} TDB", jd, calendar);
}
