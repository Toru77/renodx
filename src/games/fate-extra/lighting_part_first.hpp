#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <tracy/Tracy.hpp>
#endif

namespace fate_extra::lighting_part_first {

using AddToWorld = void(__fastcall*)(uint8_t* world, uint8_t* level, const void* transform, bool time_limited);

struct State {
  AddToWorld add_to_world = nullptr;
  reshade::api::device* device = nullptr;
  bool available = false;
  bool installed = false;
  bool pass_active = false;
  bool turning_away_allowed = false;
  bool turned_away_in_pass = false;
  uint8_t* waiting_for = nullptr;
  std::vector<uint8_t*> turned_away_parts;
};
inline State state;

struct PassState {
  bool pass_active = false;
  bool turning_away_allowed = false;
  bool turned_away_in_pass = false;
};

inline constexpr std::array<int, 36> ADD_TO_WORLD_PATTERN = {
    0x48, 0x89, 0x54, 0x24, 0x10, 0x55, 0x53, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x8D, 0x6C, 0x24, 0xD9, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xF1, 0x0F,
    0x29, 0x7C, 0x24, 0x70,
};

inline constexpr std::array<int, 30> ADD_TO_WORLD_CALLER_PATTERN = {
    0x44, 0x0F, 0xB6, 0x8B, 0xBA, 0x00, 0x00, 0x00, 0x4C, 0x8D, 0x83, 0x80, 0x00, 0x00, 0x00, 0x41,
    0xF6, 0xD1, 0x49, 0x8B, 0xCA, 0x41, 0xC0, 0xE9, 0x07, 0xE8, -1, -1, -1, -1,
};

inline void ClearWaiting() {
  state.waiting_for = nullptr;
  state.turned_away_parts.clear();
}

inline PassState BeginPass() {
  const PassState previous = {
      .pass_active = state.pass_active,
      .turning_away_allowed = state.turning_away_allowed,
      .turned_away_in_pass = state.turned_away_in_pass,
  };
  state.pass_active = true;
  state.turning_away_allowed = true;
  state.turned_away_in_pass = false;
  return previous;
}

inline void EndPass(const PassState& previous) {
  state.pass_active = previous.pass_active;
  state.turning_away_allowed = previous.turning_away_allowed;
  state.turned_away_in_pass = previous.turned_away_in_pass;
}

inline void __fastcall HookAddToWorld(uint8_t* world, uint8_t* level, const void* transform, bool time_limited) {
  if (options::add_lighting_part_first == 0.f || world == nullptr) {
    state.add_to_world(world, level, transform, time_limited);
    return;
  }

  const auto has_active_lighting_part = [world]() {
    uint8_t** levels = nullptr;
    int32_t level_count = 0;
    std::memcpy(&levels, world + 0x138, sizeof(levels));
    std::memcpy(&level_count, world + 0x140, sizeof(level_count));
    if (levels == nullptr) return false;
    for (int32_t i = 0; i < level_count; ++i) {
      uint8_t* entry = nullptr;
      std::memcpy(&entry, levels + i, sizeof(entry));
      if (entry == nullptr) continue;
      uint8_t flags = 0u;
      std::memcpy(&flags, entry + 0x1F4, sizeof(flags));
      if ((flags & 0x21u) == 0x21u) return true;
    }
    return false;
  };
  const auto find_coming_lighting_part = [world]() -> uint8_t* {
    uint8_t** streaming_levels = nullptr;
    int32_t streaming_count = 0;
    std::memcpy(&streaming_levels, world + 0x88, sizeof(streaming_levels));
    std::memcpy(&streaming_count, world + 0x90, sizeof(streaming_count));
    if (streaming_levels == nullptr) return nullptr;
    for (int32_t i = 0; i < streaming_count; ++i) {
      uint8_t* streaming = nullptr;
      std::memcpy(&streaming, streaming_levels + i, sizeof(streaming));
      if (streaming == nullptr) continue;
      uint8_t current_state = 0u;
      uint8_t target_state = 0u;
      std::memcpy(&current_state, streaming + 0xB8, sizeof(current_state));
      std::memcpy(&target_state, streaming + 0xB9, sizeof(target_state));
      if ((current_state != 4u && current_state != 5u) || target_state != 3u) continue;
      uint8_t* candidate = nullptr;
      std::memcpy(&candidate, streaming + 0x128, sizeof(candidate));
      if (candidate == nullptr) continue;
      uint8_t flags = 0u;
      std::memcpy(&flags, candidate + 0x1F4, sizeof(flags));
      if ((flags & 0x01u) == 0u || (flags & 0x20u) != 0u) continue;
      return candidate;
    }
    return nullptr;
  };

  const bool active_lighting_part = has_active_lighting_part();
  uint8_t* const coming_lighting_part = find_coming_lighting_part();
  if (active_lighting_part || coming_lighting_part == nullptr) {
    ClearWaiting();
  } else if (coming_lighting_part != state.waiting_for) {
    ClearWaiting();
    state.waiting_for = coming_lighting_part;
  }

  if (!active_lighting_part
      && coming_lighting_part != nullptr
      && level != nullptr
      && state.pass_active
      && state.turning_away_allowed) {
    uint8_t level_flags = 0u;
    std::memcpy(&level_flags, level + 0x1F4, sizeof(level_flags));
    uint8_t* active_level = nullptr;
    std::memcpy(&active_level, world + 0xD0, sizeof(active_level));
    if ((level_flags & 0x01u) == 0u
        && active_level == nullptr
        && std::find(state.turned_away_parts.begin(), state.turned_away_parts.end(), level)
               == state.turned_away_parts.end()) {
      state.turned_away_parts.push_back(level);
      state.turned_away_in_pass = true;
#ifdef FATE_EXTRA_TRACY
      if (TracyIsConnected) {
        TracyMessage("Map part waits for lighting part", sizeof("Map part waits for lighting part") - 1);
      }
#endif
      return;
    }
  }

  state.add_to_world(world, level, transform, time_limited);
  if (has_active_lighting_part() || find_coming_lighting_part() == nullptr) {
    ClearWaiting();
  }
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
          "fate-extra lighting_part_first: main module .text section is unavailable; "
          "Add Lighting Part First unavailable.");
      return;
    }
    const uint8_t* const add_to_world =
        pattern_scan::FindUniquePattern(text.begin, text.size, ADD_TO_WORLD_PATTERN);
    const uint8_t* const call_site =
        pattern_scan::FindUniquePattern(text.begin, text.size, ADD_TO_WORLD_CALLER_PATTERN);
    if (add_to_world == nullptr || call_site == nullptr) {
      renodx::utils::log::w(
          "fate-extra lighting_part_first: one or more patterns were not found; "
          "Add Lighting Part First unavailable.");
      return;
    }
    const std::size_t call_site_offset = static_cast<std::size_t>(call_site - text.begin);
    if (call_site_offset + 0x1Eu > text.size || call_site[0x19u] != 0xE8) {
      renodx::utils::log::w(
          "fate-extra lighting_part_first: call site checks do not match; "
          "Add Lighting Part First unavailable.");
      return;
    }
    int32_t displacement = 0;
    std::memcpy(&displacement, call_site + 0x1Au, sizeof(displacement));
    const intptr_t target_offset =
        static_cast<intptr_t>(call_site_offset + 0x1Eu) + displacement;
    if (target_offset < 0
        || static_cast<std::size_t>(target_offset) >= text.size
        || text.begin + target_offset != add_to_world) {
      renodx::utils::log::w(
          "fate-extra lighting_part_first: call site checks do not match; "
          "Add Lighting Part First unavailable.");
      return;
    }
    state.add_to_world = reinterpret_cast<AddToWorld>(const_cast<uint8_t*>(add_to_world));
    state.available = true;
  }

  if (!state.available || state.add_to_world == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.add_to_world, &HookAddToWorld),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.add_to_world = nullptr;
    state.available = false;
    state.device = nullptr;
    ClearWaiting();
    state.pass_active = false;
    state.turning_away_allowed = false;
    state.turned_away_in_pass = false;
    renodx::utils::log::e("fate-extra lighting_part_first: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.add_to_world != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.add_to_world, &HookAddToWorld),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra lighting_part_first: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  ClearWaiting();
  state.pass_active = false;
  state.turning_away_allowed = false;
  state.turned_away_in_pass = false;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::lighting_part_first
