#pragma once

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <intrin.h>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <tracy/Tracy.hpp>
#endif

namespace fate_extra::lighting_updates {

using RebuildLighting = void(__fastcall*)(uint8_t* world);
using UpdateScene = void(__fastcall*)(uint8_t* component, void* scenes);
using StartBattle = void*(__fastcall*)(void* instance, void* argument);
using SendRenderState = void(__fastcall*)(uint8_t* world);
#ifdef FATE_EXTRA_TRACY
using LightDataLookup = void*(__fastcall*)(uint8_t* component, uint8_t* lod, bool check);
using GetActiveMap = uint8_t*(__fastcall*)(uint8_t* world);

struct LightDataKey {
  uint8_t* lod = nullptr;
  bool check = false;
  bool operator==(const LightDataKey& other) const = default;
};

struct LightDataKeyHash {
  std::size_t operator()(const LightDataKey& key) const {
    return static_cast<std::size_t>(reinterpret_cast<uintptr_t>(key.lod))
           ^ (key.check ? static_cast<std::size_t>(0x9E3779B97F4A7C15ull) : 0u);
  }
};
#endif

struct State {
  RebuildLighting rebuild_lighting = nullptr;
  UpdateScene update_scene = nullptr;
  StartBattle start_battle = nullptr;
  SendRenderState send_render_state = nullptr;
  const uint8_t* hide_map_return = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  std::atomic<uint32_t> battle_starts{0};
  DWORD thread_id = 0u;
  uint8_t* pending_world = nullptr;
  uint8_t* batch_world = nullptr;
  uint8_t* batch_component = nullptr;
#ifdef FATE_EXTRA_TRACY
  LightDataLookup light_data_lookup = nullptr;
  GetActiveMap get_active_map = nullptr;
  bool light_data_rebuilding = false;
  uint32_t light_data_same = 0u;
  uint32_t light_data_changed = 0u;
  uint32_t light_data_new = 0u;
  uint8_t* last_active_map = nullptr;
  std::shared_mutex light_data_mutex;
  std::unordered_map<LightDataKey, void*, LightDataKeyHash> light_data_results;
  uint32_t count = 0u;
#endif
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

inline constexpr std::array<int, 48> SEND_RENDER_STATE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x48, 0x8D, 0x6C, 0x24,
    0x90, 0x48, 0x81, 0xEC, 0x70, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48,
    0x33, 0xC4, 0x48, 0x89, 0x45, 0x60, 0x48, 0x8B, 0xF1, 0x48, 0x8D, 0x0D, -1, -1, -1, -1,
};

inline constexpr std::array<int, 35> REBUILD_COMPONENT_PATTERN = {
    0x0F, 0xB6, 0x81, 0x88, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9, 0x24, 0x03, 0x3C, 0x03, 0x75, 0x3F,
    0x48, 0x8B, 0x01, 0xFF, 0x90, 0x00, 0x03, 0x00, 0x00, 0x33, 0xD2, 0x48, 0x8B, 0xCB, 0xE8, -1,
    -1, -1, -1,
};

#ifdef FATE_EXTRA_TRACY
inline constexpr std::array<int, 42> LIGHT_DATA_LOOKUP_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24,
    0x18, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9, 0x41, 0x0F, 0xB6, 0xE8, 0x48,
    0x8B, 0x89, 0x40, 0x05, 0x00, 0x00, 0x48, 0x8B, 0xFA, 0x48, 0x85, 0xC9, 0x0F, 0x84,
};
#endif

inline void RunRebuild(uint8_t* world) {
  if (options::batch_lighting_updates == 0.f || state.batch_world != nullptr) {
    state.rebuild_lighting(world);
    return;
  }
  state.thread_id = GetCurrentThreadId();
  state.batch_world = world;
  state.batch_component = nullptr;
#ifdef FATE_EXTRA_TRACY
  state.count = 0u;
  {
    ZoneScopedN("Rebuild lighting");
    {
      std::lock_guard<std::shared_mutex> lock(state.light_data_mutex);
      state.light_data_rebuilding = true;
      state.light_data_same = 0u;
      state.light_data_changed = 0u;
      state.light_data_new = 0u;
    }
    state.rebuild_lighting(world);
    uint8_t* const active_map = (state.get_active_map != nullptr ? state.get_active_map(world) : nullptr);
    uint32_t same = 0u;
    uint32_t changed = 0u;
    uint32_t new_count = 0u;
    bool active_map_changed = false;
    {
      std::lock_guard<std::shared_mutex> lock(state.light_data_mutex);
      state.light_data_rebuilding = false;
      same = state.light_data_same;
      changed = state.light_data_changed;
      new_count = state.light_data_new;
      if (state.get_active_map != nullptr) {
        active_map_changed = active_map != state.last_active_map;
        state.last_active_map = active_map;
      }
    }
    if (TracyIsConnected) {
      const std::string text = std::format(
          "{} updates batched, light data: {} same, {} changed, {} new, active map {}",
          state.count, same, changed, new_count, (active_map_changed ? "changed" : "same"));
      ZoneText(text.data(), text.size());
    }
  }
#else
  state.rebuild_lighting(world);
#endif
  uint8_t* const component = state.batch_component;
  state.batch_world = nullptr;
  state.batch_component = nullptr;
#ifdef FATE_EXTRA_TRACY
  state.count = 0u;
#endif
  if (component == nullptr) return;
  state.update_scene(component, nullptr);
}

inline void* __fastcall HookStartBattle(void* instance, void* argument) {
  ++state.battle_starts;
  return state.start_battle(instance, argument);
}

inline void __fastcall HookRebuildLighting(uint8_t* world) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  if (options::batch_lighting_updates != 0.f && return_address == state.hide_map_return) {
    if (state.pending_world == nullptr) {
      state.pending_world = world;
      state.thread_id = GetCurrentThreadId();
      return;
    }
    if (state.pending_world == world) {
#ifdef FATE_EXTRA_TRACY
      if (TracyIsConnected) {
        TracyMessage("Lighting rebuild skipped", sizeof("Lighting rebuild skipped") - 1);
      }
#endif
      state.pending_world = world;
      state.thread_id = GetCurrentThreadId();
      return;
    }
    RunRebuild(world);
    return;
  }

  if (state.pending_world != nullptr && state.pending_world == world) {
    state.pending_world = nullptr;
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      TracyMessage("Lighting rebuild skipped", sizeof("Lighting rebuild skipped") - 1);
    }
#endif
  }
  RunRebuild(world);
}

inline void __fastcall HookSendRenderState(uint8_t* world) {
  if (state.pending_world != nullptr
      && state.pending_world == world
      && GetCurrentThreadId() == state.thread_id) {
    state.pending_world = nullptr;
    RunRebuild(world);
  }
  state.send_render_state(world);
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
#ifdef FATE_EXTRA_TRACY
      ++state.count;
#endif
      return;
    }
  }
  state.update_scene(component, scenes);
}

#ifdef FATE_EXTRA_TRACY
inline void* __fastcall HookLightDataLookup(uint8_t* component, uint8_t* lod, bool check) {
  void* const result = state.light_data_lookup(component, lod, check);
  {
    std::lock_guard<std::shared_mutex> lock(state.light_data_mutex);
    const LightDataKey key{.lod = lod, .check = check};
    const auto found = state.light_data_results.find(key);
    if (found == state.light_data_results.end()) {
      state.light_data_results.emplace(key, result);
      if (state.light_data_rebuilding) {
        ++state.light_data_new;
      }
    } else if (found->second == result) {
      if (state.light_data_rebuilding) {
        ++state.light_data_same;
      }
    } else {
      if (state.light_data_rebuilding) {
        ++state.light_data_changed;
      }
      found->second = result;
    }
    if (state.light_data_results.size() > 200000u) {
      state.light_data_results.clear();
    }
  }
  return result;
}
#endif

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
    const uint8_t* const send_render_state =
        pattern_scan::FindUniquePattern(text.begin, text.size, SEND_RENDER_STATE_PATTERN);
    const uint8_t* const rebuild_component =
        pattern_scan::FindUniquePattern(text.begin, text.size, REBUILD_COMPONENT_PATTERN);
    if (rebuild_lighting == nullptr
        || update_scene == nullptr
        || start_battle == nullptr
        || hide_map_call_site == nullptr
        || send_render_state == nullptr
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
    state.send_render_state = reinterpret_cast<SendRenderState>(const_cast<uint8_t*>(send_render_state));
    state.hide_map_return = hide_map_call_site + 0x10u;
#ifdef FATE_EXTRA_TRACY
    const uint8_t* const light_data_lookup =
        pattern_scan::FindUniquePattern(text.begin, text.size, LIGHT_DATA_LOOKUP_PATTERN);
    bool light_data_lookup_valid = false;
    if (light_data_lookup != nullptr) {
      const std::size_t match_offset = static_cast<std::size_t>(light_data_lookup - text.begin);
      if (match_offset + 0x93u + 5u <= text.size && light_data_lookup[0x93u] == 0xE8) {
        int32_t displacement = 0;
        std::memcpy(&displacement, light_data_lookup + 0x94u, sizeof(displacement));
        const intptr_t target_offset =
            static_cast<intptr_t>(match_offset + 0x93u + 5u) + displacement;
        if (target_offset >= 0 && static_cast<std::size_t>(target_offset) < text.size) {
          state.get_active_map =
              reinterpret_cast<GetActiveMap>(const_cast<uint8_t*>(text.begin + target_offset));
          light_data_lookup_valid = true;
        }
      }
    }
    if (light_data_lookup_valid) {
      state.light_data_lookup =
          reinterpret_cast<LightDataLookup>(const_cast<uint8_t*>(light_data_lookup));
    } else {
      state.light_data_lookup = nullptr;
      state.get_active_map = nullptr;
      renodx::utils::log::w(
          "fate-extra lighting_updates: light data lookup pattern or call check does not match; light data statistics unavailable.");
    }
#endif
  }

  if (state.rebuild_lighting == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.rebuild_lighting, &HookRebuildLighting),
        renodx::utils::detour::Function(&state.update_scene, &HookUpdateScene),
        renodx::utils::detour::Function(&state.start_battle, &HookStartBattle),
        renodx::utils::detour::Function(&state.send_render_state, &HookSendRenderState),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.rebuild_lighting = nullptr;
    state.update_scene = nullptr;
    state.start_battle = nullptr;
    state.send_render_state = nullptr;
    state.hide_map_return = nullptr;
    state.thread_id = 0u;
    state.pending_world = nullptr;
    state.batch_world = nullptr;
    state.batch_component = nullptr;
#ifdef FATE_EXTRA_TRACY
    state.light_data_lookup = nullptr;
    state.get_active_map = nullptr;
    {
      std::lock_guard<std::shared_mutex> lock(state.light_data_mutex);
      state.light_data_results.clear();
      state.light_data_rebuilding = false;
      state.light_data_same = 0u;
      state.light_data_changed = 0u;
      state.light_data_new = 0u;
      state.last_active_map = nullptr;
    }
    state.count = 0u;
#endif
    state.device = nullptr;
    renodx::utils::log::e("fate-extra lighting_updates: hook installation failed: ", error.what());
  }
#ifdef FATE_EXTRA_TRACY
  if (state.installed && state.light_data_lookup != nullptr) {
    try {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.light_data_lookup, &HookLightDataLookup),
      };
      renodx::utils::detour::Install(hooks);
    } catch (const std::exception& error) {
      state.light_data_lookup = nullptr;
      state.get_active_map = nullptr;
      renodx::utils::log::w(
          "fate-extra lighting_updates: light data lookup hook installation failed: ", error.what());
    }
  }
#endif
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.rebuild_lighting != nullptr) {
      std::vector<renodx::utils::detour::Function> hooks = {
          renodx::utils::detour::Function(&state.rebuild_lighting, &HookRebuildLighting),
          renodx::utils::detour::Function(&state.update_scene, &HookUpdateScene),
          renodx::utils::detour::Function(&state.start_battle, &HookStartBattle),
          renodx::utils::detour::Function(&state.send_render_state, &HookSendRenderState),
      };
#ifdef FATE_EXTRA_TRACY
      if (state.light_data_lookup != nullptr) {
        hooks.push_back(renodx::utils::detour::Function(&state.light_data_lookup, &HookLightDataLookup));
      }
#endif
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra lighting_updates: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.thread_id = 0u;
  state.pending_world = nullptr;
  state.batch_world = nullptr;
  state.batch_component = nullptr;
#ifdef FATE_EXTRA_TRACY
  {
    std::lock_guard<std::shared_mutex> lock(state.light_data_mutex);
    state.light_data_results.clear();
    state.light_data_rebuilding = false;
    state.light_data_same = 0u;
    state.light_data_changed = 0u;
    state.light_data_new = 0u;
    state.last_active_map = nullptr;
  }
  state.count = 0u;
#endif
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::lighting_updates
