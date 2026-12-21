#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./console_variable.hpp"

namespace fate_extra::texture_loading {

struct State {
  reshade::api::device* device = nullptr;
  console_variable::Variable variable = {};
  bool installed = false;
  bool applied = false;
};
inline State state;

inline constexpr int32_t GAME_DEFAULT_MB = 50;
inline constexpr int32_t LIMIT_MB = 20;

inline constexpr std::array<int, 21> PATTERN = {
    0x8B, 0x04, 0x8F, 0x89, 0x03, 0x80, 0x3D, -1, -1, -1, -1,
    0x00, 0x48, 0x8B, 0x3D, -1, -1, -1, -1, 0x74, 0x13,
};

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto status = console_variable::Scan(PATTERN, 15, 65536, &state.variable);
    if (status != console_variable::ScanStatus::OK) {
      switch (status) {
        case console_variable::ScanStatus::TEXT_UNAVAILABLE:
          renodx::utils::log::w("fate-extra texture_loading: main module .text section is unavailable; texture loading limit not applied.");
          break;
        case console_variable::ScanStatus::MODULE_UNAVAILABLE:
          renodx::utils::log::w("fate-extra texture_loading: main module is unavailable; texture loading limit not applied.");
          break;
        case console_variable::ScanStatus::PATTERN_NOT_FOUND:
          renodx::utils::log::w("fate-extra texture_loading: texture loading limit pattern not found; texture loading limit not applied.");
          break;
        case console_variable::ScanStatus::TARGET_OUTSIDE_MODULE:
          renodx::utils::log::w("fate-extra texture_loading: cvar target is outside the main module; texture loading limit not applied.");
          break;
        case console_variable::ScanStatus::NULL_POINTER:
          renodx::utils::log::w("fate-extra texture_loading: cvar data pointer is null; texture loading limit not applied.");
          break;
        case console_variable::ScanStatus::VALUE_OUT_OF_RANGE:
          renodx::utils::log::w("fate-extra texture_loading: cvar values are not 0 to 65536; texture loading limit not applied.");
          break;
        case console_variable::ScanStatus::OK:
          break;
      }
      return;
    }
  }

  if (state.variable.values == nullptr) return;
  state.device = device;
  state.installed = true;
  const int32_t game_thread_value =
      std::atomic_ref<int32_t>(state.variable.values[0]).load(std::memory_order_relaxed);
  const int32_t render_thread_value =
      std::atomic_ref<int32_t>(state.variable.values[1]).load(std::memory_order_relaxed);
  if (game_thread_value == GAME_DEFAULT_MB && render_thread_value == GAME_DEFAULT_MB) {
    std::atomic_ref<int32_t>(state.variable.values[0]).store(LIMIT_MB, std::memory_order_relaxed);
    std::atomic_ref<int32_t>(state.variable.values[1]).store(LIMIT_MB, std::memory_order_relaxed);
    state.applied = true;
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  if (state.applied && state.variable.values != nullptr) {
    const auto restore = [](int32_t* slot) {
      std::atomic_ref<int32_t> value(*slot);
      int32_t expected = LIMIT_MB;
      value.compare_exchange_strong(expected, GAME_DEFAULT_MB, std::memory_order_relaxed);
    };
    restore(&state.variable.values[0]);
    restore(&state.variable.values[1]);
  }
  state.applied = false;
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::texture_loading
