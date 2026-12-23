#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::lod_distance {

struct Variable {
  float* values = nullptr;
  std::array<bool, 2> applied = {};
  std::array<float, 2> written = {};
  std::array<float, 2> original = {};
};

struct State {
  reshade::api::device* device = nullptr;
  std::array<Variable, 2> variables = {};
  bool installed = false;
};
inline State state;

inline constexpr std::size_t STATIC_MESH = 0u;
inline constexpr std::size_t FOLIAGE = 1u;

inline constexpr std::array<std::array<float, 2>, 6> VALUES = {{
    {0.f, 0.f},
    {0.5f, 2.f},
    {0.5f, 2.5f},
    {0.25f, 3.f},
    {0.1f, 3.5f},
    {0.1f, 5.f},
}};

inline constexpr std::array<int, 24> STATIC_MESH_PATTERN = {
    0x48, 0x8B, 0x05, -1, -1, -1, -1, 0xF3, 0x0F,
    0x10, 0x0D, -1, -1, -1, -1, 0xF3, 0x0F, 0x59,
    0xC9, 0xF3, 0x0F, 0x59, 0x40, 0x04,
};

inline constexpr std::array<int, 26> FOLIAGE_PATTERN = {
    0x48, 0x8B, 0x05, -1, -1, -1, -1, 0xF3, 0x44,
    0x0F, 0x10, 0x68, 0x04, 0x48, 0x8B, 0x05, -1,
    -1, -1, -1, 0xF3, 0x44, 0x0F, 0x10, 0x60, 0x04,
};

template <std::size_t Size>
inline float* FindVariable(
    const std::array<int, Size>& pattern,
    std::wstring_view expected_help,
    const char* name) {
  const auto fail = [&](const char* reason) {
    renodx::utils::log::w(
        "fate-extra lod_distance: ", name, ": ", reason, "; LOD Distance unavailable.");
    return static_cast<float*>(nullptr);
  };
  const auto text = pattern_scan::GetMainModuleText();
  if (text.status != pattern_scan::MainModuleTextStatus::OK) {
    return fail("main module .text section is unavailable");
  }
  const uint8_t* const match = pattern_scan::FindUniquePattern(text.begin, text.size, pattern);
  if (match == nullptr) return fail("pattern not found or not unique");
  const uint8_t* const data_pointer_global = pattern_scan::ResolveRelative(match + 3);
  if (data_pointer_global == nullptr) {
    return fail("data pointer global is outside the main module");
  }
  const uint8_t* data_pointer = nullptr;
  std::memcpy(&data_pointer, data_pointer_global, sizeof(data_pointer));
  const uint8_t* object_pointer = nullptr;
  std::memcpy(&object_pointer, data_pointer_global - sizeof(object_pointer), sizeof(object_pointer));
  if (data_pointer == nullptr || object_pointer == nullptr) {
    return fail("data or object pointer is null");
  }
  if (reinterpret_cast<uintptr_t>(data_pointer)
      != reinterpret_cast<uintptr_t>(object_pointer) + 0x48u) {
    return fail("object layout does not match");
  }
  const wchar_t* help_text = nullptr;
  std::memcpy(&help_text, object_pointer + 0x8, sizeof(help_text));
  int32_t help_length = 0;
  std::memcpy(&help_length, object_pointer + 0x10, sizeof(help_length));
  if (help_text == nullptr) return fail("help text pointer is null");
  if (help_length <= 0 || static_cast<std::size_t>(help_length) <= expected_help.size()) {
    return fail("help text is too short");
  }
  if (std::memcmp(help_text, expected_help.data(), expected_help.size() * sizeof(wchar_t)) != 0) {
    return fail("help text does not match");
  }
  float* const values = const_cast<float*>(reinterpret_cast<const float*>(data_pointer));
  const float game_thread = std::atomic_ref<float>(values[0]).load(std::memory_order_relaxed);
  const float render_thread = std::atomic_ref<float>(values[1]).load(std::memory_order_relaxed);
  if (!std::isfinite(game_thread) || !std::isfinite(render_thread)
      || game_thread < 0.f || game_thread > 100.f
      || render_thread < 0.f || render_thread > 100.f) {
    return fail("values are not finite and within 0 to 100");
  }
  return values;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    float* const static_mesh = FindVariable(
        STATIC_MESH_PATTERN,
        L"Scale factor for the distance used in computing discrete LOD for static meshes.",
        "r.StaticMeshLODDistanceScale");
    if (static_mesh == nullptr) return;
    float* const foliage = FindVariable(
        FOLIAGE_PATTERN,
        L"Scale factor for the distance used in computing LOD for foliage.",
        "foliage.LODDistanceScale");
    if (foliage == nullptr) return;
    state.variables[STATIC_MESH].values = static_mesh;
    state.variables[FOLIAGE].values = foliage;
  }

  if (state.variables[STATIC_MESH].values == nullptr
      || state.variables[FOLIAGE].values == nullptr) {
    return;
  }
  state.device = device;
  state.installed = true;
}

inline void OnGameTick() {
  if (!state.installed) return;
  const int option = std::clamp(
      static_cast<int>(options::lod_distance), 0, static_cast<int>(VALUES.size()) - 1);
  const bool game = option == static_cast<int>(options::LodDistance::GAME);
  for (std::size_t variable_index = 0u; variable_index < state.variables.size(); ++variable_index) {
    Variable& variable = state.variables[variable_index];
    if (variable.values == nullptr) continue;
    for (std::size_t slot = 0u; slot < variable.applied.size(); ++slot) {
      std::atomic_ref<float> value(variable.values[slot]);
      if (game) {
        if (!variable.applied[slot]) continue;
        float expected = variable.written[slot];
        value.compare_exchange_strong(expected, variable.original[slot], std::memory_order_relaxed);
        variable.applied[slot] = false;
        continue;
      }
      const float current = value.load(std::memory_order_relaxed);
      const float wanted = VALUES[option][variable_index];
      if (variable.applied[slot] && current == variable.written[slot]) {
        if (variable.written[slot] == wanted) continue;
        value.store(wanted, std::memory_order_relaxed);
        variable.written[slot] = wanted;
        continue;
      }
      if (current == wanted) {
        variable.applied[slot] = false;
        continue;
      }
      variable.original[slot] = current;
      value.store(wanted, std::memory_order_relaxed);
      variable.written[slot] = wanted;
      variable.applied[slot] = true;
    }
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  for (Variable& variable : state.variables) {
    if (variable.values == nullptr) continue;
    for (std::size_t slot = 0u; slot < variable.applied.size(); ++slot) {
      if (!variable.applied[slot]) continue;
      std::atomic_ref<float> value(variable.values[slot]);
      float expected = variable.written[slot];
      value.compare_exchange_strong(expected, variable.original[slot], std::memory_order_relaxed);
      variable.applied[slot] = false;
    }
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::lod_distance
