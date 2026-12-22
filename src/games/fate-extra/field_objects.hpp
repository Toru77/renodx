#pragma once

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::field_objects {

using ReturnQueue = void(__fastcall*)(uint8_t* queue, float seconds);
using GetSettings = uint8_t*(__fastcall*)();

struct State {
  ReturnQueue return_queue = nullptr;
  GetSettings get_settings = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 40> RETURN_QUEUE_PATTERN = {
    0x48, 0x89, 0x74, 0x24, 0x20, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0x6C, 0x24,
    0x38, 0x48, 0x8B, 0xF1, 0xE8, -1, -1, -1, -1, 0x48, 0x85, 0xC0, 0x74, 0x08, 0x8B, 0xA8,
    0xA8, 0x01, 0x00, 0x00, 0xEB, 0x02, 0x33, 0xED, 0x4C, 0x89,
};

inline void __fastcall HookReturnQueue(uint8_t* queue, float seconds) {
  int32_t before_first = 0;
  int32_t before_second = 0;
  if (queue != nullptr) {
    std::memcpy(&before_first, queue + 0x68, sizeof(before_first));
    std::memcpy(&before_second, queue + 0x78, sizeof(before_second));
  }
  if (before_first == 0 && before_second == 0) {
    state.return_queue(queue, seconds);
    return;
  }

#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Restore field objects");
#endif

  uint8_t* settings = nullptr;
  if (options::restore_field_objects_one_by_one != 0.f && state.get_settings != nullptr) {
    settings = state.get_settings();
  }
  int32_t saved_first = 0;
  int32_t saved_second = 0;
  if (settings != nullptr) {
    std::memcpy(&saved_first, settings + 0x1A8, sizeof(saved_first));
    std::memcpy(&saved_second, settings + 0x1AC, sizeof(saved_second));
    const int32_t one = 1;
    if (saved_first == 0 || saved_first > 1) {
      std::memcpy(settings + 0x1A8, &one, sizeof(one));
    }
    if (saved_second == 0 || saved_second > 1) {
      std::memcpy(settings + 0x1AC, &one, sizeof(one));
    }
  }

  state.return_queue(queue, seconds);

  if (settings != nullptr) {
    std::memcpy(settings + 0x1A8, &saved_first, sizeof(saved_first));
    std::memcpy(settings + 0x1AC, &saved_second, sizeof(saved_second));
  }

#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    int32_t after_first = 0;
    int32_t after_second = 0;
    std::memcpy(&after_first, queue + 0x68, sizeof(after_first));
    std::memcpy(&after_second, queue + 0x78, sizeof(after_second));
    const int32_t removed = (before_first + before_second) - (after_first + after_second);
    const int32_t left = after_first + after_second;
    const std::string text = std::format("{} done, {} left", removed, left);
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
          "fate-extra field_objects: main module .text section is unavailable; "
          "Restore Field Objects One By One unavailable.");
      return;
    }
    const uint8_t* const return_queue =
        pattern_scan::FindUniquePattern(text.begin, text.size, RETURN_QUEUE_PATTERN);
    if (return_queue == nullptr) {
      renodx::utils::log::w(
          "fate-extra field_objects: return queue pattern not found; "
          "Restore Field Objects One By One unavailable.");
      return;
    }
    const auto call_target = [&](const uint8_t* match, std::size_t call_offset) -> const uint8_t* {
      const std::size_t match_offset = static_cast<std::size_t>(match - text.begin);
      if (match_offset + call_offset + 5u > text.size || match[call_offset] != 0xE8) {
        return nullptr;
      }
      int32_t displacement = 0;
      std::memcpy(&displacement, match + call_offset + 1u, sizeof(displacement));
      const intptr_t target_offset =
          static_cast<intptr_t>(match_offset + call_offset + 5u) + displacement;
      if (target_offset < 0 || static_cast<std::size_t>(target_offset) >= text.size) {
        return nullptr;
      }
      return text.begin + target_offset;
    };
    const uint8_t* const get_settings = call_target(return_queue, 0x12u);
    if (get_settings == nullptr || call_target(return_queue, 0x2Bu) != get_settings) {
      renodx::utils::log::w(
          "fate-extra field_objects: call site checks do not match; "
          "Restore Field Objects One By One unavailable.");
      return;
    }
    state.return_queue = reinterpret_cast<ReturnQueue>(const_cast<uint8_t*>(return_queue));
    state.get_settings = reinterpret_cast<GetSettings>(const_cast<uint8_t*>(get_settings));
  }

  if (state.return_queue == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.return_queue, &HookReturnQueue),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.return_queue = nullptr;
    state.get_settings = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra field_objects: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.return_queue != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.return_queue, &HookReturnQueue),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra field_objects: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::field_objects
