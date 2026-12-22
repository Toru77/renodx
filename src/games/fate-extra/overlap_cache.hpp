#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>
#include <vector>
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#endif

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./game_tick.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::overlap_cache {

using namespace std::string_view_literals;

struct Array {
  void** data = nullptr;
  int32_t count = 0;
  int32_t capacity = 0;
};

using GetOverlappingActors = void(__fastcall*)(uint8_t* component, Array* out, uint8_t* class_filter);
using ResizeTo = void(__fastcall*)(Array* array, int32_t new_max);

struct Fingerprint {
  const void* component = nullptr;
  const void* class_filter = nullptr;
  uint64_t tick = 0u;
  const void* overlap_data = nullptr;
  int32_t count = 0;
  uint64_t hash = 0u;
  bool operator==(const Fingerprint& other) const = default;
};

struct State {
  GetOverlappingActors get_overlapping_actors = nullptr;
  ResizeTo resize_to = nullptr;
  reshade::api::device* device = nullptr;
  bool has_cache = false;
  Fingerprint fingerprint = {};
  std::vector<void*> result;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 35> GET_OVERLAPPING_ACTORS_PATTERN = {
    0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xD1, 0x48, 0x81, 0xEC,
    0xF8, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x45, 0x17,
};

inline constexpr std::array<pattern_scan::ByteCheck, 4> GET_OVERLAPPING_ACTORS_CHECKS = {{
    {.offset = 0x29u, .bytes = "\x8B\x91\x68\x03\x00\x00"sv},
    {.offset = 0x57u, .bytes = "\x4C\x8B\xB6\x60\x03\x00\x00"sv},
    {.offset = 0x65u, .bytes = "\x4C\x69\xE8\x8C\x00\x00\x00"sv},
    {.offset = 0x80u, .bytes = "\x49\x8D\x4E\x74"sv},
}};

inline void __fastcall HookGetOverlappingActors(uint8_t* component, Array* out, uint8_t* class_filter) {
  if (!game_objects::IsGameThread()) {
    state.get_overlapping_actors(component, out, class_filter);
    return;
  }
  if (options::reuse_overlap_results == 0.f) {
    state.has_cache = false;
    state.fingerprint = {};
    state.result.clear();
    state.get_overlapping_actors(component, out, class_filter);
    return;
  }
  if (component == nullptr || out == nullptr) {
    state.get_overlapping_actors(component, out, class_filter);
    return;
  }
  int32_t count = 0;
  std::memcpy(&count, component + 0x368, sizeof(count));
  if (count <= 12) {
    state.get_overlapping_actors(component, out, class_filter);
    return;
  }
  const void* overlap_data = nullptr;
  std::memcpy(&overlap_data, component + 0x360, sizeof(overlap_data));
  if (overlap_data == nullptr) {
    state.get_overlapping_actors(component, out, class_filter);
    return;
  }

  uint64_t hash = 14695981039346656037ULL;
  const auto* const elements = static_cast<const uint8_t*>(overlap_data);
  for (int32_t i = 0; i < count; ++i) {
    const uint8_t* const element = elements + static_cast<std::size_t>(i) * 0x8Cu + 0x74u;
    uint64_t value = 0u;
    std::memcpy(&value, element, sizeof(value));
    hash ^= value;
    hash *= 1099511628211ULL;
  }
  const Fingerprint fingerprint = {
      .component = component,
      .class_filter = class_filter,
      .tick = game_tick::state.tick_count.load(std::memory_order_relaxed),
      .overlap_data = overlap_data,
      .count = count,
      .hash = hash,
  };

#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Overlap query");
#endif
  if (state.has_cache && state.fingerprint == fingerprint) {
    const int32_t cached_count = static_cast<int32_t>(state.result.size());
    out->count = 0;
    if (cached_count > out->capacity) {
      state.resize_to(out, cached_count);
    }
    if (cached_count > 0) {
      std::memcpy(out->data, state.result.data(), static_cast<std::size_t>(cached_count) * sizeof(void*));
    }
    out->count = cached_count;
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      const std::string text = std::format("reused {}", cached_count);
      ZoneText(text.data(), text.size());
    }
#endif
    return;
  }

  state.get_overlapping_actors(component, out, class_filter);
  state.fingerprint = fingerprint;
  state.has_cache = true;
  if (out->count > 0 && out->data != nullptr) {
    state.result.assign(out->data, out->data + out->count);
  } else {
    state.result.clear();
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    const std::string text = std::format("new {}", state.result.size());
    ZoneText(text.data(), text.size());
  }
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
          "fate-extra overlap_cache: main module .text section is unavailable; Reuse Overlap Results unavailable.");
      return;
    }
    const uint8_t* const get_overlapping_actors =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_OVERLAPPING_ACTORS_PATTERN);
    if (get_overlapping_actors == nullptr) {
      renodx::utils::log::w(
          "fate-extra overlap_cache: get overlapping actors pattern not found; Reuse Overlap Results unavailable.");
      return;
    }
    const uint8_t* const resize_to =
        pattern_scan::ResolveCall(text, get_overlapping_actors + 0x52);
    const uint8_t* const object_table =
        pattern_scan::FindUniquePattern(text.begin, text.size, game_objects::OBJECT_TABLE_PATTERN);
    if (!pattern_scan::MatchesAll(text, get_overlapping_actors, GET_OVERLAPPING_ACTORS_CHECKS)
        || resize_to == nullptr
        || resize_to != pattern_scan::ResolveCall(text, get_overlapping_actors + 0x1EB)
        || pattern_scan::ResolveCall(text, get_overlapping_actors + 0x84) != object_table) {
      renodx::utils::log::w(
          "fate-extra overlap_cache: get overlapping actors checks do not match; Reuse Overlap Results unavailable.");
      return;
    }
    state.get_overlapping_actors =
        reinterpret_cast<GetOverlappingActors>(const_cast<uint8_t*>(get_overlapping_actors));
    state.resize_to = reinterpret_cast<ResizeTo>(const_cast<uint8_t*>(resize_to));
  }

  if (state.get_overlapping_actors == nullptr || state.resize_to == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.get_overlapping_actors, &HookGetOverlappingActors),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.get_overlapping_actors = nullptr;
    state.resize_to = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra overlap_cache: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.get_overlapping_actors != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.get_overlapping_actors, &HookGetOverlappingActors),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra overlap_cache: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.has_cache = false;
  state.fingerprint = {};
  state.result.clear();
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::overlap_cache
