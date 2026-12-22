#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./console_variable.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::texture_loading {

using namespace std::string_view_literals;

struct State {
  reshade::api::device* device = nullptr;
  console_variable::Variable variable = {};
  std::array<bool, 2> lowered = {};
  std::array<int32_t, 2> remembered = {};
  bool installed = false;
};
inline State state;

inline constexpr int32_t LIMIT_MB = 20;

inline constexpr std::array<int, 42> PATTERN = {
    0x8B, 0x04, 0x8F, 0x89, 0x03, 0x80, 0x3D, -1, -1, -1, -1,
    0x00, 0x48, 0x8B, 0x3D, -1, -1, -1, -1, 0x74, 0x13,
    0xFF, 0x15, -1, -1, -1, -1, 0x33, 0xC9, 0x3B, 0x05, -1, -1,
    -1, -1, 0x0F, 0x95, 0xC1, 0xEB, 0x02, 0x33, 0xC9,
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> TEXTURE_LOADING_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x61u, .bytes = "\x8B\x04\x8F"sv},  // console variable values (game, render thread)
    pattern_scan::ByteCheck{.offset = 0x64u, .bytes = "\x89\x43\x04"sv},  // streaming settings limit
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
    const auto text = pattern_scan::GetMainModuleText();
    const uint8_t* const match = text.status == pattern_scan::MainModuleTextStatus::OK
        ? pattern_scan::FindUniquePattern(text.begin, text.size, PATTERN)
        : nullptr;
    if (match == nullptr
        || !pattern_scan::MatchesAll(text, match - 0x37, TEXTURE_LOADING_CHECKS)) {
      renodx::utils::log::w("fate-extra texture_loading: cvar fields do not match; texture loading limit not applied.");
      state.variable = {};
      return;
    }
  }

  if (state.variable.values == nullptr) return;
  state.device = device;
  state.installed = true;
}

inline void OnGameTick() {
  if (!state.installed || state.variable.values == nullptr) return;
  for (std::size_t slot = 0u; slot < state.remembered.size(); ++slot) {
    std::atomic_ref<int32_t> value(state.variable.values[slot]);
    const int32_t current = value.load(std::memory_order_relaxed);
    if (current <= LIMIT_MB) continue;
    state.remembered[slot] = current;
    state.lowered[slot] = true;
    value.store(LIMIT_MB, std::memory_order_relaxed);
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      const char* const thread_name = (slot == 0u ? "game thread" : "render thread");
      const auto message = std::format(
          "Texture loading limit lowered: {} -> {} ({})", current, LIMIT_MB, thread_name);
      TracyMessage(message.data(), message.size());
    }
#endif
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  if (state.variable.values != nullptr) {
    for (std::size_t slot = 0u; slot < state.lowered.size(); ++slot) {
      if (!state.lowered[slot]) continue;
      std::atomic_ref<int32_t> value(state.variable.values[slot]);
      int32_t expected = LIMIT_MB;
      value.compare_exchange_strong(expected, state.remembered[slot], std::memory_order_relaxed);
    }
  }
  state.lowered = {};
  state.remembered = {};
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::texture_loading
