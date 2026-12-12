module;

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

export module orbit.utils;

export using step_t = std::uint64_t; // Step counts and indices: 64-bit on every platform (size_t is 32-bit on wasm32)
export using str = std::string;
export using str_view = std::string_view;

static_assert(std::atomic<step_t>::is_always_lock_free, "step_t (steps_simulated) must always stay lock-free");

export str to_power_of10(const double x) {
    if (x == 0) return "0";

    const int exponent = static_cast<int>(std::floor(std::log10(std::fabs(x))));
    const double mantissa = x / std::pow(10.0, exponent);
    const str mantissa_str =
        std::fabs(mantissa - std::round(mantissa)) < 1e-9
            ? std::to_string(static_cast<long long>(std::round(mantissa)))
            : std::to_string(mantissa);

    if (std::fabs(mantissa - 1.0) < 1e-7) return "10^" + std::to_string(exponent);

    return mantissa_str + " x 10^" + std::to_string(exponent);
}

export str round_to_hundreds(const double x) {
    str result = std::format("{:.2f}", x);

    if (const auto dot = result.find('.'); dot == str::npos) {
        return result;
    }

    // Pop extra zeros at the end (numbers without a dot don't reach this point)
    while (!result.empty() && result.back() == '0') {
        result.pop_back();
    }

    // Pop extra dots at the end
    if (!result.empty() && result.back() == '.') {
        result.pop_back();
    }

    // Avoid displaying "-0"
    if (result == "-0") {
        return "0";
    }

    return result;
}

// Ex. 1234567 -> "1,234,567"
// Locale-independent: Named std::locales are not portable and throw when missing
export str group_thousands(const std::uint64_t x) {
    const str digits = std::to_string(x);
    str result;
    result.reserve(digits.size() + digits.size() / 3);

    for (std::size_t i = 0; i < digits.size(); i++) {
        if (i > 0 && (digits.size() - i) % 3 == 0) result += ',';
        result += digits[i];
    }

    return result;
}

export str get_numerical_suffix(const std::size_t x) {
    if (x % 100 / 10 == 1) return "th";

    switch (x % 10) {
        case 1: return "st";
        case 2: return "nd";
        case 3: return "rd";
        default: return "th";
    }
}

export [[nodiscard]] inline bool is_blank(const str_view s) {
    return s.find_first_not_of(" \t\r\n") == str_view::npos;
}
