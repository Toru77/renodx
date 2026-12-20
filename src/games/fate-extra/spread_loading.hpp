#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <intrin.h>
#include <string>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <tracy/Tracy.hpp>
#endif

namespace fate_extra::spread_loading {

using WaitForFrame = void(__fastcall*)(void* engine);
using CaptureSky = void(__fastcall*)(void* world);
using ShowMap = void(__fastcall*)(uint8_t* world, uint8_t* level, bool time_limited);
using UpdateMaps = void(__fastcall*)(void* world);

struct LevelDelay {
  uint8_t* level;
  int32_t count;
  uint64_t last_tick_number;
  std::chrono::steady_clock::time_point first_delay;
};

struct State {
  WaitForFrame wait_for_frame = nullptr;
  CaptureSky capture_sky = nullptr;
  ShowMap show_map = nullptr;
  UpdateMaps update_maps = nullptr;
  const uint8_t* capture_sky_return = nullptr;
  const uint8_t* update_maps_engine_return = nullptr;
  const uint8_t* update_maps_viewport_return = nullptr;
  const uint8_t* show_map_return = nullptr;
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
  std::chrono::steady_clock::time_point sky_first_delay = {};
  bool map_delay_allowed = false;
  std::vector<LevelDelay> level_delays;
  uint32_t sky_log_count = 0u;
  uint32_t map_log_count = 0u;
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

inline constexpr std::array<int, 41> SHOW_MAP_PATTERN = {
    0x40, 0x55, 0x53, 0x41, 0x54, 0x41, 0x55, 0x48, 0x8D, 0x6C, 0x24, 0xF8, 0x48, 0x81,
    0xEC, 0x08, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4,
    0x48, 0x89, 0x45, 0xB8, 0x4C, 0x8B, 0xE1, 0x48, 0x89, 0x54, 0x24, 0x38,
};

inline constexpr std::array<int, 34> UPDATE_MAPS_PATTERN = {
    0x40, 0x55, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0xE9, 0x48, 0x8D, 0x0D, -1, -1,
    -1, -1, 0xE8, -1, -1, -1, -1, 0x80, 0xBD, 0x0B, 0x01, 0x00, 0x00, 0x00, 0x0F,
    0x8C, 0x7F, 0x01, 0x00, 0x00,
};

inline constexpr std::array<int, 21> ENGINE_TICK_CAPTURE_SKY_PATTERN = {
    0xE8, 0xBE, 0x32, 0x48, 0x00, 0x84, 0xC0, 0x74, 0x20, 0x49, 0x8B, 0x8D, 0x80,
    0x02, 0x00, 0x00, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 21> ENGINE_TICK_UPDATE_MAPS_PATTERN = {
    0x80, 0x3D, 0xD7, 0x23, 0x9E, 0x02, 0x01, 0x75, 0x0C, 0x49, 0x8B, 0x8D, 0x80,
    0x02, 0x00, 0x00, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 18> VIEWPORT_DRAW_UPDATE_MAPS_PATTERN = {
    0x48, 0x8D, 0x4F, 0xD8, 0xFF, 0x90, 0x90, 0x02, 0x00, 0x00, 0x48, 0x8B, 0xCE,
    0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 20> MAP_STATE_UPDATE_SHOW_MAP_PATTERN = {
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
    if (state.sky_delays == 0) {
      state.sky_first_delay = now;
    }
    ++state.sky_delays;
    state.sky_waiting = true;
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      TracyMessage("Sky capture delayed", sizeof("Sky capture delayed") - 1);
    }
#endif
    return;
  }

  const int32_t delays = state.sky_delays;
  if (delays > 0) {
    const double elapsed_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - state.sky_first_delay).count();
    if (state.sky_log_count < 20u) {
      ++state.sky_log_count;
      renodx::utils::log::i(std::format(
          "fate-extra spread_loading: sky capture ran after {} delayed frames, {:.1f} ms since first delay",
          delays, elapsed_ms));
    }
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
  if (options::spread_loading == 0.f) {
    ClearDelays();
    state.update_maps(world);
    return;
  }
  if (GetCurrentThreadId() != state.thread_id || !state.tick_active) {
    state.update_maps(world);
    return;
  }

  const bool previous = state.map_delay_allowed;
  state.map_delay_allowed = return_address == state.update_maps_engine_return
                            || return_address == state.update_maps_viewport_return;
  state.update_maps(world);
  state.map_delay_allowed = previous;
}

inline void __fastcall HookShowMap(uint8_t* world, uint8_t* level, bool time_limited) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  int32_t delays = 0;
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
        && return_address == state.show_map_return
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
            .first_delay = std::chrono::steady_clock::now(),
        });
      }
#ifdef FATE_EXTRA_TRACY
      if (TracyIsConnected) {
        TracyMessage("Map part delayed", sizeof("Map part delayed") - 1);
      }
#endif
      return;
    }
    if (entry != state.level_delays.end()) {
      delays = entry->count;
      const auto first_delay = entry->first_delay;
      if (delays > 0) {
        const double elapsed_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - first_delay).count();
        if (state.map_log_count < 20u) {
          ++state.map_log_count;
          renodx::utils::log::i(std::format(
              "fate-extra spread_loading: map part shown after {} delayed frames (time limited {}), {:.1f} ms since first delay",
              delays, (time_limited ? "yes" : "no"), elapsed_ms));
        }
      }
      state.level_delays.erase(entry);
    }
  }

#ifdef FATE_EXTRA_TRACY
  {
    ZoneScopedN("Show map part");
    if (TracyIsConnected) {
      const std::string text = std::format(
          "delayed {}, time limited {}", delays, (time_limited ? 1 : 0));
      ZoneText(text.data(), text.size());
    }
    state.show_map(world, level, time_limited);
  }
#else
  state.show_map(world, level, time_limited);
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
    const uint8_t* const show_map =
        pattern_scan::FindUniquePattern(text.begin, text.size, SHOW_MAP_PATTERN);
    const uint8_t* const update_maps =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_MAPS_PATTERN);
    const uint8_t* const engine_tick_capture_sky = pattern_scan::FindUniquePattern(
        text.begin, text.size, ENGINE_TICK_CAPTURE_SKY_PATTERN);
    const uint8_t* const engine_tick_update_maps = pattern_scan::FindUniquePattern(
        text.begin, text.size, ENGINE_TICK_UPDATE_MAPS_PATTERN);
    const uint8_t* const viewport_draw_update_maps = pattern_scan::FindUniquePattern(
        text.begin, text.size, VIEWPORT_DRAW_UPDATE_MAPS_PATTERN);
    const uint8_t* const map_state_update_show_map = pattern_scan::FindUniquePattern(
        text.begin, text.size, MAP_STATE_UPDATE_SHOW_MAP_PATTERN);
    if (wait_for_frame == nullptr
        || capture_sky == nullptr
        || show_map == nullptr
        || update_maps == nullptr
        || engine_tick_capture_sky == nullptr
        || engine_tick_update_maps == nullptr
        || viewport_draw_update_maps == nullptr
        || map_state_update_show_map == nullptr) {
      renodx::utils::log::w(
          "fate-extra spread_loading: one or more patterns were not found; Spread Battle Loading unavailable.");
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
    if (!call_targets(engine_tick_capture_sky, 0x10u, capture_sky)
        || !call_targets(engine_tick_update_maps, 0x10u, update_maps)
        || !call_targets(viewport_draw_update_maps, 0x0Du, update_maps)
        || !call_targets(map_state_update_show_map, 0x0Fu, show_map)) {
      renodx::utils::log::w(
          "fate-extra spread_loading: call site checks do not match; Spread Battle Loading unavailable.");
      return;
    }

    const std::size_t capture_sky_offset = static_cast<std::size_t>(capture_sky - text.begin);
    const auto capture_global = [&](std::size_t offset) -> int32_t* {
      if (capture_sky_offset + offset + 7u > text.size) return nullptr;
      const uint8_t* const instruction = capture_sky + offset;
      if (instruction[0] != 0x83 || instruction[1] != 0x3D || instruction[6] != 0x00) {
        return nullptr;
      }
      int32_t displacement = 0;
      std::memcpy(&displacement, instruction + 2u, sizeof(displacement));
      return reinterpret_cast<int32_t*>(
          reinterpret_cast<intptr_t>(instruction + 7u) + displacement);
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

    state.wait_for_frame = reinterpret_cast<WaitForFrame>(const_cast<uint8_t*>(wait_for_frame));
    state.capture_sky = reinterpret_cast<CaptureSky>(const_cast<uint8_t*>(capture_sky));
    state.show_map = reinterpret_cast<ShowMap>(const_cast<uint8_t*>(show_map));
    state.update_maps = reinterpret_cast<UpdateMaps>(const_cast<uint8_t*>(update_maps));
    state.capture_sky_return = engine_tick_capture_sky + 0x10u + 5u;
    state.update_maps_engine_return = engine_tick_update_maps + 0x10u + 5u;
    state.update_maps_viewport_return = viewport_draw_update_maps + 0x0Du + 5u;
    state.show_map_return = map_state_update_show_map + 0x0Fu + 5u;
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
        renodx::utils::detour::Function(&state.show_map, &HookShowMap),
        renodx::utils::detour::Function(&state.update_maps, &HookUpdateMaps),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.wait_for_frame = nullptr;
    state.capture_sky = nullptr;
    state.show_map = nullptr;
    state.update_maps = nullptr;
    state.capture_sky_return = nullptr;
    state.update_maps_engine_return = nullptr;
    state.update_maps_viewport_return = nullptr;
    state.show_map_return = nullptr;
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
          renodx::utils::detour::Function(&state.show_map, &HookShowMap),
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
  state.sky_first_delay = {};
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::spread_loading
