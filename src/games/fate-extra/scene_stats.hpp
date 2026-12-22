#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>
#include <vector>

#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::scene_stats {

using UpdateRenderScene = void(__fastcall*)(uint8_t* scene, void* commands, bool async);
using UpdateDistanceFieldAtlas = void(__fastcall*)(uint8_t* atlas, void* commands, int32_t limit);
using WaitForRenderThread = void(__fastcall*)(void* event, int32_t trigger, bool empty_tasks);

struct State {
  UpdateRenderScene update_render_scene = nullptr;
  UpdateDistanceFieldAtlas update_distance_field_atlas = nullptr;
  WaitForRenderThread wait_for_render_thread = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 55> UPDATE_RENDER_SCENE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x8D, 0xAC, 0x24, 0x50, 0xFC, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xB0, 0x04, 0x00, 0x00, 0x48,
    0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x85, 0xA0, 0x03, 0x00, 0x00, 0x48,
    0x8D, 0x81, 0x50, 0x2B, 0x00, 0x00,
};

inline constexpr std::array<int, 55> UPDATE_DISTANCE_FIELD_ATLAS_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x8D, 0xAC, 0x24, 0x20, 0xFE, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xE0, 0x02, 0x00, 0x00, 0x48,
    0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x85, 0xD0, 0x01, 0x00, 0x00, 0x48,
    0x8B, 0x81, 0xB0, 0x00, 0x00, 0x00,
};

inline constexpr std::array<int, 40> WAIT_FOR_RENDER_THREAD_PATTERN = {
    0x4C, 0x8B, 0xDC, 0x53, 0x55, 0x56, 0x57, 0x48, 0x81, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0x48, 0x8B,
    0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x84, 0x24, 0x80, 0x00, 0x00, 0x00, 0x4C,
    0x8B, 0x09, 0x33, 0xFF, 0x33, 0xC0, 0x41,
};

inline void __fastcall HookUpdateRenderScene(uint8_t* scene, void* commands, bool async) {
  if (!TracyIsConnected) {
    state.update_render_scene(scene, commands, async);
    return;
  }
  const auto set_count = [](const uint8_t* set) -> int32_t {
    int32_t number = 0;
    int32_t free = 0;
    std::memcpy(&number, set + 0x8, sizeof(number));
    std::memcpy(&free, set + 0x34, sizeof(free));
    return number - free;
  };
  const int32_t added = scene != nullptr ? set_count(scene + 0x2B00) : 0;
  const int32_t removed = scene != nullptr ? set_count(scene + 0x2B50) : 0;
  ZoneScopedN("Update render scene");
  const std::string text = std::format("added {}, removed {}", added, removed);
  ZoneText(text.data(), text.size());
  state.update_render_scene(scene, commands, async);
}

inline void __fastcall HookUpdateDistanceFieldAtlas(uint8_t* atlas, void* commands, int32_t limit) {
  if (!TracyIsConnected) {
    state.update_distance_field_atlas(atlas, commands, limit);
    return;
  }
  ZoneScopedN("Update distance field atlas");
  state.update_distance_field_atlas(atlas, commands, limit);
}

inline void __fastcall HookWaitForRenderThread(void* event, int32_t trigger, bool empty_tasks) {
  if (!TracyIsConnected) {
    state.wait_for_render_thread(event, trigger, empty_tasks);
    return;
  }
  ZoneScopedN("Wait for render thread");
  state.wait_for_render_thread(event, trigger, empty_tasks);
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
          "fate-extra scene_stats: main module .text section is unavailable; render scene stats unavailable.");
      return;
    }
    const uint8_t* const update_render_scene =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_RENDER_SCENE_PATTERN);
    if (update_render_scene == nullptr) {
      renodx::utils::log::w(
          "fate-extra scene_stats: update render scene pattern not found; Update render scene zone unavailable.");
    } else {
      state.update_render_scene =
          reinterpret_cast<UpdateRenderScene>(const_cast<uint8_t*>(update_render_scene));
    }
    const uint8_t* const update_distance_field_atlas =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_DISTANCE_FIELD_ATLAS_PATTERN);
    if (update_distance_field_atlas == nullptr) {
      renodx::utils::log::w(
          "fate-extra scene_stats: distance field atlas pattern not found; "
          "Update distance field atlas zone unavailable.");
    } else {
      state.update_distance_field_atlas = reinterpret_cast<UpdateDistanceFieldAtlas>(
          const_cast<uint8_t*>(update_distance_field_atlas));
    }
    const uint8_t* const wait_for_render_thread =
        pattern_scan::FindUniquePattern(text.begin, text.size, WAIT_FOR_RENDER_THREAD_PATTERN);
    if (wait_for_render_thread == nullptr) {
      renodx::utils::log::w(
          "fate-extra scene_stats: wait for render thread pattern not found; "
          "Wait for render thread zone unavailable.");
    } else {
      state.wait_for_render_thread =
          reinterpret_cast<WaitForRenderThread>(const_cast<uint8_t*>(wait_for_render_thread));
    }
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.update_render_scene != nullptr) {
    hooks.emplace_back(&state.update_render_scene, &HookUpdateRenderScene);
  }
  if (state.update_distance_field_atlas != nullptr) {
    hooks.emplace_back(&state.update_distance_field_atlas, &HookUpdateDistanceFieldAtlas);
  }
  if (state.wait_for_render_thread != nullptr) {
    hooks.emplace_back(&state.wait_for_render_thread, &HookWaitForRenderThread);
  }
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.update_render_scene = nullptr;
    state.update_distance_field_atlas = nullptr;
    state.wait_for_render_thread = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra scene_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    if (state.update_render_scene != nullptr) {
      hooks.emplace_back(&state.update_render_scene, &HookUpdateRenderScene);
    }
    if (state.update_distance_field_atlas != nullptr) {
      hooks.emplace_back(&state.update_distance_field_atlas, &HookUpdateDistanceFieldAtlas);
    }
    if (state.wait_for_render_thread != nullptr) {
      hooks.emplace_back(&state.wait_for_render_thread, &HookWaitForRenderThread);
    }
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra scene_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::scene_stats

#endif
