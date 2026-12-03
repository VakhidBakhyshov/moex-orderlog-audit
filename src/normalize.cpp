#include "olv/normalize.hpp"

#include <algorithm>
#include <charconv>
#include <limits>

namespace olv {
namespace {

bool all_digits(std::string_view s) {
    return !s.empty() &&
           std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Used only for already validated short fields, at most eight digits wide.
std::int64_t to_int(std::string_view digits) {
    std::int64_t v = 0;
    for (char c : digits) v = v * 10 + (c - '0');
    return v;
}

}  // namespace

std::optional<std::int64_t> parse_fixed(std::string_view s) {
    const auto dot = s.find('.');
    const auto whole = s.substr(0, dot);
    if (whole.empty() || whole.front() < '0' || whole.front() > '9') return std::nullopt;

    std::int64_t integer = 0;
    const auto [end, error] = std::from_chars(whole.data(), whole.data() + whole.size(), integer);
    if (error != std::errc{} || end != whole.data() + whole.size()) return std::nullopt;

    std::int64_t fraction = 0;
    if (dot != std::string_view::npos) {
        const auto digits = s.substr(dot + 1);
        if (digits.size() > 8 || !all_digits(digits)) return std::nullopt;
        fraction = to_int(digits);
        for (auto i = digits.size(); i < 8; ++i) fraction *= 10;
    }
    const auto max_integer = (std::numeric_limits<std::int64_t>::max() - fraction) / kFixedScale;
    if (integer > max_integer) return std::nullopt;
    return integer * kFixedScale + fraction;
}

std::optional<std::int64_t> price_to_ticks(std::string_view price, std::int64_t step_fixed) {
    if (step_fixed <= 0) return std::nullopt;
    const auto p = parse_fixed(price);
    if (!p || *p % step_fixed != 0) return std::nullopt;
    return *p / step_fixed;
}

std::optional<std::int64_t> time_to_ns(std::string_view t) {
    std::size_t precision = 0;
    if (t.size() == 8 || t.size() == 9) precision = 3;
    else if (t.size() == 11 || t.size() == 12) precision = 6;
    else return std::nullopt;
    if (!all_digits(t)) return std::nullopt;

    const auto hours_width = t.size() - precision - 4;
    const auto hh = to_int(t.substr(0, hours_width));
    const auto mm = to_int(t.substr(hours_width, 2));
    const auto ss = to_int(t.substr(hours_width + 2, 2));
    const auto frac = to_int(t.substr(hours_width + 4));
    if (hh > 23 || mm > 59 || ss > 59) return std::nullopt;

    const auto nanos_per_unit = precision == 3 ? 1'000'000LL : 1'000LL;
    return ((hh * 60 + mm) * 60 + ss) * 1'000'000'000LL + frac * nanos_per_unit;
}

}  // namespace olv
