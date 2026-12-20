#pragma once

#include <array>
#include <cstdint>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./console_variable.hpp"
#include "./options.hpp"

namespace fate_extra::scene_texture_size {

struct State {
  reshade::api::device* device = nullptr;
  console_variable::Variable variable = {};
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 28> SCENE_TEXTURE_SIZE_PATTERN = {
    0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0x8B, 0x51, 0x04, 0x85, 0xD2, 0x78, 0x36,
    0xBE, 0x03, 0x00, 0x00, 0x00, 0x3B, 0xD6, 0x0F, 0x4C, 0xF2, 0x85, 0xF6, 0x74, 0x28,
};

inline void ApplySetting() {
  if (state.variable.values == nullptr) return;
  const int32_t wanted = (options::keep_scene_texture_size != 0.f ? 2 : state.variable.original_render_thread_value);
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
    const auto status = console_variable::Scan(SCENE_TEXTURE_SIZE_PATTERN, 3, 2, &state.variable);
    if (status != console_variable::ScanStatus::OK) {
      switch (status) {
        case console_variable::ScanStatus::TEXT_UNAVAILABLE:
          renodx::utils::log::w("fate-extra scene_texture_size: main module .text section is unavailable; Keep Scene Texture Size unavailable.");
          break;
        case console_variable::ScanStatus::MODULE_UNAVAILABLE:
          renodx::utils::log::w("fate-extra scene_texture_size: main module is unavailable; Keep Scene Texture Size unavailable.");
          break;
        case console_variable::ScanStatus::PATTERN_NOT_FOUND:
          renodx::utils::log::w("fate-extra scene_texture_size: scene texture size pattern not found; Keep Scene Texture Size unavailable.");
          break;
        case console_variable::ScanStatus::TARGET_OUTSIDE_MODULE:
          renodx::utils::log::w("fate-extra scene_texture_size: cvar target is outside the main module; Keep Scene Texture Size unavailable.");
          break;
        case console_variable::ScanStatus::NULL_POINTER:
          renodx::utils::log::w("fate-extra scene_texture_size: cvar data pointer is null; Keep Scene Texture Size unavailable.");
          break;
        case console_variable::ScanStatus::VALUE_OUT_OF_RANGE:
          renodx::utils::log::w("fate-extra scene_texture_size: cvar values are not 0 to 2; Keep Scene Texture Size unavailable.");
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

}  // namespace fate_extra::scene_texture_size
