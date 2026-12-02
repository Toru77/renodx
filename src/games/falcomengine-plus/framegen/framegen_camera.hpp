#pragma once

// Frame generation M4a: the main camera for DLSS Frame Generation's constants, read on the CPU from the game's scene
// constant buffer (cb_scene, b0 of the lighting pass). Tracked buffers are copied when the game maps/unmaps or updates
// them; the latest contents become the frame's camera when the lighting pass binds the buffer.

#include <include/reshade.hpp>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <shared_mutex>

namespace falcom_framegen::camera {

// cb_scene is shared by Sora 1st, Sora 2nd and Kai for view c0, viewInv c4 and proj c8
// (customshaders/gtvbao/gtvbao_common.hlsl). prevViewProj is per game (customshaders/dof/dof_common.hlsli): c74 Sora 1st,
// c75 Sora 2nd, c85 Kai. Storage is HLSL column_major; the shaders use mul(row_vector, M).
inline constexpr uint32_t VIEW_REGISTER = 0u;
inline constexpr uint32_t VIEW_INV_REGISTER = 4u;
inline constexpr uint32_t PROJ_REGISTER = 8u;
// Enough floats for Kai's prevViewProj (c85..c88).
inline constexpr size_t SCENE_FLOAT_LIMIT = 96u * 4u;
inline constexpr size_t TRACKED_BUFFER_LIMIT = 8u;

using Matrix = std::array<std::array<float, 4>, 4>;  // [row][column], row-vector convention (DirectX, as Streamline uses)
inline constexpr Matrix IDENTITY = {{{1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 1.f, 0.f}, {0.f, 0.f, 0.f, 1.f}}};

// One frame's camera. Matrices exclude the TAA jitter, which is kept in clip units.
struct Constants {
  bool fresh = false;  // promoted since the presenter last took it
  Matrix view_to_clip = IDENTITY;
  Matrix clip_to_view = IDENTITY;
  Matrix clip_to_prev_clip = IDENTITY;
  Matrix prev_clip_to_clip = IDENTITY;
  float jitter_x_clip = 0.f;
  float jitter_y_clip = 0.f;
  std::array<float, 3> position = {};
  std::array<float, 3> right = {};
  std::array<float, 3> up = {};
  std::array<float, 3> forward = {};
  float near_plane = 0.f;
  float far_plane = 0.f;
  float fov_y = 0.f;
  float aspect = 0.f;
  bool depth_inverted = false;
};

struct State {
  std::shared_mutex mutex;
  int32_t prev_view_proj_register = -1;  // set per game at attach; -1 = no camera for this game
  std::array<uint64_t, TRACKED_BUFFER_LIMIT> tracked_buffers = {};
  std::array<size_t, TRACKED_BUFFER_LIMIT> tracked_floats = {};  // buffer size in floats, capped
  std::array<std::array<float, SCENE_FLOAT_LIMIT>, TRACKED_BUFFER_LIMIT> contents = {};
  std::array<size_t, TRACKED_BUFFER_LIMIT> content_floats = {};
  uint64_t mapped_buffer = 0u;
  void* mapped_data = nullptr;
  size_t mapped_floats = 0u;
  Constants current;
  uint64_t promotions = 0u;
  uint64_t rejected = 0u;
  uint64_t lighting_binds = 0u;
  std::array<uint64_t, TRACKED_BUFFER_LIMIT> map_counts = {};
  std::array<uint64_t, TRACKED_BUFFER_LIMIT> update_counts = {};
  const char* last_reason = "no lighting bind yet";
};

inline State g_state;
// Number of tracked buffers; the buffer hooks return at once while it is zero.
inline std::atomic<size_t> g_tracked_count{0u};

// Index of a tracked buffer, or TRACKED_BUFFER_LIMIT. Caller holds g_state.mutex.
inline size_t TrackedIndex(uint64_t buffer) {
  const size_t count = g_tracked_count.load(std::memory_order_relaxed);
  for (size_t index = 0u; index < count; ++index) {
    if (g_state.tracked_buffers[index] == buffer) return index;
  }
  return TRACKED_BUFFER_LIMIT;
}

inline void OnMapBufferRegion(reshade::api::device*, reshade::api::resource resource, uint64_t offset, uint64_t size,
                              reshade::api::map_access access, void** data) {
  if (g_tracked_count.load(std::memory_order_relaxed) == 0u || offset != 0u || data == nullptr || *data == nullptr
      || access == reshade::api::map_access::read_only) {
    return;
  }
  const std::unique_lock lock(g_state.mutex);
  const size_t index = TrackedIndex(resource.handle);
  if (index == TRACKED_BUFFER_LIMIT) return;
  g_state.mapped_buffer = resource.handle;
  g_state.mapped_data = *data;
  g_state.mapped_floats = std::min<size_t>(static_cast<size_t>(std::min<uint64_t>(size, SIZE_MAX)) / sizeof(float),
                                           g_state.tracked_floats[index]);
}

inline void OnUnmapBufferRegion(reshade::api::device*, reshade::api::resource resource) {
  if (g_tracked_count.load(std::memory_order_relaxed) == 0u) return;
  const std::unique_lock lock(g_state.mutex);
  if (g_state.mapped_data == nullptr || g_state.mapped_buffer != resource.handle) return;
  const size_t index = TrackedIndex(resource.handle);
  if (index != TRACKED_BUFFER_LIMIT) {
    std::memcpy(g_state.contents[index].data(), g_state.mapped_data, g_state.mapped_floats * sizeof(float));
    g_state.content_floats[index] = g_state.mapped_floats;
    g_state.map_counts[index] += 1u;
  }
  g_state.mapped_buffer = 0u;
  g_state.mapped_data = nullptr;
  g_state.mapped_floats = 0u;
}

inline bool OnUpdateBufferRegion(reshade::api::device*, const void* data, reshade::api::resource dest, uint64_t dest_offset,
                                 uint64_t size) {
  if (g_tracked_count.load(std::memory_order_relaxed) == 0u || dest_offset != 0u || data == nullptr) return false;
  const std::unique_lock lock(g_state.mutex);
  const size_t index = TrackedIndex(dest.handle);
  if (index == TRACKED_BUFFER_LIMIT) return false;
  const size_t floats = std::min<size_t>(static_cast<size_t>(std::min<uint64_t>(size, SIZE_MAX)) / sizeof(float),
                                         g_state.tracked_floats[index]);
  std::memcpy(g_state.contents[index].data(), data, floats * sizeof(float));
  g_state.content_floats[index] = floats;
  g_state.update_counts[index] += 1u;
  return false;
}

// Called by addon.cpp at the lighting draw's depth bind (the lighting pixel shader is bound then) with the b0 buffer the
// context holds: cb_scene as that draw uses it. buffer 0 = no b0 bound. An unknown buffer is tracked from now on (its
// contents arrive with the game's next update); a tracked one's latest contents become the frame's camera.
inline void OnLightingSceneCb(uint64_t buffer, uint64_t buffer_size) {
  const std::unique_lock lock(g_state.mutex);
  g_state.lighting_binds += 1u;
  if (buffer == 0u) {
    g_state.last_reason = "lighting pass has no b0";
    return;
  }
  if (g_state.prev_view_proj_register < 0) {
    g_state.last_reason = "no camera layout for this game";
    return;
  }
  const size_t index = TrackedIndex(buffer);
  if (index == TRACKED_BUFFER_LIMIT) {
    const size_t count = g_tracked_count.load(std::memory_order_relaxed);
    g_state.last_reason = "tracked buffer limit reached";
    if (count == TRACKED_BUFFER_LIMIT) return;
    g_state.tracked_buffers[count] = buffer;
    g_state.tracked_floats[count] =
        std::min<size_t>(static_cast<size_t>(std::min<uint64_t>(buffer_size, SIZE_MAX)) / sizeof(float), SCENE_FLOAT_LIMIT);
    g_state.content_floats[count] = 0u;
    g_tracked_count.store(count + 1u, std::memory_order_relaxed);
    g_state.last_reason = "tracking a new cb_scene buffer";
    return;
  }
  const auto prev_register = static_cast<uint32_t>(g_state.prev_view_proj_register);
  const auto& floats = g_state.contents[index];
  if (g_state.content_floats[index] < (prev_register + 4u) * 4u) {
    g_state.rejected += 1u;
    g_state.last_reason = "cb_scene contents not captured (no Map or Update seen)";
    return;
  }
  const auto load_matrix = [&floats](uint32_t first_register) {
    Matrix matrix = {};
    for (uint32_t row = 0u; row < 4u; ++row) {
      for (uint32_t column = 0u; column < 4u; ++column) {
        matrix[row][column] = floats[(first_register + column) * 4u + row];
      }
    }
    return matrix;
  };
  const auto multiply = [](const Matrix& left, const Matrix& right) {
    Matrix product = {};
    for (uint32_t row = 0u; row < 4u; ++row) {
      for (uint32_t column = 0u; column < 4u; ++column) {
        for (uint32_t inner = 0u; inner < 4u; ++inner) {
          product[row][column] += left[row][inner] * right[inner][column];
        }
      }
    }
    return product;
  };
  // Gauss-Jordan with partial pivoting; false for a singular matrix.
  const auto invert = [](const Matrix& matrix, Matrix* inverse) {
    Matrix work = matrix;
    *inverse = IDENTITY;
    for (uint32_t column = 0u; column < 4u; ++column) {
      uint32_t pivot = column;
      for (uint32_t row = column + 1u; row < 4u; ++row) {
        if (std::abs(work[row][column]) > std::abs(work[pivot][column])) pivot = row;
      }
      if (std::abs(work[pivot][column]) < 1e-12f) return false;
      std::swap(work[pivot], work[column]);
      std::swap((*inverse)[pivot], (*inverse)[column]);
      const float scale = 1.f / work[column][column];
      for (uint32_t index = 0u; index < 4u; ++index) {
        work[column][index] *= scale;
        (*inverse)[column][index] *= scale;
      }
      for (uint32_t row = 0u; row < 4u; ++row) {
        if (row == column) continue;
        const float factor = work[row][column];
        for (uint32_t index = 0u; index < 4u; ++index) {
          work[row][index] -= factor * work[column][index];
          (*inverse)[row][index] -= factor * (*inverse)[column][index];
        }
      }
    }
    return true;
  };
  const Matrix view = load_matrix(VIEW_REGISTER);
  const Matrix view_inv = load_matrix(VIEW_INV_REGISTER);
  const Matrix projection = load_matrix(PROJ_REGISTER);
  const Matrix prev_view_proj = load_matrix(prev_register);
  Constants frame;
  // TAA jitter sits in the projection's third row (clip.xy += view_z * jitter); the constants exclude it.
  frame.jitter_x_clip = projection[2][0];
  frame.jitter_y_clip = projection[2][1];
  Matrix projection_unjittered = projection;
  projection_unjittered[2][0] = 0.f;
  projection_unjittered[2][1] = 0.f;
  // ndc_z = a + b / view_z; a ~ 1 for standard depth, ~ 0 for inverted depth (the games' DLSS init reports inverted).
  const float w_scale = projection[2][3];
  const float a = projection[2][2] / w_scale;
  const float b = projection[3][2] / w_scale;
  frame.depth_inverted = std::abs(a) < 0.5f;
  if (frame.depth_inverted) {
    frame.near_plane = std::abs(b / (1.f - a));
    frame.far_plane = (std::abs(a) < 1e-7f ? 100000.f : std::abs(b / a));
  } else {
    frame.near_plane = std::abs(b / a);
    frame.far_plane = std::abs(b / (1.f - a));
  }
  frame.fov_y = 2.f * std::atan(1.f / std::abs(projection[1][1]));
  frame.aspect = std::abs(projection[1][1] / projection[0][0]);
  const Matrix view_proj = multiply(view, projection_unjittered);
  Matrix view_proj_inv = IDENTITY;
  bool valid = invert(view_proj, &view_proj_inv);
  frame.view_to_clip = projection_unjittered;
  valid = valid && invert(projection_unjittered, &frame.clip_to_view);
  frame.clip_to_prev_clip = multiply(view_proj_inv, prev_view_proj);
  valid = valid && invert(frame.clip_to_prev_clip, &frame.prev_clip_to_clip);
  for (uint32_t axis = 0u; axis < 3u; ++axis) {
    frame.right[axis] = view_inv[0][axis];
    frame.up[axis] = view_inv[1][axis];
    frame.forward[axis] = view_inv[2][axis];
    frame.position[axis] = view_inv[3][axis];
  }
  valid = valid && std::abs(w_scale) > 0.5f && std::isfinite(frame.near_plane) && std::isfinite(frame.far_plane)
          && std::isfinite(frame.fov_y) && frame.near_plane > 0.f && frame.far_plane > frame.near_plane;
  if (!valid) {
    g_state.rejected += 1u;
    g_state.last_reason = "camera matrices invalid";
    return;
  }
  frame.fresh = true;
  g_state.current = frame;
  g_state.promotions += 1u;
  g_state.last_reason = "promoted";
}

}  // namespace falcom_framegen::camera
