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
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>
#include <tracy/Tracy.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::update_stats {

struct Array {
  void** data = nullptr;
  int32_t count = 0;
  int32_t capacity = 0;
};

using ComponentTick = void(__fastcall*)(
    uint8_t* tick_function, float delta, uint32_t tick_type, uint32_t thread, const void* completion);
using ActorTick = void(__fastcall*)(
    uint8_t* tick_function, float delta, uint32_t tick_type, uint32_t thread, const void* completion);
using GetOverlappingActors = void(__fastcall*)(uint8_t* component, Array* out, uint8_t* class_filter);
using CharacterFunction = uint64_t(__fastcall*)(uint8_t* character, bool value);
using SpawnTalkCharacter = void(__fastcall*)(void* context, void* script_frame, void** result);
using RequestPreloadCharacter = uint64_t(__fastcall*)(uint8_t* object, void* options);
using RequestPreloadCharacterDefault = uint64_t(__fastcall*)(uint8_t* object);
using RequestAsset = uint8_t(__fastcall*)(uint8_t* context, uint8_t* soft_path);
using WasRecentlyRendered = bool(__fastcall*)(uint8_t* actor, float tolerance);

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
  GetOverlappingActors get_overlapping_actors = nullptr;
  CharacterFunction character_function = nullptr;
  SpawnTalkCharacter spawn_talk_character = nullptr;
  RequestPreloadCharacter request_preload_character = nullptr;
  RequestPreloadCharacterDefault request_preload_character_default = nullptr;
  RequestAsset request_asset = nullptr;
  WasRecentlyRendered was_recently_rendered = nullptr;
  reshade::api::device* device = nullptr;
  int64_t qpc_frequency = 0;
  uint32_t depth = 0u;
  uint64_t tick_index = 0u;
  uint32_t window_ticks = 0u;
  std::unordered_map<const void*, OwnerStats> owners;
  bool installed = false;
};
inline State state;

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

inline constexpr std::array<int, 35> GET_OVERLAPPING_ACTORS_PATTERN = {
    0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xD1, 0x48, 0x81, 0xEC,
    0xF8, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x45, 0x17,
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
    0x48, 0x89, 0x4C, 0x24, 0x08, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA, 0xE8, 0x7E, 0xF2, 0xFE,
    0xFF, 0x48, 0x85, 0xC0, 0x74, 0x10, 0x4C, 0x8B, 0xC3, 0x48, 0x8D, 0x54, 0x24, 0x30, 0x48, 0x8B, 0xC8,
    0xE8, 0x09, 0x00, 0x00, 0x00, 0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3,
};

inline constexpr std::array<int, 37> REQUEST_PRELOAD_CHARACTER_DEFAULT_PATTERN = {
    0x48, 0x89, 0x4C, 0x24, 0x08, 0x48, 0x83, 0xEC, 0x28, 0xE8, 0xB2, 0xF0, 0xFE, 0xFF, 0x48, 0x85, 0xC0,
    0x74, 0x0D, 0x48, 0x8D, 0x54, 0x24, 0x30, 0x48, 0x8B, 0xC8, 0xE8, 0x10, 0x00, 0x00, 0x00, 0x48, 0x83,
    0xC4, 0x28, 0xC3,
};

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
  if (state.depth != 0u) {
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
  if (key == nullptr) {
    state.component_tick(tick_function, delta, tick_type, thread, completion);
    return;
  }
  const std::string component_class = component != nullptr ? ClassName(component) : std::string();
  OwnerStats& owner = GetOwner(key);
  SampleOwner(owner, key, actor);
  state.depth = 1u;
  LARGE_INTEGER start = {};
  LARGE_INTEGER end = {};
  QueryPerformanceCounter(&start);
  state.component_tick(tick_function, delta, tick_type, thread, completion);
  QueryPerformanceCounter(&end);
  state.depth = 0u;
  const int64_t elapsed = end.QuadPart - start.QuadPart;
  ++owner.updates;
  owner.total_ticks += elapsed;
  owner.component_ticks[component_class] += elapsed;
}

inline void __fastcall HookActorTick(
    uint8_t* tick_function, float delta, uint32_t tick_type, uint32_t thread, const void* completion) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.actor_tick(tick_function, delta, tick_type, thread, completion);
    return;
  }
  if (state.depth != 0u) {
    state.actor_tick(tick_function, delta, tick_type, thread, completion);
    return;
  }
  uint8_t* actor = nullptr;
  if (tick_function != nullptr) {
    std::memcpy(&actor, tick_function + 0x28, sizeof(actor));
  }
  if (actor == nullptr) {
    state.actor_tick(tick_function, delta, tick_type, thread, completion);
    return;
  }
  OwnerStats& owner = GetOwner(actor);
  SampleOwner(owner, actor, actor);
  state.depth = 1u;
  LARGE_INTEGER start = {};
  LARGE_INTEGER end = {};
  QueryPerformanceCounter(&start);
  state.actor_tick(tick_function, delta, tick_type, thread, completion);
  QueryPerformanceCounter(&end);
  state.depth = 0u;
  const int64_t elapsed = end.QuadPart - start.QuadPart;
  ++owner.updates;
  owner.total_ticks += elapsed;
  owner.component_ticks["self"] += elapsed;
}

inline void __fastcall HookGetOverlappingActors(uint8_t* component, Array* out, uint8_t* class_filter) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.get_overlapping_actors(component, out, class_filter);
    return;
  }
  ZoneScopedN("Overlap query");
  state.get_overlapping_actors(component, out, class_filter);
  const void* owner = nullptr;
  if (component != nullptr) {
    std::memcpy(&owner, component + 0xA0, sizeof(owner));
  }
  const std::string owner_class = ClassName(owner);
  const std::string owner_name = game_objects::ObjectName(owner);
  const std::string component_name = game_objects::ObjectName(component);
  const std::string filter_class = game_objects::ObjectName(class_filter);
  int32_t count = 0;
  void* const* results = nullptr;
  if (out != nullptr && out->count > 0 && out->data != nullptr) {
    count = out->count;
    results = out->data;
  }
  uint64_t hash = 14695981039346656037ULL;
  for (int32_t i = 0; i < count; ++i) {
    const uint64_t pointer = reinterpret_cast<uintptr_t>(results[i]);
    hash ^= pointer;
    hash *= 1099511628211ULL;
  }
  std::string result_classes;
  for (int32_t i = 0; i < count && i < 4; ++i) {
    if (i != 0) result_classes.push_back(',');
    result_classes += ClassName(results[i]);
  }
  if (!owner_class.empty() || !owner_name.empty() || !component_name.empty() || !filter_class.empty()
      || out != nullptr) {
    const std::string text = std::format(
        "{}|{}|{}|{}|count={}|hash={:x}|{}",
        owner_class, owner_name, component_name, filter_class, count, hash, result_classes);
    ZoneText(text.data(), text.size());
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

inline uint64_t __fastcall HookRequestPreloadCharacter(uint8_t* object, void* options) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.request_preload_character(object, options);
  }
  ZoneScopedN("Request character preload");
  const std::string class_name = ClassName(object);
  const std::string name = game_objects::ObjectName(object);
  const uint64_t result = state.request_preload_character(object, options);
  if (!class_name.empty() || !name.empty()) {
    const std::string text = std::format("{}|{}", class_name, name);
    ZoneText(text.data(), text.size());
  }
  return result;
}

inline uint64_t __fastcall HookRequestPreloadCharacterDefault(uint8_t* object) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.request_preload_character_default(object);
  }
  ZoneScopedN("Request character preload");
  const std::string class_name = ClassName(object);
  const std::string name = game_objects::ObjectName(object);
  const uint64_t result = state.request_preload_character_default(object);
  if (!class_name.empty() || !name.empty()) {
    const std::string text = std::format("{}|{}", class_name, name);
    ZoneText(text.data(), text.size());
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

inline void OnGameTick() {
  if (!TracyIsConnected) {
    state.owners.clear();
    state.window_ticks = 0u;
    state.tick_index = 0u;
    state.depth = 0u;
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
    const uint8_t* const get_overlapping_actors =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_OVERLAPPING_ACTORS_PATTERN);
    if (get_overlapping_actors == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: get overlapping actors pattern not found; Overlap query unavailable.");
    } else {
      state.get_overlapping_actors = reinterpret_cast<GetOverlappingActors>(
          const_cast<uint8_t*>(get_overlapping_actors));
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
    const uint8_t* const request_preload_character =
        pattern_scan::FindUniquePattern(text.begin, text.size, REQUEST_PRELOAD_CHARACTER_PATTERN);
    if (request_preload_character == nullptr) {
      renodx::utils::log::w(
          "fate-extra update_stats: request preload character pattern not found; Request character preload unavailable.");
    } else {
      state.request_preload_character = reinterpret_cast<RequestPreloadCharacter>(
          const_cast<uint8_t*>(request_preload_character));
    }
    const uint8_t* const request_preload_character_default =
        pattern_scan::FindUniquePattern(
            text.begin, text.size, REQUEST_PRELOAD_CHARACTER_DEFAULT_PATTERN);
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
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.component_tick != nullptr) {
    hooks.emplace_back(&state.component_tick, &HookComponentTick);
  }
  if (state.actor_tick != nullptr) {
    hooks.emplace_back(&state.actor_tick, &HookActorTick);
  }
  if (state.get_overlapping_actors != nullptr) {
    hooks.emplace_back(&state.get_overlapping_actors, &HookGetOverlappingActors);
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
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.component_tick = nullptr;
    state.actor_tick = nullptr;
    state.get_overlapping_actors = nullptr;
    state.character_function = nullptr;
    state.spawn_talk_character = nullptr;
    state.request_preload_character = nullptr;
    state.request_preload_character_default = nullptr;
    state.request_asset = nullptr;
    state.was_recently_rendered = nullptr;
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
    if (state.get_overlapping_actors != nullptr) {
      hooks.emplace_back(&state.get_overlapping_actors, &HookGetOverlappingActors);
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
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::update_stats

#endif
