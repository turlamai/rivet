#pragma once

#include "rivet/chart_batch.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rivet::chart {

// Presentation-only reduction of an ascending visible sample window.
// Preserve first, last, minimum and maximum of each time bucket in source
// order. Never modify the series, its watermark or the original samples.
// A zero bucket budget selects no points.
inline std::vector<std::size_t> DecimateForPlot(
    Sample const* samples, std::size_t count, std::size_t buckets) {
  std::vector<std::size_t> indices;
  if (count == 0 || buckets == 0) return indices;
  buckets = std::min(buckets, count);
  // At most four samples per bucket; small windows pass through unchanged.
  if (count / 4 < buckets || (count / 4 == buckets && count % 4 == 0)) {
    indices.reserve(count);
    for (std::size_t i = 0; i < count; ++i) indices.push_back(i);
    return indices;
  }
  indices.reserve(buckets * 4);
  // Unsigned subtraction represents the full signed timestamp difference
  // without signed overflow, including windows spanning INT64_MIN/MAX.
  auto const origin = static_cast<std::uint64_t>(samples[0].ts_ns);
  auto const span = static_cast<std::uint64_t>(samples[count - 1].ts_ns) - origin;
  // Exact bucket boundaries: ceil(span * k / buckets), with the
  // product split into quotient and remainder to avoid uint64 overflow.
  // Advance the boundary cursor monotonically rather than multiplying
  // each sample offset or using platform-specific floating point rounding.
  auto const divisor = static_cast<std::uint64_t>(buckets);
  auto const quotient = span / divisor;
  auto const remainder = span % divisor;
  std::uint64_t floor_boundary = quotient;
  std::uint64_t residue = remainder;
  std::size_t current_bucket = 0;
  auto bucket_of = [&](std::size_t i) {
    if (span == 0) return std::size_t{0};
    auto const offset = static_cast<std::uint64_t>(samples[i].ts_ns) - origin;
    while (current_bucket < buckets - 1 &&
           offset >= floor_boundary + static_cast<std::uint64_t>(residue != 0)) {
      ++current_bucket;
      floor_boundary += quotient;
      if (residue >= divisor - remainder) {
        ++floor_boundary;
        residue -= divisor - remainder;
      } else {
        residue += remainder;
      }
    }
    return current_bucket;
  };
  std::size_t first = 0, low = 0, high = 0, bucket = bucket_of(0);
  auto flush = [&](std::size_t last) {
    std::array<std::size_t, 4> selected{first, low, high, last};
    std::sort(selected.begin(), selected.end());
    for (auto i : selected) {
      if (indices.empty() || indices.back() != i) indices.push_back(i);
    }
  };
  for (std::size_t i = 1; i < count; ++i) {
    auto const next = bucket_of(i);
    if (next != bucket) {
      flush(i - 1);
      first = low = high = i;
      bucket = next;
    } else {
      if (samples[i].value < samples[low].value) low = i;
      if (samples[i].value > samples[high].value) high = i;
    }
  }
  flush(count - 1);
  return indices;
}

}  // namespace rivet::chart
