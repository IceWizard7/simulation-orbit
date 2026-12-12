module;

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>

export module orbit.time_units;

import orbit.utils;
import orbit.config;

export namespace time_units {
    struct TimeUnit {
        const char* suffix;
        double seconds;
    };

    // Inline needed: one shared array across translation units, so pointers to its elements stay valid
    inline constexpr std::array UNITS{
        TimeUnit{.suffix = "s", .seconds = 1.0},
        TimeUnit{.suffix = "min", .seconds = 60.0},
        TimeUnit{.suffix = "h", .seconds = 3'600.0},
        TimeUnit{.suffix = "d", .seconds = 86'400.0},
        TimeUnit{.suffix = "yr", .seconds = config::SECONDS_PER_YEAR}
    };

    // Largest unit that still fits at least twice (NaN and negative values fall back to seconds)
    inline const TimeUnit& choose(const double seconds) {
        const TimeUnit* chosen = &UNITS.front();

        for (const TimeUnit& unit : UNITS) {
            if (seconds >= 2.0 * unit.seconds) chosen = &unit;
        }

        return *chosen;
    }

    // Ex. 27554.4 s -> "7.654 h"
    inline str format_duration(const double seconds, const int significant_digits = 6) {
        const TimeUnit& unit = choose(std::abs(seconds));

        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.*g %s", significant_digits, seconds / unit.seconds, unit.suffix);
        return buffer;
    }

    // Epoch of the initial states (Horizons vectors, TDB). Single source for the date display and the JSON export
    inline constexpr std::chrono::sys_days INITIAL_EPOCH = std::chrono::year{1800} / std::chrono::January / 3;

    // Formats elapsed seconds since INITIAL_EPOCH as a Julian Date and a Gregorian timestamp in TDB
    // Omits the calendar line if the date is out of range; Reports an unavailable epoch for non-finite input
    [[nodiscard]] str format_tdb_epoch(const double simulated_seconds) {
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
}
