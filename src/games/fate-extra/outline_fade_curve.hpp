#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace fate_extra::outline_fade {

struct OutlineCurve {
  float near_distance = 0.f;
  float focus_distance = 0.f;
  float far_distance = 0.f;
  float near_size = 0.f;
  float focus_size = 0.f;
  float far_size = 0.f;
};

struct CurveFit {
  OutlineCurve curve = {};
  float error = 0.f;
};

struct FarCurveResult {
  OutlineCurve curve = {};
  float exact_from = 0.f;
  float fade_start = 0.f;
  float switch_distance = 0.f;
};

inline float WidthFactor(const OutlineCurve& curve, float distance) {
  const float near_weight =
      std::clamp((distance - curve.near_distance) / curve.focus_distance, 0.f, 1.f);
  const float near_factor =
      curve.near_size + (curve.focus_size - curve.near_size) * near_weight;
  const float far_weight =
      std::clamp((distance - curve.focus_distance) / (curve.far_distance - curve.focus_distance), 0.f, 1.f);
  return near_factor + (curve.far_size - near_factor) * far_weight;
}

// Fits a curve that matches the original width factor on [0, 0.7 * limit] and
// falls linearly to zero at limit.
inline CurveFit FitCurve(const OutlineCurve& original, float limit) {
  const float fade_start = 0.7f * limit;
  const float original_at_zero = WidthFactor(original, 0.f);
  const float original_at_fade_start = WidthFactor(original, fade_start);
  std::array<float, 8> points = {};
  std::array<float, 8> original_values = {};
  std::size_t point_count = 0u;
  const std::array<float, 5> corners = {
      0.f,
      original.near_distance,
      original.focus_distance,
      original.near_distance + original.focus_distance,
      original.far_distance,
  };
  for (const float corner : corners) {
    if (corner >= 0.f && corner < fade_start) {
      points[point_count] = corner;
      original_values[point_count] = WidthFactor(original, corner);
      ++point_count;
    }
  }
  points[point_count] = fade_start;
  original_values[point_count] = original_at_fade_start;
  ++point_count;

  const auto relative_error = [](float value, float reference) {
    if (reference > 0.f) return std::abs(value - reference) / reference;
    return (value == 0.f) ? 0.f : 1e9f;
  };

  CurveFit best = {};
  best.error = 1e9f;
  for (int i = 1; i <= 24; ++i) {
    const float near_end = fade_start * static_cast<float>(i) / 24.f;
    const float original_at_near_end = WidthFactor(original, near_end);
    for (int j = 0; j <= 24; ++j) {
      const float focus_size = original_at_fade_start * (0.9f + 0.2f * static_cast<float>(j) / 24.f);
      for (int k = 0; k <= 12; ++k) {
        const float start_size = original_at_zero * (0.9f + 0.2f * static_cast<float>(k) / 12.f);
        const OutlineCurve candidate = {
            .near_distance = near_end - fade_start,
            .focus_distance = fade_start,
            .far_distance = limit,
            .near_size = start_size + (start_size - focus_size) * (fade_start - near_end) / near_end,
            .focus_size = focus_size,
            .far_size = 0.f,
        };
        float error = 0.f;
        bool stopped = false;
        for (std::size_t index = 0u; index < point_count; ++index) {
          error = std::max(error, relative_error(WidthFactor(candidate, points[index]), original_values[index]));
          if (error >= best.error) {
            stopped = true;
            break;
          }
        }
        if (stopped) continue;
        error = std::max(error, relative_error(WidthFactor(candidate, near_end), original_at_near_end));
        if (error < best.error) {
          best.curve = candidate;
          best.error = error;
        }
      }
    }
  }
  return best;
}

// Keeps the original far segment until fade_start, then falls linearly to zero
// at limit. Only meaningful when exact_from < fade_start.
inline FarCurveResult FarCurve(const OutlineCurve& original, float limit) {
  const float fade_start = 0.7f * limit;
  const float end = std::min(original.far_distance, fade_start);
  const float slope =
      (original.focus_size - original.far_size)
      / (original.far_distance - original.focus_distance);
  const float flat = original.far_size + slope * (original.far_distance - end);
  const float exact_from =
      std::max(original.focus_distance, original.near_distance + original.focus_distance);
  return {
      .curve =
          {
              .near_distance = end - fade_start,
              .focus_distance = fade_start,
              .far_distance = limit,
              .near_size = flat + slope * fade_start,
              .focus_size = flat,
              .far_size = 0.f,
          },
      .exact_from = exact_from,
      .fade_start = fade_start,
      .switch_distance = (exact_from + fade_start) / 2.f,
  };
}

}  // namespace fate_extra::outline_fade
