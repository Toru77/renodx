#pragma once

#include <array>
#include <cstdint>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./named_variable.hpp"
#include "./options.hpp"

namespace fate_extra::chromatic_aberration {

struct State {
  reshade::api::device* device = nullptr;
  named_variable::Result variable = {};
  bool installed = false;
};
inline State state;

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  constexpr std::array<named_variable::Request, 1> requests = {{
      {.name = "r.SceneColorFringeQuality", .kind = named_variable::Kind::INTEGER},
  }};
  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    std::array<named_variable::Result, 1> results = {};
    named_variable::Scan(requests, results);
    state.variable = results[0];
    if (state.variable.reason != nullptr) {
      renodx::utils::log::w(
          "fate-extra chromatic_aberration: ", requests[0].name, ": ", state.variable.reason,
          "; Chromatic Aberration unavailable.");
      return;
    }
  }

  if (state.variable.reason != nullptr) return;
  state.device = device;
  state.installed = true;
}

inline void OnGameTick() {
  if (!state.installed) return;
  const bool off = options::chromatic_aberration == 0.f;
  for (uint8_t slot = 0u; slot < state.variable.count; ++slot) {
    named_variable::Value& value = state.variable.values[slot];
    if (off) {
      named_variable::Apply(value, 0u, nullptr);
    } else {
      named_variable::Restore(value);
    }
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  for (uint8_t slot = 0u; slot < state.variable.count; ++slot) {
    named_variable::Restore(state.variable.values[slot]);
  }
  // The name scan runs once per process, so keep the variable for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::chromatic_aberration
