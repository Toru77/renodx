#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>

#include <include/reshade.hpp>
#include <tracy/Tracy.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::reflection_stats {

using InitViews = bool(__fastcall*)(uint8_t* renderer, void* graph_builder, uint32_t access, void* a4);

struct State {
  InitViews init_views = nullptr;
  const uint8_t* get_skinned_mesh_elements = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline const uint8_t* current_proxy = nullptr;
inline const float* current_plane = nullptr;

inline constexpr std::array<int, 33> INIT_VIEWS_PATTERN = {
    0x41, 0x54, 0xB8, 0x20, 0x10, 0x00, 0x00, 0xE8, -1, -1, -1, -1, 0x48, 0x2B,
    0xE0, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x84,
    0x24, 0xC0, 0x0F, 0x00, 0x00,
};

inline constexpr std::array<int, 32> GET_SKINNED_MESH_ELEMENTS_PATTERN = {
    0x48, 0x83, 0xEC, 0x38, 0x48, 0x8B, 0x44, 0x24, 0x60, 0x48, 0x89, 0x44, 0x24, 0x28, 0x44, 0x89,
    0x4C, 0x24, 0x20, 0x41, 0xB1, 0x01, 0xE8, 0x65, 0x0D, 0x00, 0x00, 0x48, 0x83, 0xC4, 0x38, 0xC3,
};

inline bool __fastcall HookInitViews(
    uint8_t* renderer, void* graph_builder, uint32_t access, void* a4) {
  if (current_proxy == nullptr) {
    return state.init_views(renderer, graph_builder, access, a4);
  }
  ZoneScopedN("Prepare reflection");
  const bool result = state.init_views(renderer, graph_builder, access, a4);
  if (current_plane == nullptr || !TracyIsConnected) return result;

  const std::string text = [&]() -> std::string {
    if (renderer == nullptr) return "unreadable";

    int32_t view_count = 0;
    std::memcpy(&view_count, renderer + 0xE8, sizeof(view_count));
    if (view_count < 1) return "unreadable";
    const uint8_t* view_array = nullptr;
    std::memcpy(&view_array, renderer + 0xE0, sizeof(view_array));
    if (view_array == nullptr) return "unreadable";
    const uint8_t* const view = view_array;

    const uint8_t* scene = nullptr;
    std::memcpy(&scene, renderer + 8, sizeof(scene));
    if (scene == nullptr) return "unreadable";
    int32_t object_count = 0;
    std::memcpy(&object_count, scene + 0x1538, sizeof(object_count));
    if (object_count < 1 || object_count > 200000) return "unreadable";
    const uint8_t* object_infos = nullptr;
    std::memcpy(&object_infos, scene + 0x1530, sizeof(object_infos));
    if (object_infos == nullptr) return "unreadable";
    const uint8_t* bounds_array = nullptr;
    std::memcpy(&bounds_array, scene + 0x1560, sizeof(bounds_array));
    if (bounds_array == nullptr) return "unreadable";

    const uint8_t* const bit_array = view + 0x1750;
    const uint8_t* visible_bits = nullptr;
    std::memcpy(&visible_bits, bit_array + 0x10, sizeof(visible_bits));
    int32_t bit_count = 0;
    std::memcpy(&bit_count, bit_array + 0x18, sizeof(bit_count));
    if (bit_count < object_count) return "unreadable";
    if (visible_bits == nullptr) {
      if (bit_count > 128) return "unreadable";
      visible_bits = bit_array;
    }

    float matrix[4][4];
    std::memcpy(matrix, view + 0x3C0, sizeof(matrix));
    int32_t frustum_planes = 0;
    std::memcpy(&frustum_planes, view + 0xC20 + 8, sizeof(frustum_planes));
    float mirror_bounds[6];
    std::memcpy(mirror_bounds, current_proxy, sizeof(mirror_bounds));
    float plane[4];
    std::memcpy(plane, current_plane, sizeof(plane));

    float left = -1.f;
    float right = 1.f;
    float bottom = -1.f;
    float top = 1.f;
    bool full_screen = false;
    float min_x = FLT_MAX;
    float max_x = -FLT_MAX;
    float min_y = FLT_MAX;
    float max_y = -FLT_MAX;
    for (int corner = 0; corner < 8; ++corner) {
      const float x = mirror_bounds[(corner & 1) != 0 ? 3 : 0];
      const float y = mirror_bounds[(corner & 2) != 0 ? 4 : 1];
      const float z = mirror_bounds[(corner & 4) != 0 ? 5 : 2];
      const float w = x * matrix[0][3] + y * matrix[1][3] + z * matrix[2][3] + matrix[3][3];
      if (w <= 1.f) {
        full_screen = true;
        break;
      }
      const float ndc_x =
          (x * matrix[0][0] + y * matrix[1][0] + z * matrix[2][0] + matrix[3][0]) / w;
      const float ndc_y =
          (x * matrix[0][1] + y * matrix[1][1] + z * matrix[2][1] + matrix[3][1]) / w;
      min_x = std::min(min_x, ndc_x);
      max_x = std::max(max_x, ndc_x);
      min_y = std::min(min_y, ndc_y);
      max_y = std::max(max_y, ndc_y);
    }
    if (!full_screen) {
      left = std::clamp(min_x, -1.f, 1.f);
      right = std::clamp(max_x, -1.f, 1.f);
      bottom = std::clamp(min_y, -1.f, 1.f);
      top = std::clamp(max_y, -1.f, 1.f);
    }
    const float coverage = (right - left) * (top - bottom) * 25.f;
    left = std::clamp(left - 0.1f, -1.f, 1.f);
    right = std::clamp(right + 0.1f, -1.f, 1.f);
    bottom = std::clamp(bottom - 0.1f, -1.f, 1.f);
    top = std::clamp(top + 0.1f, -1.f, 1.f);

    int32_t visible_count = 0;
    int32_t skinned_count = 0;
    int32_t behind_count = 0;
    int32_t outside_count = 0;
    int32_t not_needed_count = 0;
    int32_t skinned_not_needed_count = 0;
    for (int32_t object_index = 0; object_index < object_count; ++object_index) {
      const std::size_t index = static_cast<std::size_t>(object_index);
      uint8_t visible_byte = 0u;
      std::memcpy(&visible_byte, visible_bits + (index >> 3), sizeof(visible_byte));
      if (((visible_byte >> (index & 7u)) & 1u) == 0u) continue;
      ++visible_count;

      const uint8_t* object_info = nullptr;
      std::memcpy(&object_info, object_infos + index * sizeof(object_info), sizeof(object_info));
      if (object_info == nullptr) return "unreadable";
      const uint8_t* object_proxy = nullptr;
      std::memcpy(&object_proxy, object_info + 8, sizeof(object_proxy));
      if (object_proxy == nullptr) return "unreadable";
      const uint8_t* vtable = nullptr;
      std::memcpy(&vtable, object_proxy, sizeof(vtable));
      if (vtable == nullptr) return "unreadable";
      const uint8_t* function = nullptr;
      std::memcpy(&function, vtable + 0x58, sizeof(function));
      const bool skinned = function == state.get_skinned_mesh_elements;

      float object_bounds[6];
      std::memcpy(object_bounds, bounds_array + index * 40u, sizeof(object_bounds));
      bool behind = true;
      bool outside_left = true;
      bool outside_right = true;
      bool outside_bottom = true;
      bool outside_top = true;
      for (int corner = 0; corner < 8; ++corner) {
        const float x = object_bounds[0] + ((corner & 1) != 0 ? object_bounds[3] : -object_bounds[3]);
        const float y = object_bounds[1] + ((corner & 2) != 0 ? object_bounds[4] : -object_bounds[4]);
        const float z = object_bounds[2] + ((corner & 4) != 0 ? object_bounds[5] : -object_bounds[5]);
        const float plane_distance = plane[0] * x + plane[1] * y + plane[2] * z - plane[3];
        behind = behind && (plane_distance < 0.f);
        const float clip_x = x * matrix[0][0] + y * matrix[1][0] + z * matrix[2][0] + matrix[3][0];
        const float clip_y = x * matrix[0][1] + y * matrix[1][1] + z * matrix[2][1] + matrix[3][1];
        const float clip_w = x * matrix[0][3] + y * matrix[1][3] + z * matrix[2][3] + matrix[3][3];
        outside_left = outside_left && (clip_x < (left * clip_w));
        outside_right = outside_right && (clip_x > (right * clip_w));
        outside_bottom = outside_bottom && (clip_y < (bottom * clip_w));
        outside_top = outside_top && (clip_y > (top * clip_w));
      }
      const bool outside = outside_left || outside_right || outside_bottom || outside_top;
      if (skinned) ++skinned_count;
      if (behind) ++behind_count;
      if (outside) ++outside_count;
      if (behind || outside) {
        ++not_needed_count;
        if (skinned) ++skinned_not_needed_count;
      }
    }
    return std::format(
        "mirror {:.0f}%, {} objects ({} skinned), behind {} outside {}, not needed {} ({} skinned), frustum planes {}",
        coverage, visible_count, skinned_count, behind_count, outside_count, not_needed_count,
        skinned_not_needed_count, frustum_planes);
  }();
  ZoneText(text.data(), text.size());
  return result;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra reflection_stats: main module .text section is unavailable; reflection measurement unavailable.");
      return;
    }
    const uint8_t* const init_views =
        pattern_scan::FindUniquePattern(text.begin, text.size, INIT_VIEWS_PATTERN);
    if (init_views == nullptr) {
      renodx::utils::log::w(
          "fate-extra reflection_stats: init views pattern was not found; reflection measurement unavailable.");
      return;
    }
    const uint8_t* const get_skinned_mesh_elements =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_SKINNED_MESH_ELEMENTS_PATTERN);
    if (get_skinned_mesh_elements == nullptr) {
      renodx::utils::log::w(
          "fate-extra reflection_stats: skinned mesh pattern was not found; reflection measurement unavailable.");
      return;
    }
    state.init_views = reinterpret_cast<InitViews>(const_cast<uint8_t*>(init_views));
    state.get_skinned_mesh_elements = get_skinned_mesh_elements;
  }

  if (state.init_views == nullptr || state.get_skinned_mesh_elements == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.init_views, &HookInitViews),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.init_views = nullptr;
    state.get_skinned_mesh_elements = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra reflection_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.init_views != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.init_views, &HookInitViews),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra reflection_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::reflection_stats

#endif
