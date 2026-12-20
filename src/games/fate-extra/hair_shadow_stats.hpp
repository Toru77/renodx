#pragma once

#ifdef FATE_EXTRA_TRACY

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <unordered_map>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./feedback_buffer.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./profiling.hpp"

namespace fate_extra::hair_shadow_stats {

using GetMeshElements = void(__fastcall*)(
    const uint8_t* proxy, const void* views, const void* view_family, bool selectable,
    uint32_t visibility_map, void* collector);
using InitDynamicShadows = void(__fastcall*)(
    void* renderer, void* command_list, void* index_buffer, void* vertex_buffer, void* read_buffer);

struct State {
  std::mutex mutex;
  GetMeshElements get_mesh_elements = nullptr;
  InitDynamicShadows init_dynamic_shadows = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool cleared = true;
  uint64_t frame_id = 0u;
  std::unordered_map<uint64_t, uint64_t> mesh_last_main_frame;
};
inline State state;

struct ViewState {
  uint64_t meshes = 0u;
  bool any_visible = false;
  double begin_ms = 0.0;
};
inline thread_local ViewState view = {};
inline thread_local bool in_dynamic_shadows = false;

inline constexpr std::array<int, 18> GET_MESH_ELEMENTS_PATTERN = {
    0x44, 0x88, 0x4C, 0x24, 0x20, 0x53, 0x56, 0x41, 0x55,
    0x41, 0x56, 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00,
};

inline constexpr std::array<int, 39> INIT_DYNAMIC_SHADOWS_PATTERN = {
    0x4C, 0x89, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x54,
    0x24, 0x10, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41,
    0x57, 0x48, 0x8D, 0x6C, 0x24, 0xE9, 0x48, 0x81, 0xEC, 0xC8, 0x00, 0x00, 0x00,
};

inline void BeginHairShadowView() {
  const auto start = std::chrono::steady_clock::now();
  view = {};
  view.begin_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
}

inline void EndHairShadowView() {
  const auto start = std::chrono::steady_clock::now();
  const uint64_t meshes = view.meshes;
  const bool any_visible = view.any_visible;
  const double begin_ms = view.begin_ms;
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  const std::unique_lock lock(profiling::frame_stats.mutex);
  auto& values = profiling::frame_stats.values;
  values.hair_shadow_views += 1u;
  if (meshes == 0u) {
    values.hair_shadow_views_empty += 1u;
  } else if (!any_visible) {
    values.hair_shadow_views_hidden += 1u;
  }
  values.hair_shadow_meshes += meshes;
  values.unchanged_work_count_ms += begin_ms + elapsed_ms;
}

inline void __fastcall HookGetMeshElements(
    const uint8_t* proxy, const void* views, const void* view_family, bool selectable,
    uint32_t visibility_map, void* collector) {
  if (options::count_unchanged_work == 0.f) {
    {
      const std::unique_lock lock(state.mutex);
      if (!state.cleared) {
        state.mesh_last_main_frame.clear();
        state.frame_id = 0u;
        state.cleared = true;
      }
    }
    state.get_mesh_elements(proxy, views, view_family, selectable, visibility_map, collector);
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  void* mesh_object = nullptr;
  if (proxy != nullptr) {
    std::memcpy(&mesh_object, proxy + 0x1C8, sizeof(mesh_object));
  }
  if (mesh_object != nullptr) {
    if (feedback_buffer::in_hair_shadow_view) {
      bool visible_in_last_frame = false;
      {
        const std::unique_lock lock(state.mutex);
        const auto it = state.mesh_last_main_frame.find(reinterpret_cast<uint64_t>(mesh_object));
        if (it != state.mesh_last_main_frame.end() && it->second + 1u >= state.frame_id) {
          visible_in_last_frame = true;
        }
      }
      ++view.meshes;
      if (visible_in_last_frame) {
        view.any_visible = true;
      }
    } else if (!in_dynamic_shadows) {
      const std::unique_lock lock(state.mutex);
      state.cleared = false;
      state.mesh_last_main_frame[reinterpret_cast<uint64_t>(mesh_object)] = state.frame_id;
      if (state.mesh_last_main_frame.size() > 65536u) {
        state.mesh_last_main_frame.clear();
      }
    }
  }
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  state.get_mesh_elements(proxy, views, view_family, selectable, visibility_map, collector);
  const std::unique_lock lock(profiling::frame_stats.mutex);
  profiling::frame_stats.values.unchanged_work_count_ms += elapsed_ms;
}

inline void __fastcall HookInitDynamicShadows(
    void* renderer, void* command_list, void* index_buffer, void* vertex_buffer, void* read_buffer) {
  if (options::count_unchanged_work == 0.f) {
    {
      const std::unique_lock lock(state.mutex);
      if (!state.cleared) {
        state.mesh_last_main_frame.clear();
        state.frame_id = 0u;
        state.cleared = true;
      }
    }
    state.init_dynamic_shadows(renderer, command_list, index_buffer, vertex_buffer, read_buffer);
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  {
    const std::unique_lock lock(state.mutex);
    state.cleared = false;
    ++state.frame_id;
  }
  const bool previous = in_dynamic_shadows;
  in_dynamic_shadows = true;
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  state.init_dynamic_shadows(renderer, command_list, index_buffer, vertex_buffer, read_buffer);
  in_dynamic_shadows = previous;
  const std::unique_lock lock(profiling::frame_stats.mutex);
  profiling::frame_stats.values.unchanged_work_count_ms += elapsed_ms;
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
          "fate-extra hair_shadow_stats: main module .text section is unavailable; hair shadow stats unavailable.");
      return;
    }
    const uint8_t* const get_mesh_elements =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_MESH_ELEMENTS_PATTERN);
    const uint8_t* const init_dynamic_shadows =
        pattern_scan::FindUniquePattern(text.begin, text.size, INIT_DYNAMIC_SHADOWS_PATTERN);
    if (get_mesh_elements == nullptr || init_dynamic_shadows == nullptr) {
      renodx::utils::log::w(
          "fate-extra hair_shadow_stats: one or more patterns were not found; hair shadow stats unavailable.");
      return;
    }
    state.get_mesh_elements = reinterpret_cast<GetMeshElements>(const_cast<uint8_t*>(get_mesh_elements));
    state.init_dynamic_shadows =
        reinterpret_cast<InitDynamicShadows>(const_cast<uint8_t*>(init_dynamic_shadows));
  }

  if (state.get_mesh_elements == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.get_mesh_elements, &HookGetMeshElements),
        renodx::utils::detour::Function(&state.init_dynamic_shadows, &HookInitDynamicShadows),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.get_mesh_elements = nullptr;
    state.init_dynamic_shadows = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra hair_shadow_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.get_mesh_elements != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.get_mesh_elements, &HookGetMeshElements),
          renodx::utils::detour::Function(&state.init_dynamic_shadows, &HookInitDynamicShadows),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra hair_shadow_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
  const std::unique_lock lock(state.mutex);
  state.mesh_last_main_frame.clear();
  state.frame_id = 0u;
  state.cleared = true;
}

}  // namespace fate_extra::hair_shadow_stats

#endif
