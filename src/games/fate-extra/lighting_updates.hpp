#pragma once

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::lighting_updates {

using namespace std::string_view_literals;

using RebuildLighting = void(__fastcall*)(uint8_t* world);
using UpdateScene = void(__fastcall*)(uint8_t* component, void* scenes);
using StartBattle = void*(__fastcall*)(void* instance, void* argument);
using SendRenderState = void(__fastcall*)(uint8_t* world);
using RebuildComponent = void(__fastcall*)(uint8_t* component);
using LightDataLookup = uint8_t*(__fastcall*)(uint8_t* component, uint8_t* lod, bool check);

struct LightingState {
  uint8_t volumes = 0u;
  uint8_t* active_level = nullptr;
  uint8_t* active_data = nullptr;
};

struct LightVolumeEntry {
  uint8_t volumes = 0u;
  uint8_t* active_level = nullptr;
  uint8_t* active_data = nullptr;
  bool mixed = false;
  bool lighting_changed = false;
};

struct State {
  RebuildLighting rebuild_lighting = nullptr;
  UpdateScene update_scene = nullptr;
  StartBattle start_battle = nullptr;
  SendRenderState send_render_state = nullptr;
  RebuildComponent rebuild_component = nullptr;
  LightDataLookup light_data_lookup = nullptr;
  const uint8_t* rebuild_lighting_code = nullptr;
  const uint8_t* rebuild_component_code = nullptr;
  const uint8_t* create_proxy = nullptr;
  const uint8_t* proxy_vtable = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool keep_unchanged_available = false;
  std::atomic<uint32_t> battle_starts{0};
  DWORD thread_id = 0u;
  DWORD game_thread_id = 0u;
  uint8_t* pending_world = nullptr;
  uint8_t* batch_world = nullptr;
  uint8_t* batch_component = nullptr;
  std::vector<uint8_t*> kept;
  std::unordered_map<uint8_t*, LightVolumeEntry> light_volumes;
#ifdef FATE_EXTRA_TRACY
  uint32_t count = 0u;
  uint32_t rebuilt = 0u;
  uint32_t not_drawn = 0u;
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

inline constexpr std::array<int, 48> SEND_RENDER_STATE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x48, 0x8D, 0x6C, 0x24,
    0x90, 0x48, 0x81, 0xEC, 0x70, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48,
    0x33, 0xC4, 0x48, 0x89, 0x45, 0x60, 0x48, 0x8B, 0xF1, 0x48, 0x8D, 0x0D, -1, -1, -1, -1,
};

inline constexpr std::array<int, 41> REBUILD_COMPONENT_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB6, 0x81, 0x88, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9,
    0x24, 0x03, 0x3C, 0x03, 0x75, 0x3F, 0x48, 0x8B, 0x01, 0xFF, 0x90, 0x00, 0x03, 0x00, 0x00, 0x33,
    0xD2, 0x48, 0x8B, 0xCB, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 52> CREATE_PROXY_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x81, 0x40, 0x05, 0x00,
    0x00, 0x48, 0x8B, 0xF9, 0x48, 0x85, 0xC0, 0x74, 0x70, 0x48, 0x8B, 0x50, 0x70, 0x48, 0x85, 0xD2,
    0x74, 0x67, 0x8B, 0x4A, 0x08, 0x85, 0xC9, 0x74, 0x60, 0x44, 0x8B, 0x80, 0x80, 0x00, 0x00, 0x00,
    0xFF, 0xC9, 0x33, 0xDB,
};

inline constexpr std::array<int, 37> LIGHT_DATA_LOOKUP_CALL_SITE_PATTERN = {
    0xE8, -1, -1, -1, -1, 0x48, 0x85, 0xC0, 0x74, 0x23, 0x48, 0x8B, 0x08, 0x48, 0x8D, 0x50,
    0x10, 0x49, 0x89, 0x4F, 0x10, 0x48, 0x8B, 0x48, 0x08, 0x49, 0x89, 0x4F, 0x18, 0x48, 0x8B, 0x48,
    0x30, 0x49, 0x89, 0x4F, 0x20,
};

inline constexpr std::array<int, 27> ADD_TO_SCENE_PATTERN = {
    0x48, 0x8B, 0x03, 0x48, 0x8B, 0xCB, 0xFF, 0x90, 0xE8, 0x06, 0x00, 0x00, 0x48, 0x89,
    0x83, 0xD8, 0x04, 0x00, 0x00, 0x48, 0x8B, 0xF8, 0x48, 0x85, 0xC0, 0x0F, 0x84,
};

inline constexpr std::array<pattern_scan::ByteCheck, 5> REBUILD_LIGHTING_VOLUME_CHECKS = {{
    {.offset = 0x7F, .bytes = "\x48\x8B\xBB\xE0\x01\x00\x00"sv},  // ULevel light data registry
    {.offset = 0x99, .bytes = "\x48\x8B\x8B\x40\x01\x00\x00"sv},  // ULevel first light volume
    {.offset = 0xA0, .bytes = "\x80\x79\x08\x00"sv},  // FPrecomputedLightVolume in scene flag
    {.offset = 0xCD, .bytes = "\x48\x8B\x8B\x48\x01\x00\x00"sv},  // ULevel second light volume
    {.offset = 0xD4, .bytes = "\x80\x79\x08\x00"sv},  // FPrecomputedVolumetricLightmap in scene flag
}};

inline constexpr std::array<pattern_scan::ByteCheck, 4> REBUILD_LIGHTING_WORLD_CHECKS = {{
    {.offset = 0x1F, .bytes = "\x8B\x80\x40\x01\x00\x00"sv},  // UWorld level count
    {.offset = 0x39, .bytes = "\x48\x8B\x80\x38\x01\x00\x00"sv},  // UWorld level list
    {.offset = 0x5C, .bytes = "\x0F\xB6\x80\xF4\x01\x00\x00\xC0\xE8\x05\x24\x01"sv},  // ULevel lighting scenario bit 0x20
    {.offset = 0x74, .bytes = "\x0F\xB6\x80\xF4\x01\x00\x00\x24\x01"sv},  // ULevel visible bit 0x01
}};

inline constexpr std::array<pattern_scan::ByteCheck, 1> CREATE_PROXY_CHECKS = {{
    {.offset = 0x65, .bytes = "\x44\x0F\xB6\x87\x38\x05\x00\x00"sv},  // UStaticMeshComponent share light data flag
}};

inline constexpr std::array<pattern_scan::ByteCheck, 7> PROXY_CONSTRUCTOR_CHECKS = {{
    {.offset = 0x36, .bytes = "\x48\x8D\x05"sv},  // proxy vtable
    {.offset = 0x40, .bytes = "\x4C\x8D\xB6\xD0\x01\x00\x00"sv},  // FStaticMeshSceneProxy LOD info list
    {.offset = 0x78, .bytes = "\x49\x89\x7E\x08"sv},  // FStaticMeshSceneProxy LOD info count (r14 = proxy + 0x1D0)
    {.offset = 0x198, .bytes = "\x89\x8E\x54\x07\x00\x00"sv},  // FStaticMeshSceneProxy smallest LOD
    {.offset = 0x313, .bytes = "\x49\x81\xC7\x90\x00\x00\x00"sv},  // FStaticMeshSceneProxy::FLODInfo stride 0x90
    {.offset = 0x357, .bytes = "\x48\x8B\x86\xC0\x01\x00\x00"sv},  // FStaticMeshSceneProxy render data
    {.offset = 0x35E, .bytes = "\x80\x78\x5C\x00"sv},  // FStaticMeshRenderData share holder flag
}};

inline constexpr std::array<pattern_scan::ByteCheck, 4> LOD_CONSTRUCTOR_CHECKS = {{
    {.offset = 0xE0, .bytes = "\x45\x3B\x8D\x80\x05\x00\x00"sv},  // UStaticMeshComponent LOD data count
    {.offset = 0xF6, .bytes = "\x48\x8D\x1C\xC9\x48\xC1\xE3\x04"sv},  // FStaticMeshComponentLODInfo stride 0x90
    {.offset = 0xFE, .bytes = "\x49\x03\x9D\x78\x05\x00\x00"sv},  // UStaticMeshComponent LOD data list
    {.offset = 0x105, .bytes = "\x41\x80\xBD\xBB\x02\x00\x00\x02"sv},  // USceneComponent mobility mode 2
}};

inline LightingState ReadLightingState(uint8_t* world) {
  LightingState result;
  uint8_t* levels = nullptr;
  int32_t level_count = 0;
  std::memcpy(&levels, world + 0x138, sizeof(levels));
  std::memcpy(&level_count, world + 0x140, sizeof(level_count));
  if (levels == nullptr) return result;
  for (int32_t i = 0; i < level_count; ++i) {
    uint8_t* level = nullptr;
    std::memcpy(&level, levels + static_cast<std::size_t>(i) * sizeof(uint8_t*), sizeof(level));
    if (level == nullptr) continue;
    uint8_t* volume = nullptr;
    std::memcpy(&volume, level + 0x140, sizeof(volume));
    if (volume != nullptr) {
      uint8_t enabled = 0u;
      std::memcpy(&enabled, volume + 8, sizeof(enabled));
      if (enabled != 0u) {
        result.volumes |= 1u;
      }
    }
    std::memcpy(&volume, level + 0x148, sizeof(volume));
    if (volume != nullptr) {
      uint8_t enabled = 0u;
      std::memcpy(&enabled, volume + 8, sizeof(enabled));
      if (enabled != 0u) {
        result.volumes |= 2u;
      }
    }
    if (result.active_level == nullptr) {
      uint8_t flags = 0u;
      std::memcpy(&flags, level + 0x1F4, sizeof(flags));
      if ((flags & 0x21u) == 0x21u) {
        result.active_level = level;
        std::memcpy(&result.active_data, level + 0x1E0, sizeof(result.active_data));
      }
    }
  }
  return result;
}

inline void SampleLightVolumes(uint8_t* world
#ifdef FATE_EXTRA_TRACY
                               ,
                               const char* source
#endif
) {
  if (world == nullptr) return;
  const auto found = state.light_volumes.find(world);
  if (found != state.light_volumes.end()
      && found->second.mixed
      && found->second.lighting_changed) {
    return;
  }
  const LightingState current = ReadLightingState(world);
  if (found == state.light_volumes.end()) {
    // Only RunRebuild records a finished rebuild; a sampled entry must not allow a drop.
    state.light_volumes.emplace(
        world, LightVolumeEntry{
                   .volumes = current.volumes,
                   .active_level = current.active_level,
                   .active_data = current.active_data,
                   .mixed = false,
                   .lighting_changed = true});
    return;
  }
  if (!found->second.mixed && found->second.volumes != current.volumes) {
    found->second.mixed = true;
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      const std::string message = std::format(
          "Light volumes changed during a frame: {} -> {} by {}",
          static_cast<unsigned int>(found->second.volumes),
          static_cast<unsigned int>(current.volumes),
          source != nullptr ? source : "");
      TracyMessage(message.data(), message.size());
    }
#endif
  }
  if (found->second.active_level != current.active_level
      || found->second.active_data != current.active_data) {
    found->second.lighting_changed = true;
  }
}

inline bool LightDataUnchanged(uint8_t* component) {
  uint8_t* vtable = nullptr;
  std::memcpy(&vtable, component, sizeof(vtable));
  if (vtable == nullptr) return false;
  const uint8_t* create_proxy = nullptr;
  std::memcpy(&create_proxy, vtable + 0x6E8, sizeof(create_proxy));
  if (create_proxy != state.create_proxy) return false;
  uint8_t* proxy = nullptr;
  std::memcpy(&proxy, component + 0x4D8, sizeof(proxy));
  if (proxy == nullptr) return false;
  const uint8_t* proxy_vtable = nullptr;
  std::memcpy(&proxy_vtable, proxy, sizeof(proxy_vtable));
  if (proxy_vtable != state.proxy_vtable) return false;
  uint8_t* lod_data = nullptr;
  int32_t lod_count = 0;
  std::memcpy(&lod_data, component + 0x578, sizeof(lod_data));
  std::memcpy(&lod_count, component + 0x580, sizeof(lod_count));
  uint8_t* infos = nullptr;
  int32_t info_count = 0;
  std::memcpy(&infos, proxy + 0x1D0, sizeof(infos));
  std::memcpy(&info_count, proxy + 0x1D8, sizeof(info_count));
  int32_t min_lod = 0;
  std::memcpy(&min_lod, proxy + 0x754, sizeof(min_lod));
  if (lod_count > 0 && min_lod > 0) return false;
  uint8_t mode = 0u;
  std::memcpy(&mode, component + 0x2BB, sizeof(mode));
  bool share = false;
  uint8_t* share_holder = nullptr;
  std::memcpy(&share_holder, proxy + 0x1C0, sizeof(share_holder));
  if (share_holder != nullptr) {
    uint8_t holder_share = 0u;
    std::memcpy(&holder_share, share_holder + 0x5C, sizeof(holder_share));
    share = holder_share != 0u;
  }
  uint8_t component_share = 0u;
  std::memcpy(&component_share, component + 0x538, sizeof(component_share));
  if (component_share != 0u) {
    share = true;
  }
  bool lod0_looked_up = false;
  uint8_t* lod0_data = nullptr;
  for (int32_t i = 0; i < info_count; ++i) {
    uint8_t* expected_0 = nullptr;
    uint8_t* expected_1 = nullptr;
    uint8_t* expected_2 = nullptr;
    if (mode != 2u) {
      if (i < lod_count) {
        uint8_t* data =
            state.light_data_lookup(component, lod_data + static_cast<std::size_t>(i) * 0x90u, true);
        if (i == 0) {
          lod0_looked_up = true;
          lod0_data = data;
        }
        if (data != nullptr) {
          std::memcpy(&expected_0, data, sizeof(expected_0));
          std::memcpy(&expected_1, data + 0x08, sizeof(expected_1));
          std::memcpy(&expected_2, data + 0x30, sizeof(expected_2));
        }
      }
      if (i > 0 && share && lod_count > 0) {
        if (!lod0_looked_up) {
          lod0_looked_up = true;
          lod0_data = state.light_data_lookup(component, lod_data, true);
        }
        if (lod0_data != nullptr) {
          std::memcpy(&expected_0, lod0_data, sizeof(expected_0));
          std::memcpy(&expected_1, lod0_data + 0x08, sizeof(expected_1));
          std::memcpy(&expected_2, lod0_data + 0x30, sizeof(expected_2));
        }
      }
    }
    uint8_t* actual_0 = nullptr;
    uint8_t* actual_1 = nullptr;
    uint8_t* actual_2 = nullptr;
    uint8_t* const info = infos + static_cast<std::size_t>(i) * 0x90u;
    std::memcpy(&actual_0, info + 0x10, sizeof(actual_0));
    std::memcpy(&actual_1, info + 0x18, sizeof(actual_1));
    std::memcpy(&actual_2, info + 0x20, sizeof(actual_2));
    if (actual_0 != expected_0 || actual_1 != expected_1 || actual_2 != expected_2) return false;
  }
  return true;
}

inline void RunRebuild(uint8_t* world) {
  if (options::batch_lighting_updates == 0.f || state.batch_world != nullptr) {
    state.rebuild_lighting(world);
    state.light_volumes.erase(world);
    return;
  }
  state.thread_id = GetCurrentThreadId();
  state.batch_world = world;
  state.batch_component = nullptr;
#ifdef FATE_EXTRA_TRACY
  state.count = 0u;
  state.rebuilt = 0u;
  state.not_drawn = 0u;
#endif
  {
#ifdef FATE_EXTRA_TRACY
    ZoneScopedN("Rebuild lighting");
#endif
    state.rebuild_lighting(world);
#ifdef FATE_EXTRA_TRACY
    const std::size_t kept_count = state.kept.size();
    uint8_t light_volumes_before = 0u;
    uint8_t light_volumes_after = 0u;
    bool light_volumes_mixed = false;
    bool active_changed = false;
#endif
    if (state.keep_unchanged_available) {
      const LightingState current = ReadLightingState(world);
      const auto found = state.light_volumes.find(world);
#ifdef FATE_EXTRA_TRACY
      light_volumes_after = current.volumes;
      if (found != state.light_volumes.end()) {
        light_volumes_before = found->second.volumes;
        light_volumes_mixed = found->second.mixed;
        active_changed = found->second.lighting_changed
                         || found->second.active_level != current.active_level
                         || found->second.active_data != current.active_data;
      } else {
        active_changed = current.active_level != nullptr || current.active_data != nullptr;
      }
#endif
      const bool light_volumes_changed =
          found == state.light_volumes.end() || found->second.mixed
          || found->second.volumes != current.volumes;
      if (light_volumes_changed) {
        for (uint8_t* component : state.kept) {
#ifdef FATE_EXTRA_TRACY
          ++state.rebuilt;
#endif
          state.rebuild_component(component);
        }
      }
      state.light_volumes[world] = LightVolumeEntry{
          .volumes = current.volumes,
          .active_level = current.active_level,
          .active_data = current.active_data,
          .mixed = false,
          .lighting_changed = false};
      state.kept.clear();
    }
#ifdef FATE_EXTRA_TRACY
    if (!state.keep_unchanged_available) {
      const LightingState current = ReadLightingState(world);
      light_volumes_after = current.volumes;
      active_changed = current.active_level != nullptr || current.active_data != nullptr;
    }
    if (TracyIsConnected) {
      const std::string text = std::format(
          "{} updates batched, {} objects kept, {} rebuilt, {} not drawn, "
          "light volumes {} -> {}, mixed {}, active {}",
          state.count, kept_count, state.rebuilt, state.not_drawn,
          static_cast<unsigned int>(light_volumes_before),
          static_cast<unsigned int>(light_volumes_after),
          light_volumes_mixed ? 1 : 0,
          active_changed ? "changed" : "same");
      ZoneText(text.data(), text.size());
    }
#endif
  }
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
  if (options::batch_lighting_updates != 0.f) {
    if (state.keep_unchanged_available) {
      const LightingState current = ReadLightingState(world);
      const auto found = state.light_volumes.find(world);
      if (found != state.light_volumes.end()
          && (found->second.active_level != current.active_level
              || found->second.active_data != current.active_data)) {
        found->second.lighting_changed = true;
      }
    }
    if (state.pending_world == nullptr) {
      state.pending_world = world;
      state.thread_id = GetCurrentThreadId();
      return;
    }
    if (state.pending_world == world) {
#ifdef FATE_EXTRA_TRACY
      if (TracyIsConnected) {
        TracyMessage("Lighting rebuild merged", sizeof("Lighting rebuild merged") - 1);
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
    bool drop = false;
    if (options::rebuild_only_changed_lighting != 0.f && state.keep_unchanged_available) {
      const auto found = state.light_volumes.find(world);
      if (found != state.light_volumes.end()
          && !found->second.mixed
          && !found->second.lighting_changed) {
        const LightingState current = ReadLightingState(world);
        if (current.volumes == found->second.volumes
            && current.active_level == found->second.active_level
            && current.active_data == found->second.active_data) {
          drop = true;
        }
      }
    }
    if (drop) {
#ifdef FATE_EXTRA_TRACY
      if (TracyIsConnected) {
        TracyMessage("Lighting rebuild not needed", sizeof("Lighting rebuild not needed") - 1);
      }
#endif
    } else {
      RunRebuild(world);
    }
  }
  state.send_render_state(world);
  state.game_thread_id = GetCurrentThreadId();
  if (state.keep_unchanged_available) {
#ifdef FATE_EXTRA_TRACY
    SampleLightVolumes(world, "frame end");
#else
    SampleLightVolumes(world);
#endif
  }
}

inline void __fastcall HookUpdateScene(uint8_t* component, void* scenes) {
  uint8_t* world = nullptr;
  if (component != nullptr) {
    std::memcpy(&world, component + 0xA8, sizeof(world));
  }
  if (state.batch_world != nullptr
      && GetCurrentThreadId() == state.thread_id
      && scenes == nullptr
      && component != nullptr
      && world == state.batch_world) {
    state.batch_component = component;
#ifdef FATE_EXTRA_TRACY
    ++state.count;
#endif
    return;
  }
  if (state.keep_unchanged_available
      && world != nullptr
      && GetCurrentThreadId() == state.game_thread_id) {
#ifdef FATE_EXTRA_TRACY
    SampleLightVolumes(world, "object update");
#else
    SampleLightVolumes(world);
#endif
  }
  state.update_scene(component, scenes);
}

inline void __fastcall HookRebuildComponent(uint8_t* component) {
  if ((options::remove_hidden_objects_early != 0.f
       || options::rebuild_only_changed_lighting != 0.f)
      && state.batch_world != nullptr
      && GetCurrentThreadId() == state.thread_id
      && component != nullptr) {
    uint8_t* world = nullptr;
    std::memcpy(&world, component + 0xA8, sizeof(world));
    if (world == state.batch_world) {
      if (options::remove_hidden_objects_early != 0.f) {
        uint8_t* proxy = nullptr;
        std::memcpy(&proxy, component + 0x4D8, sizeof(proxy));
        if (proxy == nullptr) {
#ifdef FATE_EXTRA_TRACY
          ++state.not_drawn;
#endif
          return;
        }
      }
      if (options::rebuild_only_changed_lighting != 0.f && LightDataUnchanged(component)) {
        state.kept.push_back(component);
        return;
      }
    }
  }
#ifdef FATE_EXTRA_TRACY
  ++state.rebuilt;
#endif
  state.rebuild_component(component);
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
    const uint8_t* const send_render_state =
        pattern_scan::FindUniquePattern(text.begin, text.size, SEND_RENDER_STATE_PATTERN);
    if (rebuild_lighting == nullptr
        || update_scene == nullptr
        || start_battle == nullptr
        || send_render_state == nullptr) {
      renodx::utils::log::w(
          "fate-extra lighting_updates: one or more patterns were not found; Batch Lighting Updates unavailable.");
      return;
    }

    state.rebuild_lighting_code = rebuild_lighting;
    state.rebuild_lighting = reinterpret_cast<RebuildLighting>(const_cast<uint8_t*>(rebuild_lighting));
    state.update_scene = reinterpret_cast<UpdateScene>(const_cast<uint8_t*>(update_scene));
    state.start_battle = reinterpret_cast<StartBattle>(const_cast<uint8_t*>(start_battle));
    state.send_render_state = reinterpret_cast<SendRenderState>(const_cast<uint8_t*>(send_render_state));

    const uint8_t* const rebuild_component =
        pattern_scan::FindUniquePattern(text.begin, text.size, REBUILD_COMPONENT_PATTERN);
    const uint8_t* const create_proxy =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_PROXY_PATTERN);
    const uint8_t* const light_data_lookup_call_site =
        pattern_scan::FindUniquePattern(text.begin, text.size, LIGHT_DATA_LOOKUP_CALL_SITE_PATTERN);
    const uint8_t* const add_to_scene =
        pattern_scan::FindUniquePattern(text.begin, text.size, ADD_TO_SCENE_PATTERN);
    bool keep_unchanged_valid = rebuild_component != nullptr
                                && create_proxy != nullptr
                                && light_data_lookup_call_site != nullptr
                                && add_to_scene != nullptr;
    const uint8_t* proxy_vtable = nullptr;
    const uint8_t* light_data_lookup = nullptr;
    if (keep_unchanged_valid) {
      keep_unchanged_valid = pattern_scan::ResolveCall(text, rebuild_component + 0x24u) == update_scene
                             && pattern_scan::MatchesAll(text, create_proxy, CREATE_PROXY_CHECKS);
    }
    const uint8_t* proxy_constructor = nullptr;
    if (keep_unchanged_valid) {
      proxy_constructor = pattern_scan::ResolveCall(text, create_proxy + 0x73u);
      keep_unchanged_valid = proxy_constructor != nullptr
                             && pattern_scan::MatchesAll(
                                    text, proxy_constructor, PROXY_CONSTRUCTOR_CHECKS);
      if (keep_unchanged_valid) {
        proxy_vtable = pattern_scan::ResolveRelative(proxy_constructor + 0x39u);
        keep_unchanged_valid = proxy_vtable != nullptr;
      }
    }
    if (keep_unchanged_valid) {
      const uint8_t* const lod_constructor =
          pattern_scan::ResolveCall(text, proxy_constructor + 0x4DCu);
      keep_unchanged_valid = lod_constructor != nullptr
                             && light_data_lookup_call_site >= lod_constructor
                             && static_cast<std::size_t>(light_data_lookup_call_site - lod_constructor)
                                    == 0x118u
                             && pattern_scan::MatchesAll(text, lod_constructor, LOD_CONSTRUCTOR_CHECKS);
    }
    if (keep_unchanged_valid) {
      const uint8_t* const lighting_volumes =
          pattern_scan::ResolveCall(text, rebuild_lighting + 0xAFu);
      const uint8_t* const lighting_world =
          lighting_volumes != nullptr ? pattern_scan::ResolveCall(text, lighting_volumes + 0x7Au)
                                      : nullptr;
      keep_unchanged_valid =
          lighting_volumes != nullptr && lighting_world != nullptr
          && pattern_scan::MatchesAll(text, lighting_volumes, REBUILD_LIGHTING_VOLUME_CHECKS)
          && pattern_scan::MatchesAll(text, lighting_world, REBUILD_LIGHTING_WORLD_CHECKS);
    }
    if (keep_unchanged_valid) {
      light_data_lookup = pattern_scan::ResolveCall(text, light_data_lookup_call_site);
      keep_unchanged_valid = light_data_lookup != nullptr;
    }
    if (keep_unchanged_valid) {
      state.rebuild_component =
          reinterpret_cast<RebuildComponent>(const_cast<uint8_t*>(rebuild_component));
      state.light_data_lookup =
          reinterpret_cast<LightDataLookup>(const_cast<uint8_t*>(light_data_lookup));
      state.rebuild_component_code = rebuild_component;
      state.create_proxy = create_proxy;
      state.proxy_vtable = proxy_vtable;
      state.keep_unchanged_available = true;
    } else {
      renodx::utils::log::w(
          "fate-extra lighting_updates: Rebuild Only Changed Lighting patterns or checks do not match; "
          "Rebuild Only Changed Lighting unavailable.");
    }
  }

  if (state.rebuild_lighting == nullptr) return;
  state.device = device;
  try {
    std::vector<renodx::utils::detour::Function> hooks = {
        renodx::utils::detour::Function(&state.rebuild_lighting, &HookRebuildLighting),
        renodx::utils::detour::Function(&state.update_scene, &HookUpdateScene),
        renodx::utils::detour::Function(&state.start_battle, &HookStartBattle),
        renodx::utils::detour::Function(&state.send_render_state, &HookSendRenderState),
    };
    if (state.keep_unchanged_available && state.rebuild_component != nullptr) {
      hooks.push_back(
          renodx::utils::detour::Function(&state.rebuild_component, &HookRebuildComponent));
    }
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.rebuild_lighting = nullptr;
    state.update_scene = nullptr;
    state.start_battle = nullptr;
    state.send_render_state = nullptr;
    state.rebuild_component = nullptr;
    state.light_data_lookup = nullptr;
    state.rebuild_lighting_code = nullptr;
    state.rebuild_component_code = nullptr;
    state.create_proxy = nullptr;
    state.proxy_vtable = nullptr;
    state.keep_unchanged_available = false;
    state.thread_id = 0u;
    state.game_thread_id = 0u;
    state.pending_world = nullptr;
    state.batch_world = nullptr;
    state.batch_component = nullptr;
    state.kept.clear();
    state.light_volumes.clear();
#ifdef FATE_EXTRA_TRACY
    state.count = 0u;
    state.rebuilt = 0u;
    state.not_drawn = 0u;
#endif
    state.device = nullptr;
    renodx::utils::log::e("fate-extra lighting_updates: hook installation failed: ", error.what());
  }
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
      if (state.keep_unchanged_available && state.rebuild_component != nullptr) {
        hooks.push_back(
            renodx::utils::detour::Function(&state.rebuild_component, &HookRebuildComponent));
      }
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra lighting_updates: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.thread_id = 0u;
  state.game_thread_id = 0u;
  state.pending_world = nullptr;
  state.batch_world = nullptr;
  state.batch_component = nullptr;
  state.kept.clear();
  state.light_volumes.clear();
#ifdef FATE_EXTRA_TRACY
  state.count = 0u;
  state.rebuilt = 0u;
  state.not_drawn = 0u;
#endif
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::lighting_updates
