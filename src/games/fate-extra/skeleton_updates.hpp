#pragma once

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::skeleton_updates {

struct State {
  reshade::api::device* device = nullptr;
  int32_t* values = nullptr;
  int32_t original_render_thread_value = 0;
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
  if (state.values == nullptr) return;
  const int32_t wanted = (options::skip_hidden_skeletons != 0.f ? 1 : state.original_render_thread_value);
  std::atomic_ref<int32_t> value(state.values[1]);
  if (value.load(std::memory_order_relaxed) != wanted) {
    value.store(wanted, std::memory_order_relaxed);
  }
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
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra skeleton_updates: main module .text section is unavailable; Skip Hidden Skeletons unavailable.");
      return;
    }
    const uint8_t* const match = pattern_scan::FindUniquePattern(text.begin, text.size, DEFER_SKELETON_PATTERN);
    if (match == nullptr) {
      renodx::utils::log::w("fate-extra skeleton_updates: defer skeleton update pattern not found; Skip Hidden Skeletons unavailable.");
      return;
    }
    const HMODULE module = GetModuleHandleW(nullptr);
    if (module == nullptr) {
      renodx::utils::log::w("fate-extra skeleton_updates: main module is unavailable; Skip Hidden Skeletons unavailable.");
      return;
    }
    const auto* const module_base = reinterpret_cast<const uint8_t*>(module);
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
    const std::size_t image_size = nt->OptionalHeader.SizeOfImage;
    int32_t displacement = 0;
    std::memcpy(&displacement, match + 9, sizeof(displacement));
    const intptr_t target_address = reinterpret_cast<intptr_t>(match + 13) + displacement;
    const intptr_t image_start = reinterpret_cast<intptr_t>(module_base);
    if (target_address < image_start
        || static_cast<std::size_t>(target_address - image_start) > image_size
        || image_size - static_cast<std::size_t>(target_address - image_start) < sizeof(int32_t*)) {
      renodx::utils::log::w("fate-extra skeleton_updates: cvar target is outside the main module; Skip Hidden Skeletons unavailable.");
      return;
    }
    int32_t* values = nullptr;
    std::memcpy(&values, reinterpret_cast<const void*>(target_address), sizeof(values));
    if (values == nullptr) {
      renodx::utils::log::w("fate-extra skeleton_updates: cvar data pointer is null; Skip Hidden Skeletons unavailable.");
      return;
    }
    const int32_t game_thread_value = std::atomic_ref<int32_t>(values[0]).load(std::memory_order_relaxed);
    const int32_t render_thread_value = std::atomic_ref<int32_t>(values[1]).load(std::memory_order_relaxed);
    if ((game_thread_value != 0 && game_thread_value != 1)
        || (render_thread_value != 0 && render_thread_value != 1)) {
      renodx::utils::log::w("fate-extra skeleton_updates: cvar values are not 0 or 1; Skip Hidden Skeletons unavailable.");
      return;
    }
    state.values = values;
    state.original_render_thread_value = render_thread_value;
  }

  if (state.values == nullptr) return;
  state.device = device;
  state.installed = true;
  ApplySetting();
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  if (state.values != nullptr) {
    std::atomic_ref<int32_t> value(state.values[1]);
    if (value.load(std::memory_order_relaxed) != state.original_render_thread_value) {
      value.store(state.original_render_thread_value, std::memory_order_relaxed);
    }
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::skeleton_updates
