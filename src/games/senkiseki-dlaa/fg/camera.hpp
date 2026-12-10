#pragma once

// Camera data for frame generation, derived from the unjittered ViewProjection the DLAA already captures (the same
// matrix its motion vectors reproject through, so camera and MVs always agree).
//
// The game's VP V is a column-vector matrix in row-major storage: clip[r] = sum_c V[4*r+c] * (world,1)[c], so each
// stored row of V produces one clip component. Every matrix published below is stored row-major for row vectors
// (clip = p * M), which is the transpose of the same matrix in the column-vector convention.
//
// Runs on the render thread only (RunDLAA publishes, ReShade's overlay reads for the report): no locks, no atomics.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

#include "../../../utils/dlss/temporal.hpp"

#include "./report.hpp"

namespace senkiseki3::fg::camera {

namespace internal {

using Double16 = std::array<double, 16u>;

// Row-major Gauss-Jordan inverse. Returns false when the matrix is (numerically) singular.
inline bool Invert4(const Double16& matrix, Double16* inverse) {
  Double16 a = matrix;
  Double16 result = {};
  for (uint32_t i = 0u; i < 4u; ++i) {
    result[(4u * i) + i] = 1.0;
  }
  for (uint32_t column = 0u; column < 4u; ++column) {
    uint32_t pivot = column;
    double best = std::fabs(a[(4u * column) + column]);
    for (uint32_t row = column + 1u; row < 4u; ++row) {
      const double value = std::fabs(a[(4u * row) + column]);
      if (value > best) {
        best = value;
        pivot = row;
      }
    }
    if (!(best > 1e-12)) {
      return false;
    }
    if (pivot != column) {
      for (uint32_t c = 0u; c < 4u; ++c) {
        std::swap(a[(4u * pivot) + c], a[(4u * column) + c]);
        std::swap(result[(4u * pivot) + c], result[(4u * column) + c]);
      }
    }
    const double divisor = a[(4u * column) + column];
    for (uint32_t c = 0u; c < 4u; ++c) {
      a[(4u * column) + c] /= divisor;
      result[(4u * column) + c] /= divisor;
    }
    for (uint32_t row = 0u; row < 4u; ++row) {
      if (row == column) {
        continue;
      }
      const double factor = a[(4u * row) + column];
      if (factor == 0.0) {
        continue;
      }
      for (uint32_t c = 0u; c < 4u; ++c) {
        a[(4u * row) + c] -= factor * a[(4u * column) + c];
        result[(4u * row) + c] -= factor * result[(4u * column) + c];
      }
    }
  }
  *inverse = result;
  return true;
}

inline Double16 ToDouble16(const std::array<float, 16u>& value) {
  Double16 result = {};
  std::copy(value.begin(), value.end(), result.begin());
  return result;
}

inline std::array<float, 16u> ToFloat16(const Double16& value) {
  std::array<float, 16u> result = {};
  for (size_t i = 0u; i < result.size(); ++i) {
    result[i] = static_cast<float>(value[i]);
  }
  return result;
}

}  // namespace internal

// A camera recovered from one ViewProjection: the eye, its basis, the projection terms and the projection itself in
// the row-vector convention FrameState expects.
struct Derived {
  std::array<float, 3u> right = {};
  std::array<float, 3u> up = {};
  std::array<float, 3u> forward = {};
  std::array<float, 3u> position = {};
  std::array<float, 16u> view_to_clip = {};
  std::array<float, 16u> clip_to_view = {};
  float fov = 0.f;
  float aspect = 0.f;
  float near_plane = 0.f;
  float far_plane = 0.f;
  bool depth_inverted = false;
  bool valid = false;
  const char* reason = "not derived";
};

// Recovers the camera from the game's ViewProjection. With rows x,y,z,w (the xyz part and the .w part):
//   w.xyz = s * forward, s = |w.xyz| ~ 1 (visible points need w > 0, so forward is the look direction)
//   x.xyz = P00 * right + Ox * forward, y.xyz = P11 * up + Oy * forward (Gram-Schmidt recovers right/up)
//   z.xyz = A * forward, B = z.w - A * w.w, ndc_z = A + B / depth, depth = dot(w, (world,1))
// Both hands work because the sign of the view axis lives in the view/projection z rows, never in w.
inline bool Derive(const std::array<float, 16u>& view_proj, Derived* derived) {
  *derived = Derived{};
  using Vector3 = std::array<double, 3u>;
  const auto row = [&view_proj](uint32_t index) {
    return std::array<double, 4u>{view_proj[4u * index], view_proj[(4u * index) + 1u],
                                  view_proj[(4u * index) + 2u], view_proj[(4u * index) + 3u]};
  };
  const auto xyz = [](const std::array<double, 4u>& value) { return Vector3{value[0], value[1], value[2]}; };
  const auto dot = [](const Vector3& lhs, const Vector3& rhs) {
    return (lhs[0] * rhs[0]) + (lhs[1] * rhs[1]) + (lhs[2] * rhs[2]);
  };
  const auto length = [&dot](const Vector3& value) { return std::sqrt(dot(value, value)); };
  const auto scaled = [](const Vector3& value, double factor) {
    return Vector3{value[0] * factor, value[1] * factor, value[2] * factor};
  };
  const auto difference = [](const Vector3& lhs, const Vector3& rhs) {
    return Vector3{lhs[0] - rhs[0], lhs[1] - rhs[1], lhs[2] - rhs[2]};
  };

  if (!std::ranges::all_of(view_proj, [](float value) { return std::isfinite(value); })) {
    derived->reason = "matrix is not finite";
    return false;
  }
  const std::array<double, 4u> x_row = row(0u);
  const std::array<double, 4u> y_row = row(1u);
  const std::array<double, 4u> z_row = row(2u);
  const std::array<double, 4u> w_row = row(3u);
  const Vector3 x_xyz = xyz(x_row);
  const Vector3 y_xyz = xyz(y_row);
  const Vector3 z_xyz = xyz(z_row);
  const Vector3 w_xyz = xyz(w_row);

  // A projection w row is a unit axis into the scene; its length is the depth scale the z terms use.
  const double depth_scale = length(w_xyz);
  if (!(depth_scale > 0.0) || std::fabs(depth_scale - 1.0) > 0.01) {
    derived->reason = "w row is not a unit camera axis";
    return false;
  }
  const Vector3 forward = scaled(w_xyz, 1.0 / depth_scale);

  const Vector3 right_raw = difference(x_xyz, scaled(forward, dot(x_xyz, forward)));
  const Vector3 up_raw = difference(y_xyz, scaled(forward, dot(y_xyz, forward)));
  const double right_length = length(right_raw);
  const double up_length = length(up_raw);
  if (!(right_length > 1e-6) || !(up_length > 1e-6)) {
    derived->reason = "camera axis is degenerate";
    return false;
  }
  const Vector3 right = scaled(right_raw, 1.0 / right_length);
  const Vector3 up = scaled(up_raw, 1.0 / up_length);
  if (std::fabs(dot(right, up)) >= 0.01) {
    derived->reason = "camera axes are not perpendicular";
    return false;
  }

  const double p00 = dot(x_xyz, right);
  const double p11 = dot(y_xyz, up);
  const double offset_x = dot(x_xyz, forward);
  const double offset_y = dot(y_xyz, forward);
  const double a = dot(z_xyz, forward);
  const double b = z_row[3] - (a * w_row[3]);
  if (!(p00 > 0.0) || !(p11 > 0.0)) {
    derived->reason = "projection focal length is not positive";
    return false;
  }

  // The eye lies on all three planes dot(x,(p,1)) = dot(y,(p,1)) = dot(w,(p,1)) = 0.
  const auto determinant3 = [](const Vector3& first, const Vector3& second, const Vector3& third) {
    return (first[0] * ((second[1] * third[2]) - (second[2] * third[1])))
         - (first[1] * ((second[0] * third[2]) - (second[2] * third[0])))
         + (first[2] * ((second[0] * third[1]) - (second[1] * third[0])));
  };
  const double determinant = determinant3(x_xyz, y_xyz, w_xyz);
  if (!(std::fabs(determinant) > 1e-12)) {
    derived->reason = "camera basis is singular";
    return false;
  }
  // Cramer's rule on M * eye = -b: columns of M are the components of (x, y, w).
  const Vector3 column0 = {x_xyz[0], y_xyz[0], w_xyz[0]};
  const Vector3 column1 = {x_xyz[1], y_xyz[1], w_xyz[1]};
  const Vector3 column2 = {x_xyz[2], y_xyz[2], w_xyz[2]};
  const Vector3 negative_offset = {-x_row[3], -y_row[3], -w_row[3]};
  const Vector3 position = {
      determinant3(negative_offset, column1, column2) / determinant,
      determinant3(column0, negative_offset, column2) / determinant,
      determinant3(column0, column1, negative_offset) / determinant,
  };

  // ndc_z = A + B / depth. Inverted depth puts the near plane at 1 (D3D reverse-Z); otherwise at 0.
  const bool depth_inverted = a < 0.5;
  // Flipping the depth term can leave A ~ 0, where -B/A is unbounded: clamp that far plane.
  const double near_plane = depth_inverted ? b / (1.0 - a) : -b / a;
  const double far_plane = depth_inverted ? ((std::fabs(a) < 1e-6) ? 100000.0 : (-b / a)) : (b / (1.0 - a));
  if (!(near_plane > 0.0) || !(far_plane > near_plane)) {
    derived->reason = "near/far planes are not ordered";
    return false;
  }

  const double fov = 2.0 * std::atan(1.0 / p11);
  const double aspect = p11 / p00;
  const auto to_float3 = [](const Vector3& value) {
    return std::array<float, 3u>{static_cast<float>(value[0]), static_cast<float>(value[1]),
                                 static_cast<float>(value[2])};
  };
  derived->right = to_float3(right);
  derived->up = to_float3(up);
  derived->forward = to_float3(forward);
  derived->position = to_float3(position);
  // Camera space is (right, up, forward) with its origin at the eye; depth is its z, so w is (0,0,1,0). Stored
  // row-major for row vectors, this is the transpose of the usual column-vector projection: row i holds the
  // coefficient of camera component i in clip.x/y/z/w.
  derived->view_to_clip = {
      static_cast<float>(p00), 0.f, 0.f, 0.f,
      0.f, static_cast<float>(p11), 0.f, 0.f,
      static_cast<float>(offset_x), static_cast<float>(offset_y), static_cast<float>(a), 1.f,
      0.f, 0.f, static_cast<float>(b), 0.f,
  };
  internal::Double16 clip_to_view = {};
  if (!internal::Invert4(internal::ToDouble16(derived->view_to_clip), &clip_to_view)) {
    derived->reason = "camera_view_to_clip is not invertible";
    return false;
  }
  derived->clip_to_view = internal::ToFloat16(clip_to_view);
  derived->fov = static_cast<float>(fov);
  derived->aspect = static_cast<float>(aspect);
  derived->near_plane = static_cast<float>(near_plane);
  derived->far_plane = static_cast<float>(far_plane);
  derived->depth_inverted = depth_inverted;
  if (!std::isfinite(derived->fov) || !std::isfinite(derived->aspect) || !std::isfinite(derived->near_plane)
      || !std::isfinite(derived->far_plane)) {
    derived->reason = "camera terms are not finite";
    return false;
  }
  derived->valid = true;
  derived->reason = "";
  return true;
}

// Reprojection pair between two game ViewProjections. Column-vector C = V_prev * inverse(V_curr), stored transposed so
// row vectors multiply through it; prev_clip_to_clip is its inverse.
inline bool DeriveClipToPrev(const std::array<float, 16u>& previous, const std::array<float, 16u>& current,
                             std::array<float, 16u>* clip_to_prev, std::array<float, 16u>* prev_to_clip) {
  internal::Double16 current_inverse = {};
  if (!internal::Invert4(internal::ToDouble16(current), &current_inverse)) {
    return false;
  }
  const internal::Double16 previous16 = internal::ToDouble16(previous);
  internal::Double16 column_to_prev = {};
  for (uint32_t r = 0u; r < 4u; ++r) {
    for (uint32_t c = 0u; c < 4u; ++c) {
      double sum = 0.0;
      for (uint32_t k = 0u; k < 4u; ++k) {
        sum += previous16[(4u * r) + k] * current_inverse[(4u * k) + c];
      }
      column_to_prev[(4u * r) + c] = sum;
    }
  }
  internal::Double16 row_to_prev = {};
  for (uint32_t r = 0u; r < 4u; ++r) {
    for (uint32_t c = 0u; c < 4u; ++c) {
      row_to_prev[(4u * r) + c] = column_to_prev[(4u * c) + r];
    }
  }
  internal::Double16 row_to_current = {};
  if (!internal::Invert4(row_to_prev, &row_to_current)) {
    return false;
  }
  *clip_to_prev = internal::ToFloat16(row_to_prev);
  *prev_to_clip = internal::ToFloat16(row_to_current);
  return true;
}

// A camera cut between two published frames. Calibrated from the report's step statistics.
inline constexpr float CUT_DISTANCE = 5.f;  // world units between eyes
inline constexpr float CUT_ANGLE_DEGREES = 30.f;
inline constexpr float CUT_FOV_RATIO = 0.10f;  // relative change of the vertical fov

inline constexpr double RADIANS_TO_DEGREES = 57.29577951308232;

struct ResourceInfo {
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t format = 0u;
};

// One valid publish: what the next present reprojects against and measures its step from.
struct PublishedFrame {
  std::array<float, 16u> view_proj = {};
  uint64_t present_index = 0u;
  std::array<float, 3u> position = {};
  std::array<float, 3u> forward = {};
  float fov = 0.f;
};

struct Inputs {
  std::array<float, 16u> view_proj = {};
  uint32_t render_width = 0u;
  uint32_t render_height = 0u;
  std::array<float, 2u> jitter_px = {};
  uint64_t present_index = 0u;
  // NGX InReset going into this eval; the eval clears it.
  bool ngx_reset = false;
  bool expected_depth_inverted = false;
  // As seen by RunDLAA, for the report only.
  ResourceInfo depth = {};
  ResourceInfo motion_vectors = {};
};

struct State {
  renodx::utils::dlss::temporal::FrameState frame = {};
  bool published = false;
  const char* reason = "not published";
  ResourceInfo depth = {};
  ResourceInfo motion_vectors = {};
  // Reprojection basis: `latest` is the last valid publish, `previous` the last valid publish of an earlier present.
  // Both advance at most once per present, so a repeat eval in one present sees the same previous frame as the first.
  PublishedFrame latest = {};
  PublishedFrame previous = {};
  bool has_latest = false;
  bool has_previous = false;
  // Measurements of the last publish.
  float step_distance = 0.f;
  float step_angle = 0.f;
  float step_fov_change = 0.f;
  double clip_to_prev_error = 0.0;  // max |clip_to_prev_clip - identity|
  double round_trip_error = 0.0;    // max |clip_to_prev_clip * prev_clip_to_clip - identity|
  bool depth_inverted_matches = true;
  // Recording-scoped statistics: cleared when the report restarts (g_report.start_tick changes).
  uint64_t stats_start_tick = 0u;
  uint64_t reset_count = 0u;
  uint64_t cut_count = 0u;
  float max_step_distance = 0.f;
  float max_step_angle = 0.f;
  double max_clip_to_prev_error = 0.0;
  double max_round_trip_error = 0.0;
};

inline State g_camera;

inline void Publish(const Inputs& input) {
  State& state = g_camera;
  const bool debug_log = DebugLogOn();
  renodx::utils::dlss::temporal::FrameState frame = {};
  frame.frame_index = input.present_index;
  frame.render_width = input.render_width;
  frame.render_height = input.render_height;
  frame.jitter_offset = input.jitter_px;
  if (input.render_width > 0u && input.render_height > 0u) {
    frame.motion_vector_scale = {1.f / static_cast<float>(input.render_width),
                                 1.f / static_cast<float>(input.render_height)};
  }
  frame.camera_motion_included = true;

  Derived derived;
  const bool valid = Derive(input.view_proj, &derived);

  // Promote at most once per present: a repeat publish in the same present keeps `previous`, so it reprojects
  // against the same frame and cannot see its own view_proj as the previous one.
  const bool first_in_present = !state.has_latest || state.latest.present_index != input.present_index;
  if (first_in_present && state.has_latest) {
    state.previous = state.latest;
    state.has_previous = true;
  }

  if (debug_log && state.stats_start_tick != g_report.start_tick) {
    state.stats_start_tick = g_report.start_tick;
    state.reset_count = 0u;
    state.cut_count = 0u;
    state.max_step_distance = 0.f;
    state.max_step_angle = 0.f;
    state.max_clip_to_prev_error = 0.0;
    state.max_round_trip_error = 0.0;
  }

  float step_distance = 0.f;
  float step_angle = 0.f;
  float step_fov_change = 0.f;
  bool cut = false;
  if (valid && state.has_previous) {
    double distance_squared = 0.0;
    double cosine = 0.0;
    for (size_t i = 0u; i < 3u; ++i) {
      const double delta = static_cast<double>(derived.position[i]) - state.previous.position[i];
      distance_squared += delta * delta;
      cosine += static_cast<double>(derived.forward[i]) * state.previous.forward[i];
    }
    step_distance = static_cast<float>(std::sqrt(distance_squared));
    step_angle = static_cast<float>(std::acos(std::clamp(cosine, -1.0, 1.0)) * RADIANS_TO_DEGREES);
    if (state.previous.fov > 0.f) {
      step_fov_change = std::fabs(derived.fov - state.previous.fov) / state.previous.fov;
    }
    cut = step_distance > CUT_DISTANCE || step_angle > CUT_ANGLE_DEGREES || step_fov_change > CUT_FOV_RATIO;
  }

  // Reset causes in the plan's order: first frame, a gap in published presents, the DLAA's reset, a camera cut.
  bool reset = false;
  const char* reset_reason = "";
  if (!state.has_previous) {
    reset = true;
    reset_reason = "first frame";
  } else if (state.previous.present_index + 1u != input.present_index) {
    reset = true;
    reset_reason = "gap";
  } else if (input.ngx_reset) {
    reset = true;
    reset_reason = "dlaa reset";
  } else if (cut) {
    reset = true;
    reset_reason = "cut";
  } else if (!valid) {
    reset = true;
    reset_reason = "invalid";
  }

  frame.camera.right = derived.right;
  frame.camera.up = derived.up;
  frame.camera.forward = derived.forward;
  frame.camera.position = derived.position;
  frame.camera.valid = valid;
  frame.camera.position_valid = valid;
  frame.camera_view_to_clip = derived.view_to_clip;
  frame.clip_to_camera_view = derived.clip_to_view;
  frame.camera_fov = derived.fov;
  frame.camera_aspect_ratio = derived.aspect;
  frame.camera_near = derived.near_plane;
  frame.camera_far = derived.far_plane;
  frame.camera_matrices_valid = valid;
  frame.projection_valid = valid;
  frame.depth_inverted = derived.depth_inverted;
  frame.reset = reset;

  // clip_to_prev_clip needs a published previous frame; until one exists the pair is the identity.
  std::array<float, 16u> clip_to_prev = {};
  std::array<float, 16u> prev_to_clip = {};
  const bool reprojection_valid =
      state.has_previous
      && DeriveClipToPrev(state.previous.view_proj, input.view_proj, &clip_to_prev, &prev_to_clip);
  if (!reprojection_valid) {
    for (uint32_t i = 0u; i < 4u; ++i) {
      clip_to_prev[(4u * i) + i] = 1.f;
      prev_to_clip[(4u * i) + i] = 1.f;
    }
  }
  frame.clip_to_prev_clip = clip_to_prev;
  frame.prev_clip_to_clip = prev_to_clip;

  // Report measurements: how far the published pair is from the identity and from an exact round trip.
  double clip_to_prev_error = 0.0;
  double round_trip_error = 0.0;
  if (debug_log) {
    for (uint32_t r = 0u; r < 4u; ++r) {
      for (uint32_t c = 0u; c < 4u; ++c) {
        const double expected = (r == c) ? 1.0 : 0.0;
        clip_to_prev_error = std::max(clip_to_prev_error,
                                      std::fabs(static_cast<double>(clip_to_prev[(4u * r) + c]) - expected));
        double sum = 0.0;
        for (uint32_t k = 0u; k < 4u; ++k) {
          sum += static_cast<double>(clip_to_prev[(4u * r) + k]) * static_cast<double>(prev_to_clip[(4u * k) + c]);
        }
        round_trip_error = std::max(round_trip_error, std::fabs(sum - expected));
      }
    }
  }

  if (debug_log) {
    // A repeat publish in one present must not count the same reset or cut twice.
    if (first_in_present) {
      if (reset) {
        state.reset_count += 1u;
        RecordEvent("camera reset: %s distance=%.2f angle=%.1f fov=%.1f%%", reset_reason, step_distance, step_angle,
                    step_fov_change * 100.f);
      }
      if (cut) {
        state.cut_count += 1u;
      }
    }
    if (!state.published || state.frame.camera.valid != valid) {
      if (valid) {
        RecordEvent("camera valid");
      } else {
        RecordEvent("camera invalid: %s", derived.reason);
      }
    }
    state.max_step_distance = std::max(state.max_step_distance, step_distance);
    state.max_step_angle = std::max(state.max_step_angle, step_angle);
    state.max_clip_to_prev_error = std::max(state.max_clip_to_prev_error, clip_to_prev_error);
    state.max_round_trip_error = std::max(state.max_round_trip_error, round_trip_error);
  }

  state.frame = frame;
  state.published = true;
  state.reason = valid ? "" : derived.reason;
  state.depth = input.depth;
  state.motion_vectors = input.motion_vectors;
  state.step_distance = step_distance;
  state.step_angle = step_angle;
  state.step_fov_change = step_fov_change;
  state.clip_to_prev_error = clip_to_prev_error;
  state.round_trip_error = round_trip_error;
  state.depth_inverted_matches = derived.depth_inverted == input.expected_depth_inverted;
  if (valid) {
    state.latest = {
        .view_proj = input.view_proj,
        .present_index = input.present_index,
        .position = derived.position,
        .forward = derived.forward,
        .fov = derived.fov,
    };
    state.has_latest = true;
  }
}

// The report's "camera:" block. Called from presenter.hpp's ReportText, which already gates on the Debug Log.
inline std::string ReportText() {
  const State& state = g_camera;
  if (!state.published) {
    return "camera: not published\n";
  }
  const renodx::utils::dlss::temporal::FrameState& frame = state.frame;
  std::string text;
  char line[384];
  if (frame.camera.valid) {
    snprintf(line, sizeof(line), "camera: valid, frame %llu\n",
             static_cast<unsigned long long>(frame.frame_index));
  } else {
    snprintf(line, sizeof(line), "camera: invalid (%s), frame %llu\n", state.reason,
             static_cast<unsigned long long>(frame.frame_index));
  }
  text += line;
  snprintf(line, sizeof(line), "  eye (%.2f, %.2f, %.2f) forward (%.3f, %.3f, %.3f)\n", frame.camera.position[0],
           frame.camera.position[1], frame.camera.position[2], frame.camera.forward[0], frame.camera.forward[1],
           frame.camera.forward[2]);
  text += line;
  snprintf(line, sizeof(line), "  right (%.3f, %.3f, %.3f) up (%.3f, %.3f, %.3f)\n", frame.camera.right[0],
           frame.camera.right[1], frame.camera.right[2], frame.camera.up[0], frame.camera.up[1], frame.camera.up[2]);
  text += line;
  snprintf(line, sizeof(line), "  fov %.2f deg aspect %.4f near %.3f far %.1f depth_inverted %u (dlaa flag %s)\n",
           frame.camera_fov * static_cast<float>(RADIANS_TO_DEGREES), frame.camera_aspect_ratio, frame.camera_near, frame.camera_far,
           frame.depth_inverted ? 1u : 0u, state.depth_inverted_matches ? "matches" : "MISMATCH");
  text += line;
  snprintf(line, sizeof(line),
           "  jitter px (%.3f, %.3f); clip_to_prev |I| %.3e (max %.3e); round trip %.3e (max %.3e)\n",
           frame.jitter_offset[0], frame.jitter_offset[1], state.clip_to_prev_error, state.max_clip_to_prev_error,
           state.round_trip_error, state.max_round_trip_error);
  text += line;
  snprintf(line, sizeof(line),
           "  step %.3f u / %.2f deg / %.2f%%; max since recording %.3f u / %.2f deg; resets %llu cuts %llu\n",
           state.step_distance, state.step_angle, state.step_fov_change * 100.f, state.max_step_distance,
           state.max_step_angle, static_cast<unsigned long long>(state.reset_count),
           static_cast<unsigned long long>(state.cut_count));
  text += line;
  snprintf(line, sizeof(line), "  depth %ux%u format=%u; motion vectors %ux%u format=%u\n", state.depth.width,
           state.depth.height, state.depth.format, state.motion_vectors.width, state.motion_vectors.height,
           state.motion_vectors.format);
  text += line;
  return text;
}

}  // namespace senkiseki3::fg::camera
