#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./lighting_updates.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#include "./map_part_stats.hpp"
#endif

namespace fate_extra::early_light_textures {

using namespace std::string_view_literals;

using CreateLater = void(__fastcall*)(uint8_t* resource);
using FindLightData = uint8_t*(__fastcall*)(uint8_t* registry, const void* guid);

struct State {
  CreateLater create_later = nullptr;
  FindLightData find_light_data = nullptr;
  bool available = false;
  std::vector<uint8_t*> registries;
};
inline State state;

inline constexpr std::array<int, 77> CREATE_LATER_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0xD9, 0xE8, -1, -1, -1, -1, 0x84,
    0xC0, 0x75, 0x23, 0x38, 0x05, -1, -1, -1, -1, 0x75, 0x2F, 0x38, 0x05, -1, -1,
    -1, -1, 0x74, 0x13, 0xFF, 0x15, -1, -1, -1, -1, 0x3B, 0x05, -1, -1, -1,
    -1, 0x0F, 0x94, 0xC0, 0x84, 0xC0, 0x74, 0x14, 0xE8, -1, -1, -1, -1, 0x48, 0x8B,
    0x03, 0x48, 0x8B, 0xCB, 0x48, 0x83, 0xC4, 0x40, 0x5B, 0x48, 0xFF, 0x60, 0x28, 0x33,
    0xD2, 0x48, 0x8D,
};

inline constexpr std::array<int, 42> FIND_LIGHT_DATA_PATTERN = {
    0x48, 0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4C, 0x24, 0x08, 0x48, 0x83, 0xEC, 0x58,
    0x48, 0x8B, 0x44, 0x24, 0x60, 0x48, 0x05, 0xD0, 0x00, 0x00, 0x00, 0x48, 0x89, 0x44,
    0x24, 0x40, 0x4C, 0x8B, 0x44, 0x24, 0x68, 0x48, 0x8D, 0x54, 0x24, 0x24, 0x48, 0x8B,
};

inline constexpr std::array<int, 37> INIT_RESOURCE_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x08, 0xFF, 0x48, 0x8B, 0xD9, 0x0F, 0x85, -1,
    -1, -1, -1, 0x48, 0x89, 0x74, 0x24, 0x30, 0x48, 0x89, 0x7C, 0x24, 0x38, 0xE8, -1, -1,
    -1, -1, 0x48, 0x8B, 0xF8,
};

inline constexpr std::array<int, 36> ENGINE_TICK_CAPTURE_SKY_PATTERN = {
    0xE8, -1, -1, -1, -1, 0x84, 0xC0, 0x74, 0x20, 0x49, 0x8B, 0x8D, 0x80, 0x02, 0x00, 0x00,
    0xE8, -1, -1, -1, -1, 0x49, 0x8B, 0x8D, 0x80, 0x02, 0x00, 0x00, 0x45, 0x33, 0xC9, 0x45,
    0x33, 0xC0, 0x33, 0xD2,
};

inline constexpr std::array<pattern_scan::ByteCheck, 3> ENGINE_TICK_FIRST_CALL_CHECKS = {{
    {.offset = 0x14, .bytes = "\x48\x8B\xB9\x88\x00\x00\x00"sv},  // UWorld streaming level list
    {.offset = 0x1B, .bytes = "\x48\x63\x81\x90\x00\x00\x00"sv},  // UWorld streaming level count
    {.offset = 0x57, .bytes = "\x48\x8B\xB3\x28\x01\x00\x00"sv},  // ULevelStreaming loaded level
}};

inline constexpr std::array<pattern_scan::ByteCheck, 5> LIGHT_LEVEL_CHECKS = {{
    {.offset = 0x7F, .bytes = "\x48\x8B\xBB\xE0\x01\x00\x00"sv},  // ULevel light data registry
    {.offset = 0xB2, .bytes = "\x0F\x10\x83\xD0\x01\x00\x00"sv},  // ULevel build id
    {.offset = 0xCD, .bytes = "\x48\x8B\x8B\x48\x01\x00\x00"sv},  // ULevel light volume
    {.offset = 0xD4, .bytes = "\x80\x79\x08\x00"sv},  // FPrecomputedVolumetricLightmap in scene flag
    {.offset = 0xF4, .bytes = "\x48\x3B\x5A\x30"sv},  // UWorld persistent level
}};

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;

  static bool scanned = false;
  if (scanned) return;
  scanned = true;
  const auto text = pattern_scan::GetMainModuleText();
  if (text.status != pattern_scan::MainModuleTextStatus::OK) {
    renodx::utils::log::w(
        "fate-extra early_light_textures: main module .text section is unavailable; "
        "Create Light Textures Early unavailable.");
    return;
  }
  const uint8_t* const create_later =
      pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_LATER_PATTERN);
  const uint8_t* const find_light_data =
      pattern_scan::FindUniquePattern(text.begin, text.size, FIND_LIGHT_DATA_PATTERN);
  const uint8_t* const init_resource =
      pattern_scan::FindUniquePattern(text.begin, text.size, INIT_RESOURCE_PATTERN);
  const uint8_t* const engine_tick_capture_sky =
      pattern_scan::FindUniquePattern(text.begin, text.size, ENGINE_TICK_CAPTURE_SKY_PATTERN);
  const uint8_t* const rebuild_lighting =
      pattern_scan::FindUniquePattern(text.begin, text.size, lighting_updates::REBUILD_LIGHTING_PATTERN);
  if (create_later == nullptr || find_light_data == nullptr || init_resource == nullptr
      || engine_tick_capture_sky == nullptr || rebuild_lighting == nullptr) {
    renodx::utils::log::w(
        "fate-extra early_light_textures: one or more patterns were not found; "
        "Create Light Textures Early unavailable.");
    return;
  }
  const uint8_t* const engine_tick_first_call =
      pattern_scan::ResolveCall(text, engine_tick_capture_sky);
  const uint8_t* const light_level = pattern_scan::ResolveCall(text, rebuild_lighting + 0xAFu);
  if (engine_tick_first_call == nullptr || light_level == nullptr
      || !pattern_scan::MatchesAll(text, engine_tick_first_call, ENGINE_TICK_FIRST_CALL_CHECKS)
      || !pattern_scan::MatchesAll(text, light_level, LIGHT_LEVEL_CHECKS)) {
    renodx::utils::log::w(
        "fate-extra early_light_textures: field checks do not match; "
        "Create Light Textures Early unavailable.");
    return;
  }
  state.create_later = reinterpret_cast<CreateLater>(const_cast<uint8_t*>(create_later));
  state.find_light_data = reinterpret_cast<FindLightData>(const_cast<uint8_t*>(find_light_data));
  state.available = true;
}

inline void OnMapsUpdated(uint8_t* world) {
  if (options::create_light_textures_early == 0.f || !state.available || world == nullptr) return;
  uint8_t* levels = nullptr;
  int32_t level_count = 0;
  std::memcpy(&levels, world + 0x88, sizeof(levels));
  std::memcpy(&level_count, world + 0x90, sizeof(level_count));
  if (levels == nullptr || level_count <= 0) return;
  uint8_t* persistent_level = nullptr;
  std::memcpy(&persistent_level, world + 0x30, sizeof(persistent_level));

  const auto level_at = [levels](int32_t index) -> uint8_t* {
    uint8_t* streaming_level = nullptr;
    std::memcpy(
        &streaming_level,
        levels + static_cast<std::size_t>(index) * sizeof(uint8_t*),
        sizeof(streaming_level));
    if (streaming_level == nullptr) return nullptr;
    uint8_t* level = nullptr;
    std::memcpy(&level, streaming_level + 0x128, sizeof(level));
    return level;
  };

  const auto is_hidden_part = [persistent_level](uint8_t* level) -> bool {
    if (level == nullptr || level == persistent_level) return false;
    uint8_t* volume = nullptr;
    std::memcpy(&volume, level + 0x148, sizeof(volume));
    if (volume == nullptr) return false;
    uint8_t in_scene = 0u;
    std::memcpy(&in_scene, volume + 8, sizeof(in_scene));
    return in_scene == 0u;
  };

  bool has_hidden_part = false;
  for (int32_t i = 0; i < level_count; ++i) {
    if (is_hidden_part(level_at(i))) {
      has_hidden_part = true;
      break;
    }
  }
  if (!has_hidden_part) return;

  state.registries.clear();
  for (int32_t i = 0; i < level_count; ++i) {
    uint8_t* const level = level_at(i);
    if (level == nullptr || level == persistent_level) continue;
    uint8_t* registry = nullptr;
    std::memcpy(&registry, level + 0x1E0, sizeof(registry));
    if (registry == nullptr) continue;
    if (std::find(state.registries.begin(), state.registries.end(), registry) != state.registries.end()) {
      continue;
    }
    state.registries.push_back(registry);
  }

#ifdef FATE_EXTRA_TRACY
  int32_t hidden_maps_with_textures = 0;
  bool created = false;
#endif
  for (int32_t i = 0; i < level_count; ++i) {
    uint8_t* const level = level_at(i);
    if (!is_hidden_part(level)) continue;
    uint8_t* own_registry = nullptr;
    std::memcpy(&own_registry, level + 0x1E0, sizeof(own_registry));
    alignas(16) uint8_t guid[16] = {};
    std::memcpy(guid, level + 0x1D0, sizeof(guid));
#ifdef FATE_EXTRA_TRACY
    bool found_data = false;
    bool missing_textures = false;
#endif
    const auto lookup = [&](uint8_t* registry) -> bool {
      if (registry == nullptr) return false;
      uint8_t* const data = state.find_light_data(registry, guid);
      if (data == nullptr) return false;
#ifdef FATE_EXTRA_TRACY
      found_data = true;
#endif
      int32_t resource_index = 0;
      std::memcpy(&resource_index, data + 8, sizeof(resource_index));
      if (resource_index != -1) return false;
#ifdef FATE_EXTRA_TRACY
      missing_textures = true;
      if (!created) {
        ZoneScopedN("Create light textures early");
        if (TracyIsConnected) {
          int32_t width = 0;
          int32_t height = 0;
          int32_t depth = 0;
          std::memcpy(&width, data + 0x7c, sizeof(width));
          std::memcpy(&height, data + 0x80, sizeof(height));
          std::memcpy(&depth, data + 0x84, sizeof(depth));
          const std::string level_name = map_part_stats::LevelName(level);
          const std::string text =
              level_name.empty()
                  ? std::format("{}x{}x{} bricks", width, height, depth)
                  : std::format("{}, {}x{}x{} bricks", level_name, width, height, depth);
          ZoneText(text.data(), text.size());
        }
        state.create_later(data);
        created = true;
      }
      return false;
#else
      state.create_later(data);
      return true;
#endif
    };
    if (lookup(own_registry)) return;
    for (uint8_t* const registry : state.registries) {
      if (registry == own_registry) continue;
      if (lookup(registry)) return;
    }
#ifdef FATE_EXTRA_TRACY
    if (found_data && !missing_textures) {
      ++hidden_maps_with_textures;
    }
#endif
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    TracyPlot("Hidden maps with light textures", static_cast<int64_t>(hidden_maps_with_textures));
  }
#endif
}

}  // namespace fate_extra::early_light_textures
