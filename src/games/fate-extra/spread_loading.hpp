#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <intrin.h>
#include <string_view>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./early_light_textures.hpp"
#include "./lighting_part_first.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#include "./map_part_stats.hpp"
#endif

namespace fate_extra::spread_loading {

using namespace std::string_view_literals;

using WaitForFrame = void(__fastcall*)(void* engine);
using CaptureSky = void(__fastcall*)(void* world);
using HideMap = void(__fastcall*)(uint8_t* world, uint8_t* level, bool time_limited);
using UpdateMaps = void(__fastcall*)(void* world);

struct LevelDelay {
  uint8_t* level;
  int32_t count;
  uint64_t last_tick_number;
};

struct State {
  WaitForFrame wait_for_frame = nullptr;
  CaptureSky capture_sky = nullptr;
  HideMap hide_map = nullptr;
  UpdateMaps update_maps = nullptr;
  const uint8_t* capture_sky_return = nullptr;
  const uint8_t* update_maps_engine_return = nullptr;
  const uint8_t* update_maps_viewport_return = nullptr;
  const uint8_t* hide_map_return = nullptr;
  const uint8_t* hide_map_code = nullptr;
  int32_t* recapture_every_frame = nullptr;
  int32_t* first_capture_count = nullptr;
  int32_t* second_capture_count = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  DWORD thread_id = 0u;
  bool tick_active = false;
  std::chrono::steady_clock::time_point tick_start = {};
  uint64_t tick_number = 0u;
  bool sky_ran = false;
  bool sky_waiting = false;
  int32_t sky_delays = 0;
  bool map_delay_allowed = false;
  std::vector<LevelDelay> level_delays;
};
inline State state;

inline constexpr std::array<int, 40> WAIT_FOR_FRAME_PATTERN = {
    0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xB1, 0x48, 0x81,
    0xEC, 0xE8, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xF9, 0x48, 0x8B, 0x89, 0xC0, 0x07, 0x00,
    0x00, 0x48, 0x85, 0xC9, 0x74, 0x1D, 0x48, 0x8B, 0x01, 0x48, 0x8B, 0xD7,
};

inline constexpr std::array<int, 38> CAPTURE_SKY_PATTERN = {
    0x48, 0x85, 0xC9, 0x0F, 0x84, 0xC3, 0x01, 0x00, 0x00, 0x57, 0x48, 0x83, 0xEC,
    0x50, 0x48, 0x83, 0xB9, 0xA8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xF9, 0x0F,
    0x84, 0xA8, 0x01, 0x00, 0x00, 0x83, 0x3D, -1, -1, -1, -1, 0x00,
};

inline constexpr std::array<int, 41> HIDE_MAP_PATTERN = {
    0x40, 0x55, 0x53, 0x41, 0x54, 0x41, 0x55, 0x48, 0x8D, 0x6C, 0x24, 0xF8, 0x48, 0x81,
    0xEC, 0x08, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4,
    0x48, 0x89, 0x45, 0xB8, 0x4C, 0x8B, 0xE1, 0x48, 0x89, 0x54, 0x24, 0x38,
};

inline constexpr std::array<int, 34> UPDATE_MAPS_PATTERN = {
    0x40, 0x55, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0xE9, 0x48, 0x8D, 0x0D, -1, -1,
    -1, -1, 0xE8, -1, -1, -1, -1, 0x80, 0xBD, 0x0B, 0x01, 0x00, 0x00, 0x00, 0x0F,
    0x8C, 0x7F, 0x01, 0x00, 0x00,
};

using early_light_textures::ENGINE_TICK_CAPTURE_SKY_PATTERN;

inline constexpr std::array<int, 37> ENGINE_TICK_UPDATE_MAPS_PATTERN = {
    0x80, 0x3D, -1, -1, -1, -1, 0x01, 0x75, 0x0C, 0x49, 0x8B, 0x8D, 0x80, 0x02, 0x00, 0x00,
    0xE8, -1, -1, -1, -1, 0x49, 0x8B, 0xD5, 0x49, 0x8B, 0xCC, 0xE8, -1, -1, -1, -1,
    0x41, 0x80, 0x7D, 0x00, 0x04,
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> ENGINE_TICK_FIRST_CALL_CHECKS = {{
    {.offset = 0x14, .bytes = "\x48\x8B\xB9\x88\x00\x00\x00"sv},  // UWorld streaming level list
}};

inline constexpr std::array<pattern_scan::ByteCheck, 3> HIDE_MAP_CHECKS = {{
    {.offset = 0x44, .bytes = "\x49\x8B\x84\x24\xD0\x00\x00\x00"sv},  // UWorld level being made visible
    {.offset = 0x62, .bytes = "\x41\xF6\x85\xF4\x01\x00\x00\x20"sv},  // ULevel visible bit 0x20 group
    {.offset = 0xCC, .bytes = "\x49\x8B\x84\x24\xD8\x00\x00\x00"sv},  // UWorld streaming level being made hidden
}};

inline constexpr std::array<int, 18> VIEWPORT_DRAW_UPDATE_MAPS_PATTERN = {
    0x48, 0x8D, 0x4F, 0xD8, 0xFF, 0x90, 0x90, 0x02, 0x00, 0x00, 0x48, 0x8B, 0xCE,
    0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 20> MAP_STATE_UPDATE_HIDE_MAP_PATTERN = {
    0x45, 0x33, 0xC0, 0x48, 0x8B, 0x93, 0x28, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x4C,
    0x24, 0x50, 0xE8, -1, -1, -1, -1,
};

inline void ClearDelays() {
  state.sky_delays = 0;
  state.sky_waiting = false;
  state.sky_ran = false;
  state.level_delays.clear();
}

inline void __fastcall HookWaitForFrame(void* engine) {
  state.wait_for_frame(engine);
  state.thread_id = GetCurrentThreadId();
  state.tick_start = std::chrono::steady_clock::now();
  state.tick_active = true;
  state.sky_ran = false;
  state.sky_waiting = false;
  ++state.tick_number;
  state.level_delays.erase(
      std::remove_if(
          state.level_delays.begin(), state.level_delays.end(),
          [](const LevelDelay& entry) {
            return state.tick_number - entry.last_tick_number > 2u;
          }),
      state.level_delays.end());
}

inline void __fastcall HookCaptureSky(void* world) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  if (options::spread_loading == 0.f) {
    ClearDelays();
    state.capture_sky(world);
    return;
  }
  if (GetCurrentThreadId() != state.thread_id || !state.tick_active) {
    state.capture_sky(world);
    return;
  }

  const int32_t first_count = *state.first_capture_count;
  const int32_t second_count = *state.second_capture_count;
  const bool pending = first_count > 0 || second_count > 0;
  const auto now = std::chrono::steady_clock::now();
  if (return_address == state.capture_sky_return
      && pending
      && *state.recapture_every_frame == 0
      && now - state.tick_start >= std::chrono::milliseconds(8)
      && state.sky_delays < 3) {
    ++state.sky_delays;
    state.sky_waiting = true;
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      TracyMessage("Sky capture delayed", sizeof("Sky capture delayed") - 1);
    }
#endif
    return;
  }

#ifdef FATE_EXTRA_TRACY
  if (pending) {
    ZoneScopedN("Capture sky");
    state.capture_sky(world);
  } else {
    state.capture_sky(world);
  }
#else
  state.capture_sky(world);
#endif
  state.sky_delays = 0;
  if (pending) {
    if (*state.first_capture_count < first_count || *state.second_capture_count < second_count) {
      state.sky_ran = true;
    }
  }
}

inline void __fastcall HookUpdateMaps(void* world) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  const bool spread_loading_enabled = options::spread_loading != 0.f;
  if (!spread_loading_enabled) {
    ClearDelays();
  }
  const bool active = spread_loading_enabled
                      && GetCurrentThreadId() == state.thread_id
                      && state.tick_active;
  bool previous = false;
  if (active) {
    previous = state.map_delay_allowed;
    state.map_delay_allowed = return_address == state.update_maps_engine_return
                              || return_address == state.update_maps_viewport_return;
  }
#ifdef FATE_EXTRA_TRACY
  const char* const map_source = return_address == state.update_maps_engine_return
                                     ? "engine"
                                     : (return_address == state.update_maps_viewport_return ? "viewport" : "flush");
#endif
  if (options::add_lighting_part_first != 0.f) {
    lighting_part_first::MoveLightingPartFirst(static_cast<uint8_t*>(world));
  }
  state.update_maps(world);
#ifdef FATE_EXTRA_TRACY
  map_part_stats::OnMapsUpdated(static_cast<uint8_t*>(world), map_source);
#endif
  if (active) {
    state.map_delay_allowed = previous;
  }
  if (return_address == state.update_maps_viewport_return) {
    early_light_textures::OnMapsUpdated(static_cast<uint8_t*>(world));
  }
}

inline void __fastcall HookHideMap(uint8_t* world, uint8_t* level, bool time_limited) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
#ifdef FATE_EXTRA_TRACY
  int32_t delays = 0;
#endif
  if (options::spread_loading == 0.f) {
    ClearDelays();
  } else if (GetCurrentThreadId() == state.thread_id && state.tick_active) {
    const auto entry = std::find_if(
        state.level_delays.begin(), state.level_delays.end(),
        [level](const LevelDelay& delay) { return delay.level == level; });
    const int32_t previous_delays = (entry != state.level_delays.end() ? entry->count : 0);
    bool delay = false;
    if (level != nullptr
        && state.map_delay_allowed
        && return_address == state.hide_map_return
        && world != nullptr) {
      uint8_t flags = 0u;
      std::memcpy(&flags, level + 0x1F4, sizeof(flags));
      uint8_t* active_level = nullptr;
      std::memcpy(&active_level, world + 0xD0, sizeof(active_level));
      uint8_t* streaming_level = nullptr;
      std::memcpy(&streaming_level, world + 0xD8, sizeof(streaming_level));
      const auto now = std::chrono::steady_clock::now();
      if ((flags & 0x20u) != 0u
          && active_level == nullptr
          && streaming_level != level
          && (now - state.tick_start >= std::chrono::milliseconds(8)
              || state.sky_ran
              || state.sky_waiting)
          && previous_delays < 4) {
        delay = true;
      }
    }
    if (delay) {
      if (entry != state.level_delays.end()) {
        ++entry->count;
        entry->last_tick_number = state.tick_number;
      } else {
        state.level_delays.push_back({
            .level = level,
            .count = 1,
            .last_tick_number = state.tick_number,
        });
      }
#ifdef FATE_EXTRA_TRACY
      if (TracyIsConnected) {
        const std::string level_name = map_part_stats::LevelName(level);
        const std::string message =
            level_name.empty() ? std::string("Map part delayed")
                               : std::format("Map part delayed: {}", level_name);
        TracyMessage(message.data(), message.size());
      }
#endif
      return;
    }
    if (entry != state.level_delays.end()) {
#ifdef FATE_EXTRA_TRACY
      delays = entry->count;
#endif
      state.level_delays.erase(entry);
    }
  }

#ifdef FATE_EXTRA_TRACY
  {
    ZoneScopedN("Hide map part");
    if (TracyIsConnected) {
      const std::string level_name = map_part_stats::LevelName(level);
      const std::string text =
          level_name.empty()
              ? std::format("delayed {}, time limited {}", delays, (time_limited ? 1 : 0))
              : std::format(
                    "{}, delayed {}, time limited {}",
                    level_name, delays, (time_limited ? 1 : 0));
      ZoneText(text.data(), text.size());
    }
    state.hide_map(world, level, time_limited);
  }
#else
  state.hide_map(world, level, time_limited);
#endif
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
          "fate-extra spread_loading: main module .text section is unavailable; Spread Battle Loading unavailable.");
      return;
    }
    const uint8_t* const wait_for_frame =
        pattern_scan::FindUniquePattern(text.begin, text.size, WAIT_FOR_FRAME_PATTERN);
    const uint8_t* const capture_sky =
        pattern_scan::FindUniquePattern(text.begin, text.size, CAPTURE_SKY_PATTERN);
    const uint8_t* const hide_map =
        pattern_scan::FindUniquePattern(text.begin, text.size, HIDE_MAP_PATTERN);
    const uint8_t* const update_maps =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_MAPS_PATTERN);
    const uint8_t* const engine_tick_capture_sky = pattern_scan::FindUniquePattern(
        text.begin, text.size, ENGINE_TICK_CAPTURE_SKY_PATTERN);
    const uint8_t* const engine_tick_update_maps = pattern_scan::FindUniquePattern(
        text.begin, text.size, ENGINE_TICK_UPDATE_MAPS_PATTERN);
    const uint8_t* const viewport_draw_update_maps = pattern_scan::FindUniquePattern(
        text.begin, text.size, VIEWPORT_DRAW_UPDATE_MAPS_PATTERN);
    const uint8_t* const map_state_update_hide_map = pattern_scan::FindUniquePattern(
        text.begin, text.size, MAP_STATE_UPDATE_HIDE_MAP_PATTERN);
    state.hide_map_code = hide_map;
    if (wait_for_frame == nullptr
        || capture_sky == nullptr
        || hide_map == nullptr
        || update_maps == nullptr
        || engine_tick_capture_sky == nullptr
        || engine_tick_update_maps == nullptr
        || viewport_draw_update_maps == nullptr
        || map_state_update_hide_map == nullptr) {
      renodx::utils::log::w(
          "fate-extra spread_loading: one or more patterns were not found; Spread Battle Loading unavailable.");
      return;
    }

    const uint8_t* const engine_tick_capture_sky_first_call =
        pattern_scan::ResolveCall(text, engine_tick_capture_sky);
    if (engine_tick_capture_sky_first_call == nullptr
        || !pattern_scan::MatchesAll(text, engine_tick_capture_sky_first_call, ENGINE_TICK_FIRST_CALL_CHECKS)
        || pattern_scan::ResolveCall(text, engine_tick_capture_sky + 0x10u) != capture_sky
        || pattern_scan::ResolveCall(text, engine_tick_update_maps + 0x10u) != update_maps
        || pattern_scan::ResolveCall(text, viewport_draw_update_maps + 0x0Du) != update_maps
        || pattern_scan::ResolveCall(text, map_state_update_hide_map + 0x0Fu) != hide_map
        || pattern_scan::ResolveRelative(engine_tick_update_maps + 2u, 1u) == nullptr) {
      renodx::utils::log::w(
          "fate-extra spread_loading: call site checks do not match; Spread Battle Loading unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, hide_map, HIDE_MAP_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra spread_loading: field checks do not match; Spread Battle Loading unavailable.");
      return;
    }

    const std::size_t capture_sky_offset = static_cast<std::size_t>(capture_sky - text.begin);
    const auto capture_global = [&](std::size_t offset) -> int32_t* {
      if (capture_sky_offset + offset + 7u > text.size) return nullptr;
      const uint8_t* const instruction = capture_sky + offset;
      if (instruction[0] != 0x83 || instruction[1] != 0x3D || instruction[6] != 0x00) {
        return nullptr;
      }
      const uint8_t* const target = pattern_scan::ResolveRelative(instruction + 2u, 1u);
      return reinterpret_cast<int32_t*>(const_cast<uint8_t*>(target));
    };
    int32_t* const recapture_every_frame = capture_global(0x1Fu);
    int32_t* const first_capture_count = capture_global(0x177u);
    int32_t* const second_capture_count = capture_global(0x1ACu);
    if (recapture_every_frame == nullptr
        || first_capture_count == nullptr
        || second_capture_count == nullptr) {
      renodx::utils::log::w(
          "fate-extra spread_loading: capture sky checks do not match; Spread Battle Loading unavailable.");
      return;
    }

    lighting_part_first::CheckPatterns(text, hide_map, update_maps);

    state.wait_for_frame = reinterpret_cast<WaitForFrame>(const_cast<uint8_t*>(wait_for_frame));
    state.capture_sky = reinterpret_cast<CaptureSky>(const_cast<uint8_t*>(capture_sky));
    state.hide_map = reinterpret_cast<HideMap>(const_cast<uint8_t*>(hide_map));
    state.update_maps = reinterpret_cast<UpdateMaps>(const_cast<uint8_t*>(update_maps));
    state.capture_sky_return = engine_tick_capture_sky + 0x10u + 5u;
    state.update_maps_engine_return = engine_tick_update_maps + 0x10u + 5u;
    state.update_maps_viewport_return = viewport_draw_update_maps + 0x0Du + 5u;
    state.hide_map_return = map_state_update_hide_map + 0x0Fu + 5u;
    state.recapture_every_frame = recapture_every_frame;
    state.first_capture_count = first_capture_count;
    state.second_capture_count = second_capture_count;
  }

  if (state.wait_for_frame == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.wait_for_frame, &HookWaitForFrame),
        renodx::utils::detour::Function(&state.capture_sky, &HookCaptureSky),
        renodx::utils::detour::Function(&state.hide_map, &HookHideMap),
        renodx::utils::detour::Function(&state.update_maps, &HookUpdateMaps),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.wait_for_frame = nullptr;
    state.capture_sky = nullptr;
    state.hide_map = nullptr;
    state.update_maps = nullptr;
    state.capture_sky_return = nullptr;
    state.update_maps_engine_return = nullptr;
    state.update_maps_viewport_return = nullptr;
    state.hide_map_return = nullptr;
    state.recapture_every_frame = nullptr;
    state.first_capture_count = nullptr;
    state.second_capture_count = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra spread_loading: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.wait_for_frame != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.wait_for_frame, &HookWaitForFrame),
          renodx::utils::detour::Function(&state.capture_sky, &HookCaptureSky),
          renodx::utils::detour::Function(&state.hide_map, &HookHideMap),
          renodx::utils::detour::Function(&state.update_maps, &HookUpdateMaps),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra spread_loading: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  ClearDelays();
  state.map_delay_allowed = false;
  state.thread_id = 0u;
  state.tick_active = false;
  state.tick_start = {};
  state.tick_number = 0u;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::spread_loading
