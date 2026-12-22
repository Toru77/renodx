#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::upload_pages {

struct State {
  reshade::api::device* device = nullptr;
  int32_t* value = nullptr;
  int32_t original = 0;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 37> UPLOAD_PAGES_PATTERN = {
    0x8B, 0x05, -1, -1, -1, -1, 0x41, 0x39, 0x87, 0x98, 0x07, 0x00, 0x00,
    0x0F, 0x8E, -1, -1, -1, -1, 0x49, 0x8B, 0x87, 0x68, 0x07, 0x00, 0x00,
    0x48, 0x8B, 0x48, 0x20, 0x48, 0x8B, 0x89, 0x70, 0x05, 0x00, 0x00,
};

inline int32_t ApplySetting() {
  if (state.value == nullptr) return state.original;
  const int32_t wanted = (options::keep_upload_memory != 0.f ? std::max(state.original, 16) : state.original);
  std::atomic_ref<int32_t> value(*state.value);
  if (value.load(std::memory_order_relaxed) != wanted) {
    value.store(wanted, std::memory_order_relaxed);
  }
  return wanted;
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
      renodx::utils::log::w("fate-extra upload_pages: main module .text section is unavailable; Keep Upload Memory unavailable.");
      return;
    }
    const uint8_t* const match = pattern_scan::FindUniquePattern(text.begin, text.size, UPLOAD_PAGES_PATTERN);
    if (match == nullptr) {
      renodx::utils::log::w("fate-extra upload_pages: upload pages pattern not found; Keep Upload Memory unavailable.");
      return;
    }
    const uint8_t* const target = pattern_scan::ResolveRelative(match + 2);
    if (target == nullptr || (reinterpret_cast<uintptr_t>(target) & (alignof(int32_t) - 1u)) != 0) {
      renodx::utils::log::w("fate-extra upload_pages: upload pages target is outside the main module; Keep Upload Memory unavailable.");
      return;
    }
    auto* const value = reinterpret_cast<int32_t*>(const_cast<uint8_t*>(target));
    const int32_t original = std::atomic_ref<int32_t>(*value).load(std::memory_order_relaxed);
    if (original < 0 || original > 64) {
      renodx::utils::log::w("fate-extra upload_pages: upload pages value is outside 0 to 64; Keep Upload Memory unavailable.");
      return;
    }
    state.value = value;
    state.original = original;
  }

  if (state.value == nullptr) return;
  state.device = device;
  state.installed = true;
  ApplySetting();
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  if (state.value != nullptr) {
    std::atomic_ref<int32_t> value(*state.value);
    if (value.load(std::memory_order_relaxed) != state.original) {
      value.store(state.original, std::memory_order_relaxed);
    }
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::upload_pages
