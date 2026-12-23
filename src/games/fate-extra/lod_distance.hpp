#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./named_variable.hpp"
#include "./options.hpp"

namespace fate_extra::lod_distance {

struct State {
  reshade::api::device* device = nullptr;
  std::array<named_variable::Result, 2> variables = {};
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

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  constexpr std::array<named_variable::Request, 2> requests = {{
      {.name = "r.StaticMeshLODDistanceScale", .kind = named_variable::Kind::FLOAT},
      {.name = "foliage.LODDistanceScale", .kind = named_variable::Kind::FLOAT},
  }};
  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    named_variable::Scan(requests, state.variables);
    for (std::size_t index = 0u; index < requests.size(); ++index) {
      if (state.variables[index].reason == nullptr) continue;
      renodx::utils::log::w(
          "fate-extra lod_distance: ", requests[index].name, ": ", state.variables[index].reason,
          "; LOD Distance unavailable.");
      return;
    }
  }

  if (state.variables[STATIC_MESH].reason != nullptr
      || state.variables[FOLIAGE].reason != nullptr) {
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
    named_variable::Result& variable = state.variables[variable_index];
    for (uint8_t slot = 0u; slot < variable.count; ++slot) {
      if (game) {
        named_variable::Restore(variable.values[slot]);
        continue;
      }
      named_variable::Apply(
          variable.values[slot], std::bit_cast<uint32_t>(VALUES[option][variable_index]), nullptr);
    }
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  for (named_variable::Result& variable : state.variables) {
    for (uint8_t slot = 0u; slot < variable.count; ++slot) {
      named_variable::Restore(variable.values[slot]);
    }
  }
  // The name scan runs once per process, so keep the variables for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::lod_distance
