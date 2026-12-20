#pragma once

#include <array>
#include <cstdint>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./console_variable.hpp"
#include "./options.hpp"

namespace fate_extra::skeleton_updates {

struct State {
  reshade::api::device* device = nullptr;
  console_variable::Variable variable = {};
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 33> DEFER_SKELETON_PATTERN = {
    0x89, 0x8B, 0x44, 0x01, 0x00, 0x00,
    0x48, 0x8B, 0x05, -1, -1, -1, -1,
    0x83, 0x78, 0x04, 0x00,
    0x74, 0x10,
    0x40, 0x88, 0xAB, 0x41, 0x01, 0x00, 0x00,
    0xC6, 0x83, 0x40, 0x01, 0x00, 0x00, 0x01,
};

inline void ApplySetting() {
  if (state.variable.values == nullptr) return;
  const int32_t wanted = (options::skip_hidden_skeletons != 0.f ? 1 : state.variable.original_render_thread_value);
  console_variable::SetRenderThreadValue(state.variable, wanted);
}

inline void OnPresent(
    reshade::api::command_queue* queue,
    reshade::api::swapchain* /*swapchain*/,
    const reshade::api::rect* /*source_rect*/,
    const reshade::api::rect* /*dest_rect*/,
    uint32_t /*dirty_rect_count*/,
    const reshade::api::rect* /*dirty_rects*/) {
  if (queue == nullptr || state.device == nullptr) return;
  if (queue->get_device() != state.device) return;
  ApplySetting();
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto status = console_variable::Scan(DEFER_SKELETON_PATTERN, 9, 1, &state.variable);
    if (status != console_variable::ScanStatus::OK) {
      switch (status) {
        case console_variable::ScanStatus::TEXT_UNAVAILABLE:
          renodx::utils::log::w("fate-extra skeleton_updates: main module .text section is unavailable; Skip Hidden Skeletons unavailable.");
          break;
        case console_variable::ScanStatus::MODULE_UNAVAILABLE:
          renodx::utils::log::w("fate-extra skeleton_updates: main module is unavailable; Skip Hidden Skeletons unavailable.");
          break;
        case console_variable::ScanStatus::PATTERN_NOT_FOUND:
          renodx::utils::log::w("fate-extra skeleton_updates: defer skeleton update pattern not found; Skip Hidden Skeletons unavailable.");
          break;
        case console_variable::ScanStatus::TARGET_OUTSIDE_MODULE:
          renodx::utils::log::w("fate-extra skeleton_updates: cvar target is outside the main module; Skip Hidden Skeletons unavailable.");
          break;
        case console_variable::ScanStatus::NULL_POINTER:
          renodx::utils::log::w("fate-extra skeleton_updates: cvar data pointer is null; Skip Hidden Skeletons unavailable.");
          break;
        case console_variable::ScanStatus::VALUE_OUT_OF_RANGE:
          renodx::utils::log::w("fate-extra skeleton_updates: cvar values are not 0 or 1; Skip Hidden Skeletons unavailable.");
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
  ApplySetting();
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  console_variable::RestoreRenderThreadValue(state.variable);
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::skeleton_updates
