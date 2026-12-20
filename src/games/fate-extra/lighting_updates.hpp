#pragma once

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <intrin.h>
#include <string>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <tracy/Tracy.hpp>
#endif

namespace fate_extra::lighting_updates {

using RebuildLighting = void(__fastcall*)(uint8_t* world);
using UpdateScene = void(__fastcall*)(uint8_t* component, void* scenes);
using StartBattle = void*(__fastcall*)(void* instance, void* argument);

struct State {
  RebuildLighting rebuild_lighting = nullptr;
  UpdateScene update_scene = nullptr;
  StartBattle start_battle = nullptr;
  const uint8_t* hide_map_return = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  std::atomic<uint32_t> battle_starts{0};
  DWORD thread_id = 0u;
  int32_t start_battle_depth = 0;
  uint8_t* pending_world = nullptr;
  uint8_t* batch_world = nullptr;
  uint8_t* batch_component = nullptr;
  uint32_t count = 0u;
  uint32_t skipped_count = 0u;
  uint32_t log_count = 0u;
};
inline State state;

inline constexpr std::array<int, 46> REBUILD_LIGHTING_PATTERN = {
    0x48, 0x89, 0x4C, 0x24, 0x08, 0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x8C, 0x24,
    0x30, 0x01, 0x00, 0x00, 0xE8, -1, -1, -1, -1, 0x48, 0x89, 0x44, 0x24, 0x48, 0x48, 0x8B, 0x44,
    0x24, 0x48, 0x48, 0x8B, 0x00, 0x48, 0x89, 0x84, 0x24, 0x98, 0x00, 0x00, 0x00,
};

inline constexpr std::array<int, 40> UPDATE_SCENE_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0x99, 0xA8, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xC2,
    0x48, 0x85, 0xDB, 0x0F, 0x84, -1, -1, -1, -1, 0x48, 0x8B, 0x9B, 0xA8, 0x01, 0x00, 0x00, 0x48,
    0x89, 0x5C, 0x24, 0x60, 0x48, 0x85, 0xDB,
};

inline constexpr std::array<int, 46> START_BATTLE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x8D, 0x6C, 0x24, 0xD9, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00, 0x45, 0x33, 0xED, 0x4C,
    0x8B, 0xFA, 0x44, 0x89, 0x6D, 0x67, 0x48, 0x8B, 0xF1, 0x48, 0x85, 0xD2, 0x0F, 0x84,
};

inline constexpr std::array<int, 20> HIDE_MAP_CALL_SITE_PATTERN = {
    0x49, 0x8B, 0xCF, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0xC8, 0xE8, -1, -1, -1, -1,
    0x83, 0x4F, 0x10, 0x08,
};

inline constexpr std::array<int, 35> REBUILD_COMPONENT_PATTERN = {
    0x0F, 0xB6, 0x81, 0x88, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9, 0x24, 0x03, 0x3C, 0x03, 0x75, 0x3F,
    0x48, 0x8B, 0x01, 0xFF, 0x90, 0x00, 0x03, 0x00, 0x00, 0x33, 0xD2, 0x48, 0x8B, 0xCB, 0xE8, -1,
    -1, -1, -1,
};

inline void RunRebuild(uint8_t* world) {
  if (options::batch_lighting_updates == 0.f || state.batch_world != nullptr) {
    state.rebuild_lighting(world);
    return;
  }
  state.thread_id = GetCurrentThreadId();
  state.batch_world = world;
  state.batch_component = nullptr;
  state.count = 0u;
#ifdef FATE_EXTRA_TRACY
  {
    ZoneScopedN("Rebuild lighting");
    state.rebuild_lighting(world);
    if (TracyIsConnected) {
      const std::string text = std::format("{} updates batched", state.count);
      ZoneText(text.data(), text.size());
    }
  }
#else
  state.rebuild_lighting(world);
#endif
  uint8_t* const component = state.batch_component;
  const uint32_t count = state.count;
  state.batch_world = nullptr;
  state.batch_component = nullptr;
  state.count = 0u;
  if (component == nullptr) return;
  state.update_scene(component, nullptr);
  if (state.log_count < 20u) {
    ++state.log_count;
    renodx::utils::log::i(std::format(
        "fate-extra lighting_updates: lighting rebuild: {} object updates sent as one", count));
  }
}

inline void* __fastcall HookStartBattle(void* instance, void* argument) {
  ++state.battle_starts;
  if (options::batch_lighting_updates == 0.f) {
    return state.start_battle(instance, argument);
  }
  state.thread_id = GetCurrentThreadId();
  ++state.start_battle_depth;
  void* const result = state.start_battle(instance, argument);
  --state.start_battle_depth;
  if (state.start_battle_depth == 0 && state.pending_world != nullptr) {
    uint8_t* const world = state.pending_world;
    state.pending_world = nullptr;
    RunRebuild(world);
  }
  return result;
}

inline void __fastcall HookRebuildLighting(uint8_t* world) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  const auto log_skipped = [&]() {
    ++state.skipped_count;
    if (state.log_count < 20u) {
      ++state.log_count;
      renodx::utils::log::i(
          "fate-extra lighting_updates: lighting rebuild skipped, a newer one follows");
    }
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      TracyMessage("Lighting rebuild skipped", sizeof("Lighting rebuild skipped") - 1);
    }
#endif
  };

  if (options::batch_lighting_updates != 0.f
      && state.start_battle_depth > 0
      && GetCurrentThreadId() == state.thread_id
      && return_address == state.hide_map_return) {
    if (state.pending_world != nullptr) {
      if (state.pending_world != world) {
        uint8_t* const pending = state.pending_world;
        state.pending_world = nullptr;
        RunRebuild(pending);
      } else {
        log_skipped();
      }
    }
    state.pending_world = world;
    return;
  }

  if (state.pending_world != nullptr && state.pending_world == world) {
    state.pending_world = nullptr;
    log_skipped();
  }
  RunRebuild(world);
}

inline void __fastcall HookUpdateScene(uint8_t* component, void* scenes) {
  if (state.batch_world != nullptr
      && GetCurrentThreadId() == state.thread_id
      && scenes == nullptr
      && component != nullptr) {
    uint8_t* world = nullptr;
    std::memcpy(&world, component + 0xA8, sizeof(world));
    if (world == state.batch_world) {
      state.batch_component = component;
      ++state.count;
      return;
    }
  }
  state.update_scene(component, scenes);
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
          "fate-extra lighting_updates: main module .text section is unavailable; Batch Lighting Updates unavailable.");
      return;
    }
    const uint8_t* const rebuild_lighting =
        pattern_scan::FindUniquePattern(text.begin, text.size, REBUILD_LIGHTING_PATTERN);
    const uint8_t* const update_scene =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_SCENE_PATTERN);
    const uint8_t* const start_battle =
        pattern_scan::FindUniquePattern(text.begin, text.size, START_BATTLE_PATTERN);
    const uint8_t* const hide_map_call_site =
        pattern_scan::FindUniquePattern(text.begin, text.size, HIDE_MAP_CALL_SITE_PATTERN);
    const uint8_t* const rebuild_component =
        pattern_scan::FindUniquePattern(text.begin, text.size, REBUILD_COMPONENT_PATTERN);
    if (rebuild_lighting == nullptr
        || update_scene == nullptr
        || start_battle == nullptr
        || hide_map_call_site == nullptr
        || rebuild_component == nullptr) {
      renodx::utils::log::w(
          "fate-extra lighting_updates: one or more patterns were not found; Batch Lighting Updates unavailable.");
      return;
    }

    const auto call_targets = [&](const uint8_t* match, std::size_t call_offset, const uint8_t* function) {
      const std::size_t match_offset = static_cast<std::size_t>(match - text.begin);
      if (match_offset + call_offset + 5u > text.size || match[call_offset] != 0xE8) {
        return false;
      }
      int32_t displacement = 0;
      std::memcpy(&displacement, match + call_offset + 1u, sizeof(displacement));
      const intptr_t target_offset =
          static_cast<intptr_t>(match_offset + call_offset + 5u) + displacement;
      return target_offset >= 0
             && static_cast<std::size_t>(target_offset)
                    == static_cast<std::size_t>(function - text.begin);
    };
    if (!call_targets(hide_map_call_site, 0x0Bu, rebuild_lighting)
        || !call_targets(rebuild_component, 0x1Eu, update_scene)) {
      renodx::utils::log::w(
          "fate-extra lighting_updates: call site checks do not match; Batch Lighting Updates unavailable.");
      return;
    }

    state.rebuild_lighting = reinterpret_cast<RebuildLighting>(const_cast<uint8_t*>(rebuild_lighting));
    state.update_scene = reinterpret_cast<UpdateScene>(const_cast<uint8_t*>(update_scene));
    state.start_battle = reinterpret_cast<StartBattle>(const_cast<uint8_t*>(start_battle));
    state.hide_map_return = hide_map_call_site + 0x10u;
  }

  if (state.rebuild_lighting == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.rebuild_lighting, &HookRebuildLighting),
        renodx::utils::detour::Function(&state.update_scene, &HookUpdateScene),
        renodx::utils::detour::Function(&state.start_battle, &HookStartBattle),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.rebuild_lighting = nullptr;
    state.update_scene = nullptr;
    state.start_battle = nullptr;
    state.hide_map_return = nullptr;
    state.thread_id = 0u;
    state.start_battle_depth = 0;
    state.pending_world = nullptr;
    state.batch_world = nullptr;
    state.batch_component = nullptr;
    state.count = 0u;
    state.skipped_count = 0u;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra lighting_updates: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.rebuild_lighting != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.rebuild_lighting, &HookRebuildLighting),
          renodx::utils::detour::Function(&state.update_scene, &HookUpdateScene),
          renodx::utils::detour::Function(&state.start_battle, &HookStartBattle),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra lighting_updates: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.thread_id = 0u;
  state.start_battle_depth = 0;
  state.pending_world = nullptr;
  state.batch_world = nullptr;
  state.batch_component = nullptr;
  state.count = 0u;
  state.skipped_count = 0u;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::lighting_updates
