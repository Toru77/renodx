#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./last_text_only.hpp"
#include "./pattern_scan.hpp"
#include "./script_stats.hpp"

namespace fate_extra::update_stats {

using namespace std::string_view_literals;

using ComponentTick = void(__fastcall*)(
    uint8_t* tick_function, float delta, uint32_t tick_type, uint32_t thread, const void* completion);
using ActorTick = void(__fastcall*)(
    uint8_t* tick_function, float delta, uint32_t tick_type, uint32_t thread, const void* completion);
using CharacterFunction = uint64_t(__fastcall*)(uint8_t* character, bool value);
using SpawnTalkCharacter = void(__fastcall*)(void* context, void* script_frame, void** result);
// The game passes the character name by value.
using RequestPreloadCharacter = uint64_t(__fastcall*)(uint64_t character_name, void* options);
using RequestPreloadCharacterDefault = uint64_t(__fastcall*)(uint64_t character_name);
using RequestAsset = uint8_t(__fastcall*)(uint8_t* context, uint8_t* soft_path);
using WasRecentlyRendered = bool(__fastcall*)(uint8_t* actor, float tolerance);
using ParseText = uint64_t(__fastcall*)(uint64_t widget, uint64_t text);
using ClearOldCharacters = uint64_t(__fastcall*)(uint64_t widget);
using CreateCharacters = uint64_t(__fastcall*)(uint64_t widget, uint64_t first, uint64_t last, uint64_t clear);
using GenerateTextCall = void(__fastcall*)(uint8_t* context, uint8_t* stack, void* result);

struct OwnerStats {
  std::string class_name;
  std::string instance_name;
  bool named = false;
  uint64_t updates = 0u;
  int64_t total_ticks = 0;
  std::unordered_map<std::string, int64_t> component_ticks;
  uint64_t visible_ticks = 0u;
  double moved = 0.0;
  float position[3] = {};
  bool has_position = false;
  uint64_t last_sample_tick = 0u;
  bool has_sample_tick = false;
};

struct State {
  ComponentTick component_tick = nullptr;
  ActorTick actor_tick = nullptr;
  CharacterFunction character_function = nullptr;
  SpawnTalkCharacter spawn_talk_character = nullptr;
  RequestPreloadCharacter request_preload_character = nullptr;
  RequestPreloadCharacterDefault request_preload_character_default = nullptr;
  RequestAsset request_asset = nullptr;
  WasRecentlyRendered was_recently_rendered = nullptr;
  GenerateTextCall generate_text_call = nullptr;
  ParseText parse_text = nullptr;
  ClearOldCharacters clear_old_characters = nullptr;
  CreateCharacters create_characters = nullptr;
  reshade::api::device* device = nullptr;
  int64_t qpc_frequency = 0;
  uint32_t depth = 0u;
  uint64_t tick_index = 0u;
  uint32_t window_ticks = 0u;
  uint8_t* last_actor = nullptr;
  int32_t last_actor_index = -1;
  std::unordered_map<const void*, OwnerStats> owners;
  bool installed = false;
};
inline State state;

inline constexpr tracy::SourceLocationData UNKNOWN_CLASS_SOURCE = {
    "Unknown class", "Update stats", __FILE__, static_cast<uint32_t>(__LINE__), 0u};
inline thread_local std::unordered_map<const void*, script_stats::ZoneSource> class_sources;

inline constexpr std::array<int, 63> COMPONENT_TICK_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48,
    0x83, 0xEC, 0x30, 0x48, 0x8B, 0x59, 0x28, 0x41, 0x8B, 0xF0, 0x0F, 0x29, 0x74, 0x24, 0x20, 0x0F, 0x28,
    0xF1, 0x48, 0x8B, 0xF9, 0x0F, 0xB6, 0xAB, 0x89, 0x00, 0x00, 0x00, 0x48, 0x85, 0xDB, 0x0F, 0x84, -1,
    -1, -1, -1, 0x8B, 0x43, 0x0C, 0x3B, 0x05, -1, -1, -1, -1,
};

inline constexpr std::array<int, 45> ACTOR_TICK_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x4C, 0x8B, 0x49, 0x28, 0x41, 0x8B, 0xF8,
    0x0F, 0x29, 0x74, 0x24, 0x20, 0x0F, 0x28, 0xF1, 0x48, 0x8B, 0xD9, 0x4D, 0x85, 0xC9, 0x74, 0x74, 0x41,
    0x8B, 0x41, 0x0C, 0x3B, 0x05, -1, -1, -1, -1, 0x7D, 0x2A,
};

inline constexpr std::array<int, 47> CHARACTER_FUNCTION_PATTERN = {
    0x40, 0x55, 0x57, 0x41, 0x55, 0x48, 0x8D, 0xAC, 0x24, 0x70, 0xFE, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0x90,
    0x02, 0x00, 0x00, 0x4C, 0x8B, 0x89, 0xF0, 0x02, 0x00, 0x00, 0x44, 0x0F, 0xB6, 0xEA, 0x48, 0x8B, 0xF9,
    0x4D, 0x85, 0xC9, 0x0F, 0x84, -1, -1, -1, -1, 0x41, 0x8B, 0x41, 0x0C,
};

inline constexpr std::array<int, 66> SPAWN_TALK_CHARACTER_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48,
    0x8D, 0xAC, 0x24, 0x70, 0xFF, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xB0, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x05,
    -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x85, 0x80, 0x00, 0x00, 0x00, 0x33, 0xF6, 0x4C, 0x89,
    0x45, 0x30, 0x48, 0x89, 0x75, 0xC0, 0x48, 0x8B, 0xDA, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 45> REQUEST_PRELOAD_CHARACTER_PATTERN = {
    0x48, 0x89, 0x4C, 0x24, 0x08, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA, 0xE8, -1, -1,
    -1, -1, 0x48, 0x85, 0xC0, 0x74, 0x10, 0x4C, 0x8B, 0xC3, 0x48, 0x8D, 0x54, 0x24, 0x30, 0x48,
    0x8B, 0xC8, 0xE8, -1, -1, -1, -1, 0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3,
};

inline constexpr std::array<int, 37> REQUEST_PRELOAD_CHARACTER_DEFAULT_PATTERN = {
    0x48, 0x89, 0x4C, 0x24, 0x08, 0x48, 0x83, 0xEC, 0x28, 0xE8, -1, -1, -1, -1, 0x48, 0x85, 0xC0,
    0x74, 0x0D, 0x48, 0x8D, 0x54, 0x24, 0x30, 0x48, 0x8B, 0xC8, 0xE8, -1, -1, -1, -1, 0x48, 0x83,
    0xC4, 0x28, 0xC3,
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> REQUEST_PRELOAD_CHARACTER_TARGET_CHECKS = {{
    {.offset = 0u, .bytes = "\x40\x56\x48\x83\xEC\x40\x45\x0F\xB6\x10\x4C\x8B"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 1>
    REQUEST_PRELOAD_CHARACTER_DEFAULT_TARGET_CHECKS = {{
        {.offset = 0u, .bytes = "\x48\x89\x5C\x24\x08\x48\x89\x74\x24\x10\x48\x89"sv},
    }};

inline constexpr std::array<int, 32> REQUEST_ASSET_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA, 0x4C, 0x8B, 0xC9, 0x48, 0x85, 0xC9, 0x0F, 0x84,
    -1, -1, -1, -1, 0x8B, 0x41, 0x0C, 0x3B, 0x05, -1, -1, -1, -1, 0x7D, 0x2C,
};

inline constexpr std::array<int, 71> WAS_RECENTLY_RENDERED_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0x01, 0x48, 0x8B, 0xD9, 0x0F,
    0x29, 0x7C, 0x24, 0x20, 0x0F, 0x28, 0xF9, 0xFF, 0x90, 0x60, 0x01, 0x00, 0x00, 0x48, 0x8B, 0xF8, 0x48,
    0x85, 0xC0, 0x74, 0x4C, 0x48, 0x8B, 0x13, 0x48, 0x8B, 0xCB, 0x0F, 0x29, 0x74, 0x24, 0x30, 0xF3, 0x0F,
    0x10, 0xB0, 0xB0, 0x05, 0x00, 0x00, 0xFF, 0x92, 0xF8, 0x05, 0x00, 0x00, 0xF3, 0x0F, 0x58, 0x35, -1,
    -1, -1, -1,
};

inline constexpr std::array<int, 63> PARSE_TEXT_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x4C,
    0x89, 0x74, 0x24, 0x20, 0x55, 0x48, 0x8D, 0x6C, 0x24, 0xA9, 0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00,
    0x00, 0x48, 0x8B, 0xF9, 0x48, 0x8B, 0xDA, 0x48, 0x81, 0xC1, 0x30, 0x05, 0x00, 0x00, 0xE8, -1,
    -1, -1, -1, 0x48, 0x8B, 0xD3, 0x48, 0x8D, 0x4D, 0xC7, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 43> CLEAR_OLD_CHARACTERS_PATTERN = {
    0x48, 0x8B, 0xC4, 0x48, 0x83, 0xEC, 0x48, 0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x70, 0x18, 0x48,
    0x89, 0x78, 0xF8, 0x4C, 0x89, 0x60, 0xF0, 0x4C, 0x89, 0x68, 0xE8, 0x4C, 0x89, 0x70, 0xE0, 0x4C,
    0x8B, 0xF1, 0x4C, 0x89, 0x78, 0xD8, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 63> CREATE_CHARACTERS_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x6C, 0x24, 0x20, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55,
    0x41, 0x56, 0x48, 0x83, 0xEC, 0x60, 0x45, 0x33, 0xF6, 0x4C, 0x63, 0xE2, 0x41, 0x8B, 0xF0, 0x48,
    0x8B, 0xF9, 0x45, 0x84, 0xC9, 0x74, 0x40, 0x48, 0x81, 0xC1, 0x38, 0x04, 0x00, 0x00, 0x44, 0x89,
    0x71, 0x08, 0x44, 0x39, 0x71, 0x0C, 0x74, 0x07, 0x33, 0xD2, 0xE8, -1, -1, -1, -1,
};

inline std::string ClassName(const void* object) {
  if (object == nullptr) return {};
  const void* class_object = nullptr;
  std::memcpy(&class_object, static_cast<const uint8_t*>(object) + 0x10, sizeof(class_object));
  return game_objects::ObjectName(class_object);
}

inline double TicksToUs(int64_t ticks) {
  if (state.qpc_frequency <= 0) return 0.0;
  return static_cast<double>(ticks) * 1000000.0 / static_cast<double>(state.qpc_frequency);
}

inline OwnerStats& GetOwner(const void* key) {
  OwnerStats& owner = state.owners.try_emplace(key).first->second;
  if (!owner.named) {
    owner.named = true;
    owner.class_name = ClassName(key);
    owner.instance_name = game_objects::ObjectName(key);
  }
  return owner;
}

inline void SampleOwner(OwnerStats& owner, const void* owner_key, uint8_t* actor) {
  if (owner.has_sample_tick && owner.last_sample_tick == state.tick_index) return;
  owner.last_sample_tick = state.tick_index;
  owner.has_sample_tick = true;
  if (owner_key == nullptr || !game_objects::IsUsable(owner_key)) return;
  if (actor == nullptr) return;
  const void* root = nullptr;
  std::memcpy(&root, actor + 0x130, sizeof(root));
  if (root != nullptr) {
    float position[3] = {};
    std::memcpy(position, static_cast<const uint8_t*>(root) + 0x1D0, sizeof(position));
    if (owner.has_position) {
      const double dx = static_cast<double>(position[0]) - owner.position[0];
      const double dy = static_cast<double>(position[1]) - owner.position[1];
      const double dz = static_cast<double>(position[2]) - owner.position[2];
      owner.moved += std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    std::memcpy(owner.position, position, sizeof(owner.position));
    owner.has_position = true;
  }
  if (state.was_recently_rendered != nullptr && state.was_recently_rendered(actor, 0.2f)) {
    ++owner.visible_ticks;
  }
}

inline void __fastcall HookComponentTick(
    uint8_t* tick_function, float delta, uint32_t tick_type, uint32_t thread, const void* completion) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.component_tick(tick_function, delta, tick_type, thread, completion);
    return;
  }
  uint8_t* component = nullptr;
  if (tick_function != nullptr) {
    std::memcpy(&component, tick_function + 0x28, sizeof(component));
  }
  uint8_t* actor = nullptr;
  if (component != nullptr) {
    std::memcpy(&actor, component + 0xA0, sizeof(actor));
  }
  const void* const key = actor != nullptr ? static_cast<const void*>(actor) : static_cast<const void*>(component);
  const void* const ticked = component != nullptr ? static_cast<const void*>(component) : static_cast<const void*>(actor);
  const void* class_object = nullptr;
  if (ticked != nullptr) {
    std::memcpy(&class_object, static_cast<const uint8_t*>(ticked) + 0x10, sizeof(class_object));
  }
  const tracy::SourceLocationData* zone_source = &UNKNOWN_CLASS_SOURCE;
  if (class_object != nullptr) {
    const script_stats::ZoneSource* const source =
        script_stats::GetZoneSource(class_sources, class_object, false, false, "HookComponentTick");
    if (source != nullptr && source->location != nullptr) {
      zone_source = source->location;
    }
  }
  const void* const owner_object =
      actor != nullptr ? static_cast<const void*>(actor) : static_cast<const void*>(component);
  const std::string owner_class = ClassName(owner_object);
  const std::string owner_name = game_objects::ObjectName(owner_object);
  const std::string component_name =
      component != nullptr ? game_objects::ObjectName(component) : std::string();
  std::string zone_text;
  if (!owner_class.empty() || !owner_name.empty() || !component_name.empty()) {
    zone_text = std::format("{}|{}|{}", owner_class, owner_name, component_name);
  }
  std::string component_class;
  OwnerStats* owner = nullptr;
  if (state.depth == 0u && key != nullptr) {
    component_class = component != nullptr ? ClassName(component) : std::string();
    owner = &GetOwner(key);
    SampleOwner(*owner, key, actor);
    state.depth = 1u;
  }
  LARGE_INTEGER start = {};
  LARGE_INTEGER end = {};
  {
    tracy::ScopedZone zone(zone_source, TRACY_CALLSTACK, true);
    if (!zone_text.empty()) zone.Text(zone_text.data(), zone_text.size());
    if (owner != nullptr) QueryPerformanceCounter(&start);
    state.component_tick(tick_function, delta, tick_type, thread, completion);
    if (owner != nullptr) QueryPerformanceCounter(&end);
  }
  if (owner != nullptr) {
    state.depth = 0u;
    const int64_t elapsed = end.QuadPart - start.QuadPart;
    ++owner->updates;
    owner->total_ticks += elapsed;
    owner->component_ticks[component_class] += elapsed;
  }
}

inline void __fastcall HookActorTick(
    uint8_t* tick_function, float delta, uint32_t tick_type, uint32_t thread, const void* completion) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.actor_tick(tick_function, delta, tick_type, thread, completion);
    return;
  }
  uint8_t* actor = nullptr;
  if (tick_function != nullptr) {
    std::memcpy(&actor, tick_function + 0x28, sizeof(actor));
  }
  int32_t actor_index = -1;
  const void* class_object = nullptr;
  if (actor != nullptr) {
    std::memcpy(&actor_index, actor + 0x0C, sizeof(actor_index));
    std::memcpy(&class_object, actor + 0x10, sizeof(class_object));
  }
  state.last_actor = actor;
  state.last_actor_index = actor_index;
  const tracy::SourceLocationData* zone_source = &UNKNOWN_CLASS_SOURCE;
  if (class_object != nullptr) {
    const script_stats::ZoneSource* const source =
        script_stats::GetZoneSource(class_sources, class_object, false, false, "HookActorTick");
    if (source != nullptr && source->location != nullptr) {
      zone_source = source->location;
    }
  }
  const std::string actor_name = actor != nullptr ? game_objects::ObjectName(actor) : std::string();
  OwnerStats* owner = nullptr;
  if (state.depth == 0u && actor != nullptr) {
    owner = &GetOwner(actor);
    SampleOwner(*owner, actor, actor);
    state.depth = 1u;
  }
  LARGE_INTEGER start = {};
  LARGE_INTEGER end = {};
  {
    tracy::ScopedZone zone(zone_source, TRACY_CALLSTACK, true);
    if (!actor_name.empty()) zone.Text(actor_name.data(), actor_name.size());
    if (owner != nullptr) QueryPerformanceCounter(&start);
    state.actor_tick(tick_function, delta, tick_type, thread, completion);
    if (owner != nullptr) QueryPerformanceCounter(&end);
  }
  if (owner != nullptr) {
    state.depth = 0u;
    const int64_t elapsed = end.QuadPart - start.QuadPart;
    ++owner->updates;
    owner->total_ticks += elapsed;
    owner->component_ticks["self"] += elapsed;
  }
}

inline uint64_t __fastcall HookCharacterFunction(uint8_t* character, bool value) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.character_function(character, value);
  }
  ZoneScopedN("Character function");
  const std::string class_name = ClassName(character);
  const std::string name = game_objects::ObjectName(character);
  const uint64_t result = state.character_function(character, value);
  if (!class_name.empty() || !name.empty()) {
    const std::string text = std::format("{}|{}|{}", class_name, name, (value ? 1 : 0));
    ZoneText(text.data(), text.size());
  }
  return result;
}

inline void __fastcall HookSpawnTalkCharacter(void* context, void* script_frame, void** result) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.spawn_talk_character(context, script_frame, result);
    return;
  }
  ZoneScopedN("Spawn talk character");
  state.spawn_talk_character(context, script_frame, result);
  if (result != nullptr && *result != nullptr) {
    const void* const character = *result;
    const std::string class_name = ClassName(character);
    const std::string name = game_objects::ObjectName(character);
    if (!class_name.empty() || !name.empty()) {
      const std::string text = std::format("{}|{}", class_name, name);
      ZoneText(text.data(), text.size());
    }
  }
}

inline uint64_t __fastcall HookRequestPreloadCharacter(uint64_t character_name, void* options) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.request_preload_character(character_name, options);
  }
  ZoneScopedN("Request character preload");
  const std::string name = game_objects::NameText(&character_name);
  const uint64_t result = state.request_preload_character(character_name, options);
  if (!name.empty()) {
    ZoneText(name.data(), name.size());
  }
  return result;
}

inline uint64_t __fastcall HookRequestPreloadCharacterDefault(uint64_t character_name) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.request_preload_character_default(character_name);
  }
  ZoneScopedN("Request character preload");
  const std::string name = game_objects::NameText(&character_name);
  const uint64_t result = state.request_preload_character_default(character_name);
  if (!name.empty()) {
    ZoneText(name.data(), name.size());
  }
  return result;
}

inline uint8_t __fastcall HookRequestAsset(uint8_t* context, uint8_t* soft_path) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.request_asset(context, soft_path);
  }
  ZoneScopedN("Request asset");
  const std::string asset_name = soft_path != nullptr ? game_objects::NameText(soft_path + 0x10) : std::string();
  const uint8_t result = state.request_asset(context, soft_path);
  if (!asset_name.empty()) {
    ZoneText(asset_name.data(), asset_name.size());
  }
  return result;
}

inline void __fastcall HookGenerateTextCall(uint8_t* context, uint8_t* stack, void* result) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.generate_text_call(context, stack, result);
    return;
  }
  ZoneScopedN("Generate text call");
  const void* node = nullptr;
  const void* object = nullptr;
  if (stack != nullptr) {
    std::memcpy(&node, stack + 0x10, sizeof(node));
    std::memcpy(&object, stack + 0x18, sizeof(object));
  }
  const std::string widget_class = ClassName(context);
  const std::string widget_name = game_objects::ObjectName(context);
  const std::string caller = game_objects::ObjectName(node);
  const std::string self_class = ClassName(object);
  const std::string self_name = game_objects::ObjectName(object);
  int32_t rows_before = 0;
  int32_t chars_before = 0;
  if (context != nullptr) {
    std::memcpy(&rows_before, context + 0x488, sizeof(rows_before));
    std::memcpy(&chars_before, context + 0x440, sizeof(chars_before));
  }
  state.generate_text_call(context, stack, result);
  int32_t rows_after = 0;
  int32_t chars_after = 0;
  if (context != nullptr) {
    std::memcpy(&rows_after, context + 0x488, sizeof(rows_after));
    std::memcpy(&chars_after, context + 0x440, sizeof(chars_after));
  }
  const std::string zone_text = std::format(
      "widget={}|{}|{:x} caller={} self={}|{} rows {} -> {} chars {} -> {}",
      widget_class, widget_name, reinterpret_cast<uintptr_t>(context), caller, self_class, self_name,
      rows_before, rows_after, chars_before, chars_after);
  ZoneText(zone_text.data(), zone_text.size());
}

inline uint64_t __fastcall HookParseText(uint64_t widget, uint64_t text) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.parse_text(widget, text);
  }
  ZoneScopedN("Parse text");
  int32_t widgets_before = 0;
  if (widget != 0u) {
    std::memcpy(&widgets_before, reinterpret_cast<const uint8_t*>(widget) + 0x450, sizeof(widgets_before));
  }
  const uint64_t result = state.parse_text(widget, text);
  int32_t widgets_after = 0;
  if (widget != 0u) {
    std::memcpy(&widgets_after, reinterpret_cast<const uint8_t*>(widget) + 0x450, sizeof(widgets_after));
  }
  const std::string zone_text = std::format("widgets {} -> {}", widgets_before, widgets_after);
  ZoneText(zone_text.data(), zone_text.size());
  return result;
}

inline uint64_t __fastcall HookClearOldCharacters(uint64_t widget) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.clear_old_characters(widget);
  }
  ZoneScopedN("Clear old characters");
  int32_t widgets_before = 0;
  if (widget != 0u) {
    std::memcpy(&widgets_before, reinterpret_cast<const uint8_t*>(widget) + 0x450, sizeof(widgets_before));
  }
  const uint64_t result = state.clear_old_characters(widget);
  int32_t widgets_after = 0;
  if (widget != 0u) {
    std::memcpy(&widgets_after, reinterpret_cast<const uint8_t*>(widget) + 0x450, sizeof(widgets_after));
  }
  const std::string zone_text = std::format("widgets {} -> {}", widgets_before, widgets_after);
  ZoneText(zone_text.data(), zone_text.size());
  return result;
}

inline uint64_t __fastcall HookCreateCharacters(
    uint64_t widget, uint64_t first, uint64_t last, uint64_t clear) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.create_characters(widget, first, last, clear);
  }
  ZoneScopedN("Create characters");
  int32_t widgets_before = 0;
  if (widget != 0u) {
    std::memcpy(&widgets_before, reinterpret_cast<const uint8_t*>(widget) + 0x450, sizeof(widgets_before));
  }
  const uint64_t result = state.create_characters(widget, first, last, clear);
  int32_t widgets_after = 0;
  if (widget != 0u) {
    std::memcpy(&widgets_after, reinterpret_cast<const uint8_t*>(widget) + 0x450, sizeof(widgets_after));
  }
  const std::string zone_text = std::format(
      "first={} last={} clear={} widgets {} -> {}",
      static_cast<uint32_t>(first), static_cast<uint32_t>(last), static_cast<uint32_t>(clear & 0xFFu),
      widgets_before, widgets_after);
  ZoneText(zone_text.data(), zone_text.size());
  return result;
}

inline void OnGameTick() {
  if (!TracyIsConnected) {
    state.owners.clear();
    state.window_ticks = 0u;
    state.tick_index = 0u;
    state.depth = 0u;
    state.last_actor = nullptr;
    state.last_actor_index = -1;
    return;
  }
  {
    ZoneScopedN("Update totals");
    std::size_t visible_owners = 0u;
    uint64_t updates = 0u;
    int64_t total_ticks = 0;
    for (const auto& [key, owner] : state.owners) {
      if (owner.visible_ticks > 0u) ++visible_owners;
      updates += owner.updates;
      total_ticks += owner.total_ticks;
    }
    const std::string text = std::format(
        "owners={} visible={} updates={} us={:.1f}",
        state.owners.size(), visible_owners, updates, TicksToUs(total_ticks));
    ZoneText(text.data(), text.size());
  }
  ++state.window_ticks;
  if (state.window_ticks >= 30u) {
    const uint32_t ticks = state.window_ticks;
    for (const auto& [key, owner] : state.owners) {
      const double average_us = TicksToUs(owner.total_ticks) / static_cast<double>(ticks);
      if (average_us < 3.0) continue;
      std::vector<std::pair<std::string, int64_t>> components(
          owner.component_ticks.begin(), owner.component_ticks.end());
      std::sort(components.begin(), components.end(), [](const auto& left, const auto& right) {
        return left.second > right.second;
      });
      std::string component_text;
      const std::size_t component_count = std::min<std::size_t>(components.size(), 8u);
      for (std::size_t i = 0u; i < component_count; ++i) {
        if (i != 0u) component_text.push_back(',');
        component_text += std::format("{}:{:.1f}", components[i].first, TicksToUs(components[i].second));
      }
      std::string text = std::format(
          "{}|{}|{:.1f},{:.1f},{:.1f}|moved={:.1f}|visible={}/{}|us={:.1f}|{}",
          owner.class_name, owner.instance_name,
          owner.position[0], owner.position[1], owner.position[2],
          owner.moved, owner.visible_ticks, ticks, average_us, component_text);
      if (text.size() > 65535u) text.resize(65535u);
      ZoneScopedN("Update owner");
      ZoneText(text.data(), text.size());
    }
    state.owners.clear();
    state.window_ticks = 0u;
  }
  ++state.tick_index;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  if (state.qpc_frequency <= 0) {
    LARGE_INTEGER frequency = {};
    if (QueryPerformanceFrequency(&frequency)) {
      state.qpc_frequency = frequency.QuadPart;
    }
  }
  game_objects::Initialize();
  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra update_stats: main module .text section is unavailable; update stats unavailable.");
      return;
    }
    const uint8_t* const component_tick =
        pattern_scan::FindUniquePattern(text.begin, text.size, COMPONENT_TICK_PATTERN);
    if (component_tick == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: component tick pattern not found; ComponentTick unavailable.");
    } else {
      state.component_tick = reinterpret_cast<ComponentTick>(const_cast<uint8_t*>(component_tick));
    }
    const uint8_t* const actor_tick =
        pattern_scan::FindUniquePattern(text.begin, text.size, ACTOR_TICK_PATTERN);
    if (actor_tick == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: actor tick pattern not found; ActorTick unavailable.");
    } else {
      state.actor_tick = reinterpret_cast<ActorTick>(const_cast<uint8_t*>(actor_tick));
    }
    const uint8_t* const character_function =
        pattern_scan::FindUniquePattern(text.begin, text.size, CHARACTER_FUNCTION_PATTERN);
    if (character_function == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: character function pattern not found; Character function unavailable.");
    } else {
      state.character_function = reinterpret_cast<CharacterFunction>(
          const_cast<uint8_t*>(character_function));
    }
    const uint8_t* const spawn_talk_character =
        pattern_scan::FindUniquePattern(text.begin, text.size, SPAWN_TALK_CHARACTER_PATTERN);
    if (spawn_talk_character == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: spawn talk character pattern not found; Spawn talk character unavailable.");
    } else {
      state.spawn_talk_character = reinterpret_cast<SpawnTalkCharacter>(
          const_cast<uint8_t*>(spawn_talk_character));
    }
    const uint8_t* const request_preload_character = pattern_scan::FindUniquePattern(
        text.begin, text.size, REQUEST_PRELOAD_CHARACTER_PATTERN,
        [&](const uint8_t* match) {
          const uint8_t* const target = pattern_scan::ResolveCall(text, match + 0x22);
          return pattern_scan::MatchesAll(
              text, target, REQUEST_PRELOAD_CHARACTER_TARGET_CHECKS);
        });
    if (request_preload_character == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: request preload character pattern not found; Request character preload unavailable.");
    } else {
      state.request_preload_character = reinterpret_cast<RequestPreloadCharacter>(
          const_cast<uint8_t*>(request_preload_character));
    }
    const uint8_t* const request_preload_character_default = pattern_scan::FindUniquePattern(
        text.begin, text.size, REQUEST_PRELOAD_CHARACTER_DEFAULT_PATTERN,
        [&](const uint8_t* match) {
          const uint8_t* const target = pattern_scan::ResolveCall(text, match + 0x1B);
          return pattern_scan::MatchesAll(
              text, target, REQUEST_PRELOAD_CHARACTER_DEFAULT_TARGET_CHECKS);
        });
    if (request_preload_character_default == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: request preload character default pattern not found; Request character preload unavailable.");
    } else {
      state.request_preload_character_default = reinterpret_cast<RequestPreloadCharacterDefault>(
          const_cast<uint8_t*>(request_preload_character_default));
    }
    const uint8_t* const request_asset =
        pattern_scan::FindUniquePattern(text.begin, text.size, REQUEST_ASSET_PATTERN);
    if (request_asset == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: request asset pattern not found; Request asset unavailable.");
    } else {
      state.request_asset = reinterpret_cast<RequestAsset>(const_cast<uint8_t*>(request_asset));
    }
    const uint8_t* const was_recently_rendered =
        pattern_scan::FindUniquePattern(text.begin, text.size, WAS_RECENTLY_RENDERED_PATTERN);
    if (was_recently_rendered == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: was recently rendered pattern not found; visibility sampling unavailable.");
    } else {
      state.was_recently_rendered = reinterpret_cast<WasRecentlyRendered>(
          const_cast<uint8_t*>(was_recently_rendered));
    }
    // last_text_only hooks the GenerateText body, so its pattern no longer matches after it installs.
    // Its unhooked wrapper still resolves to the original body.
    const uint8_t* generate_text_body = nullptr;
    if (last_text_only::state.generate_text_exec != nullptr) {
      generate_text_body = pattern_scan::ResolveCall(
          text, reinterpret_cast<const uint8_t*>(last_text_only::state.generate_text_exec) + 0x75);
    }
    if (generate_text_body == nullptr) {
      generate_text_body = pattern_scan::FindUniquePattern(
          text.begin, text.size, last_text_only::GENERATE_TEXT_PATTERN);
    }
    const uint8_t* const generate_text_call =
        generate_text_body == nullptr
            ? nullptr
            : pattern_scan::FindUniquePattern(
                  text.begin, text.size, last_text_only::GENERATE_TEXT_CALL_PATTERN,
                  [&](const uint8_t* match) {
                    return pattern_scan::ResolveCall(text, match + 0x75) == generate_text_body;
                  });
    if (generate_text_call == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: generate text call pattern not found; Generate text call unavailable.");
    } else {
      state.generate_text_call = reinterpret_cast<GenerateTextCall>(
          const_cast<uint8_t*>(generate_text_call));
    }
    const uint8_t* const parse_text =
        pattern_scan::FindUniquePattern(text.begin, text.size, PARSE_TEXT_PATTERN);
    if (parse_text == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: parse text pattern not found; Parse text unavailable.");
    } else {
      state.parse_text = reinterpret_cast<ParseText>(const_cast<uint8_t*>(parse_text));
    }
    const uint8_t* const clear_old_characters =
        pattern_scan::FindUniquePattern(text.begin, text.size, CLEAR_OLD_CHARACTERS_PATTERN);
    if (clear_old_characters == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: clear old characters pattern not found; Clear old characters unavailable.");
    } else {
      state.clear_old_characters = reinterpret_cast<ClearOldCharacters>(
          const_cast<uint8_t*>(clear_old_characters));
    }
    const uint8_t* const create_characters =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_CHARACTERS_PATTERN);
    if (create_characters == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: create characters pattern not found; Create characters unavailable.");
    } else {
      state.create_characters = reinterpret_cast<CreateCharacters>(
          const_cast<uint8_t*>(create_characters));
    }
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.component_tick != nullptr) {
    hooks.emplace_back(&state.component_tick, &HookComponentTick);
  }
  if (state.actor_tick != nullptr) {
    hooks.emplace_back(&state.actor_tick, &HookActorTick);
  }
  if (state.character_function != nullptr) {
    hooks.emplace_back(&state.character_function, &HookCharacterFunction);
  }
  if (state.spawn_talk_character != nullptr) {
    hooks.emplace_back(&state.spawn_talk_character, &HookSpawnTalkCharacter);
  }
  if (state.request_preload_character != nullptr) {
    hooks.emplace_back(&state.request_preload_character, &HookRequestPreloadCharacter);
  }
  if (state.request_preload_character_default != nullptr) {
    hooks.emplace_back(&state.request_preload_character_default, &HookRequestPreloadCharacterDefault);
  }
  if (state.request_asset != nullptr) {
    hooks.emplace_back(&state.request_asset, &HookRequestAsset);
  }
  if (state.generate_text_call != nullptr) {
    hooks.emplace_back(&state.generate_text_call, &HookGenerateTextCall);
  }
  if (state.parse_text != nullptr) {
    hooks.emplace_back(&state.parse_text, &HookParseText);
  }
  if (state.clear_old_characters != nullptr) {
    hooks.emplace_back(&state.clear_old_characters, &HookClearOldCharacters);
  }
  if (state.create_characters != nullptr) {
    hooks.emplace_back(&state.create_characters, &HookCreateCharacters);
  }
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.component_tick = nullptr;
    state.actor_tick = nullptr;
    state.character_function = nullptr;
    state.spawn_talk_character = nullptr;
    state.request_preload_character = nullptr;
    state.request_preload_character_default = nullptr;
    state.request_asset = nullptr;
    state.was_recently_rendered = nullptr;
    state.generate_text_call = nullptr;
    state.parse_text = nullptr;
    state.clear_old_characters = nullptr;
    state.create_characters = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra update_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    if (state.component_tick != nullptr) {
      hooks.emplace_back(&state.component_tick, &HookComponentTick);
    }
    if (state.actor_tick != nullptr) {
      hooks.emplace_back(&state.actor_tick, &HookActorTick);
    }
    if (state.character_function != nullptr) {
      hooks.emplace_back(&state.character_function, &HookCharacterFunction);
    }
    if (state.spawn_talk_character != nullptr) {
      hooks.emplace_back(&state.spawn_talk_character, &HookSpawnTalkCharacter);
    }
    if (state.request_preload_character != nullptr) {
      hooks.emplace_back(&state.request_preload_character, &HookRequestPreloadCharacter);
    }
    if (state.request_preload_character_default != nullptr) {
      hooks.emplace_back(&state.request_preload_character_default, &HookRequestPreloadCharacterDefault);
    }
    if (state.request_asset != nullptr) {
      hooks.emplace_back(&state.request_asset, &HookRequestAsset);
    }
    if (state.generate_text_call != nullptr) {
      hooks.emplace_back(&state.generate_text_call, &HookGenerateTextCall);
    }
    if (state.parse_text != nullptr) {
      hooks.emplace_back(&state.parse_text, &HookParseText);
    }
    if (state.clear_old_characters != nullptr) {
      hooks.emplace_back(&state.clear_old_characters, &HookClearOldCharacters);
    }
    if (state.create_characters != nullptr) {
      hooks.emplace_back(&state.create_characters, &HookCreateCharacters);
    }
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra update_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.owners.clear();
  state.depth = 0u;
  state.tick_index = 0u;
  state.window_ticks = 0u;
  state.last_actor = nullptr;
  state.last_actor_index = -1;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::update_stats

#endif
