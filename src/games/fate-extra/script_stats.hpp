#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string>
#include <unordered_map>
#include <vector>

#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./event_script_stats.hpp"
#include "./game_objects.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::script_stats {

using Invoke = void(__fastcall*)(uint8_t* function, uint8_t* object, uint8_t* frame, void* result);

struct State {
  Invoke invoke = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

struct ZoneSource {
  const tracy::SourceLocationData* location = nullptr;
  std::array<uint8_t, 8> name_bytes = {};
  const void* outer = nullptr;
  bool skipped = false;
  bool built = false;
  event_script_stats::Watch watch = event_script_stats::Watch::NONE;
};

inline constexpr std::array<int, 43> INVOKE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C,
    0x24, 0x20, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x59, 0x20, 0x4D, 0x8B, 0xF1, 0x49, 0x8B, 0xF8,
    0x48, 0x8B, 0xF2, 0x48, 0x8B, 0xE9, 0xE8,
};

inline const ZoneSource* GetZoneSource(
    std::unordered_map<const void*, ZoneSource>& cache, const void* object, bool include_outer,
    bool skip_libraries, const char* function) {
  if (object == nullptr) return nullptr;
  const auto* const bytes = static_cast<const uint8_t*>(object);
  std::array<uint8_t, 8> name_bytes = {};
  const void* outer = nullptr;
  std::memcpy(name_bytes.data(), bytes + 0x18, name_bytes.size());
  std::memcpy(&outer, bytes + 0x20, sizeof(outer));
  auto found = cache.find(object);
  if (found != cache.end() && found->second.built && found->second.outer == outer
      && found->second.name_bytes == name_bytes) {
    return &found->second;
  }
  if (found == cache.end()) {
    found = cache.try_emplace(object).first;
  }
  ZoneSource& source = found->second;
  source.location = nullptr;
  source.name_bytes = name_bytes;
  source.outer = outer;
  source.skipped = false;
  source.built = true;
  source.watch = event_script_stats::Watch::NONE;
  std::string outer_name;
  if (include_outer && outer != nullptr) {
    outer_name = game_objects::ObjectName(outer);
  }
  if (skip_libraries
      && (outer_name == "KismetMathLibrary" || outer_name == "KismetStringLibrary"
          || outer_name == "KismetArrayLibrary" || outer_name == "KismetTextLibrary"
          || outer_name == "BlueprintMapLibrary" || outer_name == "BlueprintSetLibrary")) {
    source.skipped = true;
    return &source;
  }
  std::string name;
  if (!outer_name.empty()) {
    name = outer_name + ".";
  }
  name += game_objects::ObjectName(object);
  if (include_outer) {
    source.watch = event_script_stats::FindWatch(name);
  }
  char* const name_text = new char[name.size() + 1u];
  std::memcpy(name_text, name.c_str(), name.size() + 1u);
  // Tracy reads the location and its strings later, so both stay alive for the process lifetime.
  source.location = new tracy::SourceLocationData{
      name_text, function, __FILE__, static_cast<uint32_t>(__LINE__), 0u};
  return &source;
}

inline constexpr std::size_t ACTIVE_OBJECT_CAPACITY = 64u;

struct ThreadState {
  std::unordered_map<const void*, ZoneSource> sources;
  std::array<const void*, ACTIVE_OBJECT_CAPACITY> active_objects = {};
  std::size_t active_count = 0u;
};
inline thread_local ThreadState thread_state;

inline void __fastcall HookInvoke(uint8_t* function, uint8_t* object, uint8_t* frame, void* result) {
  if (!TracyIsConnected || function == nullptr) {
    state.invoke(function, object, frame, result);
    return;
  }
  const ZoneSource* const source =
      GetZoneSource(thread_state.sources, function, true, true, "HookInvoke");
  if (source == nullptr || source->skipped || source->location == nullptr) {
    state.invoke(function, object, frame, result);
    return;
  }
  bool nested = false;
  for (std::size_t i = 0u; i < thread_state.active_count; ++i) {
    if (thread_state.active_objects[i] == object) {
      nested = true;
      break;
    }
  }
  std::string text;
  if (!nested && object != nullptr) {
    text = game_objects::ObjectName(object);
  }
  bool pushed = false;
  if (thread_state.active_count < ACTIVE_OBJECT_CAPACITY) {
    thread_state.active_objects[thread_state.active_count++] = object;
    pushed = true;
  }
  const event_script_stats::Watch watch = source->watch;
  if (watch != event_script_stats::Watch::NONE) {
    event_script_stats::Before(watch, object);
  }
  {
    tracy::ScopedZone zone(source->location, TRACY_CALLSTACK, true);
    if (!text.empty()) zone.Text(text.data(), text.size());
    state.invoke(function, object, frame, result);
  }
  if (watch != event_script_stats::Watch::NONE) {
    event_script_stats::After(watch, object);
  }
  if (pushed) --thread_state.active_count;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  game_objects::Initialize();
  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra script_stats: main module .text section is unavailable; script stats unavailable.");
      return;
    }
    const uint8_t* const invoke =
        pattern_scan::FindUniquePattern(text.begin, text.size, INVOKE_PATTERN);
    if (invoke == nullptr) {
      renodx::utils::log::w(
          "fate-extra script_stats: invoke pattern not found; Script function zones unavailable.");
    } else {
      state.invoke = reinterpret_cast<Invoke>(const_cast<uint8_t*>(invoke));
    }
  }

  if (state.invoke == nullptr) return;
  state.device = device;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    hooks.emplace_back(&state.invoke, &HookInvoke);
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.invoke = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra script_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.invoke != nullptr) {
      std::vector<renodx::utils::detour::Function> hooks;
      hooks.emplace_back(&state.invoke, &HookInvoke);
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra script_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::script_stats

#endif
