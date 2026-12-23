#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./check_reflections.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <cstdio>

#include "./tracy_zones.hpp"
#endif

namespace fate_extra::skip_hidden_reflections {

using namespace std::string_view_literals;

using InitViews = bool(__fastcall*)(uint8_t* renderer, void* graph_builder, uint32_t access, void* a4);
using GetViewFrustumBounds = void(__fastcall*)(void* frustum, const float* matrix, bool use_near_plane);

struct State {
  InitViews init_views = nullptr;
  GetViewFrustumBounds get_view_frustum_bounds = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 33> INIT_VIEWS_PATTERN = {
    0x41, 0x54, 0xB8, 0x20, 0x10, 0x00, 0x00, 0xE8, -1, -1, -1, -1, 0x48, 0x2B,
    0xE0, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x84,
    0x24, 0xC0, 0x0F, 0x00, 0x00,
};

inline constexpr std::array<int, 50> UPDATE_REFLECTION_VIEW_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8D, 0x99,
    0x80, 0x02, 0x00, 0x00, 0x48, 0x8B, 0xF9, 0x48, 0x8B, 0xCB, 0xE8, -1, -1, -1,
    -1, 0x48, 0x8D, 0x97, 0xC0, 0x03, 0x00, 0x00, 0x45, 0x33, 0xC0, 0x48, 0x8D,
    0x8F, 0x20, 0x0C, 0x00, 0x00, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<pattern_scan::ByteCheck, 3> INIT_VIEWS_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x77u, .bytes = "\x44\x39\xAF\xE8\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x90u, .bytes = "\x48\x8B\x8F\xE0\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x97u, .bytes = "\x48\x8D\x92\x60\x68\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> GET_VIEW_FRUSTUM_BOUNDS_CHECKS = {
    pattern_scan::ByteCheck{
        .offset = 0u,
        .bytes = "\x48\x83\xEC\x48\x44\x88\x44\x24\x20\x45\x33\xC9\x4C\x8D\x44\x24\x30"sv},
    pattern_scan::ByteCheck{.offset = 0x16u, .bytes = "\x48\x83\xC4\x48\xC3"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> PROXY_BOUNDS_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0xCEu, .bytes = "\x0F\x10\x03"sv},
};

// The margin covers small surface bumps, temporal jitter and screen-space effects near the edge.
inline constexpr float MARGIN = 0.15f;

inline bool __fastcall HookInitViews(
    uint8_t* renderer, void* graph_builder, uint32_t access, void* a4) {
  if (check_reflections::current_proxy == nullptr || check_reflections::current_plane == nullptr) {
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      ZoneScopedN("Init views");
      return state.init_views(renderer, graph_builder, access, a4);
    }
#endif
    return state.init_views(renderer, graph_builder, access, a4);
  }
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Prepare reflection");
#endif
  bool limited = false;
  if (options::skip_hidden_reflections != 0.f
      && renderer != nullptr
      && std::abs(check_reflections::current_plane[2]) <= 0.5f) {
    int32_t view_count = 0;
    std::memcpy(&view_count, renderer + 0xE8, sizeof(view_count));
    uint8_t* view_array = nullptr;
    std::memcpy(&view_array, renderer + 0xE0, sizeof(view_array));
    if (view_count >= 1 && view_count <= 8 && view_array != nullptr) {
      float mirror_bounds[6];
      std::memcpy(mirror_bounds, check_reflections::current_proxy, sizeof(mirror_bounds));
      for (int32_t view_index = 0; view_index < view_count; ++view_index) {
        uint8_t* const view = view_array + static_cast<std::size_t>(view_index) * 0x6860u;
        float matrix[4][4];
        std::memcpy(matrix, view + 0x3C0, sizeof(matrix));
        float min_x = FLT_MAX;
        float max_x = -FLT_MAX;
        float min_y = FLT_MAX;
        float max_y = -FLT_MAX;
        bool valid = true;
        for (int corner = 0; corner < 8; ++corner) {
          const float x = mirror_bounds[(corner & 1) != 0 ? 3 : 0];
          const float y = mirror_bounds[(corner & 2) != 0 ? 4 : 1];
          const float z = mirror_bounds[(corner & 4) != 0 ? 5 : 2];
          const float w = x * matrix[0][3] + y * matrix[1][3] + z * matrix[2][3] + matrix[3][3];
          if (!std::isfinite(w) || w <= 1.f) {
            valid = false;
            break;
          }
          const float ndc_x =
              (x * matrix[0][0] + y * matrix[1][0] + z * matrix[2][0] + matrix[3][0]) / w;
          const float ndc_y =
              (x * matrix[0][1] + y * matrix[1][1] + z * matrix[2][1] + matrix[3][1]) / w;
          if (!std::isfinite(ndc_x) || !std::isfinite(ndc_y)) {
            valid = false;
            break;
          }
          min_x = std::min(min_x, ndc_x);
          max_x = std::max(max_x, ndc_x);
          min_y = std::min(min_y, ndc_y);
          max_y = std::max(max_y, ndc_y);
        }
        if (!valid) continue;
        const float left = std::clamp(min_x - MARGIN, -1.f, 1.f);
        const float right = std::clamp(max_x + MARGIN, -1.f, 1.f);
        const float bottom = std::clamp(min_y - MARGIN, -1.f, 1.f);
        const float top = std::clamp(max_y + MARGIN, -1.f, 1.f);
        if (right - left < 0.01f || top - bottom < 0.01f) continue;
        const float center_x = (left + right) * 0.5f;
        const float half_x = (right - left) * 0.5f;
        const float center_y = (bottom + top) * 0.5f;
        const float half_y = (top - bottom) * 0.5f;
        alignas(16) float cropped[4][4];
        std::memcpy(cropped, matrix, sizeof(cropped));
        for (int row = 0; row < 4; ++row) {
          cropped[row][0] = (matrix[row][0] - center_x * matrix[row][3]) / half_x;
          cropped[row][1] = (matrix[row][1] - center_y * matrix[row][3]) / half_y;
        }
        state.get_view_frustum_bounds(view + 0xC20, &cropped[0][0], false);
        limited = true;
      }
    }
  }
  const bool result = state.init_views(renderer, graph_builder, access, a4);
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    float coverage = -1.f;
    int32_t view_count = 0;
    uint8_t* view_array = nullptr;
    if (renderer != nullptr) {
      std::memcpy(&view_count, renderer + 0xE8, sizeof(view_count));
      std::memcpy(&view_array, renderer + 0xE0, sizeof(view_array));
    }
    if (view_count >= 1 && view_array != nullptr) {
      float matrix[4][4];
      std::memcpy(matrix, view_array + 0x3C0, sizeof(matrix));
      float mirror_bounds[6];
      std::memcpy(mirror_bounds, check_reflections::current_proxy, sizeof(mirror_bounds));
      float min_x = FLT_MAX;
      float max_x = -FLT_MAX;
      float min_y = FLT_MAX;
      float max_y = -FLT_MAX;
      bool full_screen = false;
      bool valid = true;
      for (int corner = 0; corner < 8; ++corner) {
        const float x = mirror_bounds[(corner & 1) != 0 ? 3 : 0];
        const float y = mirror_bounds[(corner & 2) != 0 ? 4 : 1];
        const float z = mirror_bounds[(corner & 4) != 0 ? 5 : 2];
        const float w = x * matrix[0][3] + y * matrix[1][3] + z * matrix[2][3] + matrix[3][3];
        if (!std::isfinite(w)) {
          valid = false;
          break;
        }
        if (w <= 1.f) {
          full_screen = true;
          break;
        }
        const float ndc_x =
            (x * matrix[0][0] + y * matrix[1][0] + z * matrix[2][0] + matrix[3][0]) / w;
        const float ndc_y =
            (x * matrix[0][1] + y * matrix[1][1] + z * matrix[2][1] + matrix[3][1]) / w;
        if (!std::isfinite(ndc_x) || !std::isfinite(ndc_y)) {
          valid = false;
          break;
        }
        min_x = std::min(min_x, ndc_x);
        max_x = std::max(max_x, ndc_x);
        min_y = std::min(min_y, ndc_y);
        max_y = std::max(max_y, ndc_y);
      }
      if (valid) {
        if (full_screen) {
          coverage = 100.f;
        } else {
          const float left = std::clamp(min_x, -1.f, 1.f);
          const float right = std::clamp(max_x, -1.f, 1.f);
          const float bottom = std::clamp(min_y, -1.f, 1.f);
          const float top = std::clamp(max_y, -1.f, 1.f);
          coverage = (right - left) * (top - bottom) * 25.f;
        }
      }
    }
    int32_t visible_objects = -1;
    if (view_count >= 1 && view_array != nullptr && renderer != nullptr) {
      const uint8_t* scene = nullptr;
      std::memcpy(&scene, renderer + 8, sizeof(scene));
      if (scene != nullptr) {
        int32_t object_count = 0;
        std::memcpy(&object_count, scene + 0x1538, sizeof(object_count));
        const uint8_t* object_infos = nullptr;
        std::memcpy(&object_infos, scene + 0x1530, sizeof(object_infos));
        const uint8_t* bounds_array = nullptr;
        std::memcpy(&bounds_array, scene + 0x1560, sizeof(bounds_array));
        if (object_count >= 1 && object_count <= 200000
            && object_infos != nullptr && bounds_array != nullptr) {
          const uint8_t* const bit_array = view_array + 0x1750;
          const uint8_t* visible_bits = nullptr;
          std::memcpy(&visible_bits, bit_array + 0x10, sizeof(visible_bits));
          int32_t bit_count = 0;
          std::memcpy(&bit_count, bit_array + 0x18, sizeof(bit_count));
          if (bit_count >= object_count) {
            if (visible_bits == nullptr) {
              if (bit_count <= 128) visible_bits = bit_array;
            }
            if (visible_bits != nullptr) {
              int32_t count = 0;
              for (int32_t object_index = 0; object_index < object_count; ++object_index) {
                const std::size_t index = static_cast<std::size_t>(object_index);
                uint8_t visible_byte = 0u;
                std::memcpy(&visible_byte, visible_bits + (index >> 3), sizeof(visible_byte));
                if (((visible_byte >> (index & 7u)) & 1u) != 0u) ++count;
              }
              visible_objects = count;
            }
          }
        }
      }
    }
    char text[128];
    std::snprintf(text, sizeof(text), "%s, mirror %.0f%%, %d objects",
                  limited ? "limited" : "original", coverage, visible_objects);
    ZoneText(text, std::strlen(text));
  }
#endif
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
          "fate-extra skip_hidden_reflections: main module .text section is unavailable; Skip Hidden Reflection Objects unavailable.");
      return;
    }
    const uint8_t* const init_views =
        pattern_scan::FindUniquePattern(text.begin, text.size, INIT_VIEWS_PATTERN);
    if (init_views == nullptr) {
      renodx::utils::log::w(
          "fate-extra skip_hidden_reflections: init views pattern was not found; Skip Hidden Reflection Objects unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, init_views, INIT_VIEWS_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra skip_hidden_reflections: init views checks do not match; Skip Hidden Reflection Objects unavailable.");
      return;
    }
    const uint8_t* const update_reflection_view =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_REFLECTION_VIEW_PATTERN);
    if (update_reflection_view == nullptr) {
      renodx::utils::log::w(
          "fate-extra skip_hidden_reflections: update reflection view pattern was not found; Skip Hidden Reflection Objects unavailable.");
      return;
    }
    const uint8_t* const get_view_frustum_bounds =
        pattern_scan::ResolveCall(text, update_reflection_view + 0x2D);
    if (get_view_frustum_bounds == nullptr
        || !pattern_scan::MatchesAll(text, get_view_frustum_bounds, GET_VIEW_FRUSTUM_BOUNDS_CHECKS)
        || pattern_scan::ResolveCall(text, get_view_frustum_bounds + 0x11) == nullptr) {
      renodx::utils::log::w(
          "fate-extra skip_hidden_reflections: get view frustum bounds checks do not match; Skip Hidden Reflection Objects unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(
            text, check_reflections::state.draw_reflection_function, PROXY_BOUNDS_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra skip_hidden_reflections: reflection proxy bounds checks do not match; Skip Hidden Reflection Objects unavailable.");
      return;
    }
    state.init_views = reinterpret_cast<InitViews>(const_cast<uint8_t*>(init_views));
    state.get_view_frustum_bounds =
        reinterpret_cast<GetViewFrustumBounds>(const_cast<uint8_t*>(get_view_frustum_bounds));
  }

  if (state.init_views == nullptr || state.get_view_frustum_bounds == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.init_views, &HookInitViews),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.init_views = nullptr;
    state.get_view_frustum_bounds = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra skip_hidden_reflections: hook installation failed: ", error.what());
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
    renodx::utils::log::e("fate-extra skip_hidden_reflections: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::skip_hidden_reflections
