#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace rivet::chart {

inline std::int64_t WindowLeft(std::int64_t newest, std::int64_t span) {
  auto const minimum = std::numeric_limits<std::int64_t>::min();
  span = std::max<std::int64_t>(0, span);
  return newest < minimum + span ? minimum : newest - span;
}

// Preserve small differences even when the absolute timestamps exceed the
// exact integer range of double. Unsigned subtraction cannot overflow.
inline double IntegerDistance(std::int64_t value, std::int64_t origin) {
  auto const a = static_cast<std::uint64_t>(value);
  auto const b = static_cast<std::uint64_t>(origin);
  return value >= origin ? static_cast<double>(a - b) : -static_cast<double>(b - a);
}

inline void NormalizeRange(std::int64_t& minimum, std::int64_t& maximum) {
  if (minimum > maximum) std::swap(minimum, maximum);
  if (minimum == maximum) {
    if (minimum > std::numeric_limits<std::int64_t>::min()) --minimum;
    if (maximum < std::numeric_limits<std::int64_t>::max()) ++maximum;
  }
}

inline std::optional<std::int64_t> IntegerTick(double value) {
  // INT64_MAX rounds up to 2^63 in double, so use an exclusive upper bound.
  constexpr double limit = 9223372036854775808.0;
  if (!std::isfinite(value) || value < -limit || value >= limit) return std::nullopt;
  return static_cast<std::int64_t>(value);
}

inline std::vector<double> GridTicks(double lower, double upper, double step) {
  std::vector<double> ticks;
  if (!std::isfinite(lower) || !std::isfinite(upper) ||
      !std::isfinite(step) || step <= 0 || lower > upper) return ticks;
  double tick = std::ceil(lower / step) * step;
  while (std::isfinite(tick) && tick <= upper && ticks.size() < 128) {
    ticks.push_back(tick);
    double const next = tick + step;
    if (next <= tick) break;
    tick = next;
  }
  return ticks;
}

}  // namespace rivet::chart
