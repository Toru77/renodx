#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>
#include <vector>

#include <include/reshade.hpp>
#include <tracy/Tracy.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::slow_work_stats {

using LoadFile = void*(__fastcall*)(
    void* outer, const wchar_t* name, uint32_t flags, void* archive, void* context);
using WaitForLoading = void(__fastcall*)(void* loader, int32_t request);
using ShowMenu = void(__fastcall*)(void* widget, void* player, int32_t order);
using ReturnQueue = void(__fastcall*)(uint8_t* queue, float seconds);

struct State {
  LoadFile load_file = nullptr;
  WaitForLoading wait_for_loading = nullptr;
  ShowMenu show_menu = nullptr;
  ReturnQueue return_queue = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 32> LOAD_FILE_PATTERN = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x68, 0x18, 0x48, 0x89, 0x70, 0x20,
    0x48, 0x89, 0x48, 0x08, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83,
    0xEC, 0x40,
};

inline constexpr std::array<int, 21> WAIT_FOR_LOADING_PATTERN = {
    0x40, 0x55, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x63, 0xEA, 0x48, 0x8B, 0xF1,
    0x0F, 0xAE, 0xF8, 0x45, 0x33, 0xFF,
};

inline constexpr std::array<int, 21> SHOW_MENU_PATTERN = {
    0x40, 0x55, 0x53, 0x57, 0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0xF8, 0xFB, 0xFF, 0xFF, 0x48,
    0x81, 0xEC, 0x08, 0x05, 0x00, 0x00,
};

inline constexpr std::array<int, 40> RETURN_QUEUE_PATTERN = {
    0x48, 0x89, 0x74, 0x24, 0x20, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0x6C, 0x24,
    0x38, 0x48, 0x8B, 0xF1, 0xE8, -1, -1, -1, -1, 0x48, 0x85, 0xC0, 0x74, 0x08, 0x8B, 0xA8,
    0xA8, 0x01, 0x00, 0x00, 0xEB, 0x02, 0x33, 0xED, 0x4C, 0x89,
};

inline void* __fastcall HookLoadFile(
    void* outer, const wchar_t* name, uint32_t flags, void* archive, void* context) {
  ZoneScopedN("Load file");
  if (TracyIsConnected && name != nullptr) {
    const int size = WideCharToMultiByte(
        CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
    if (size > 1) {
      std::string text(static_cast<std::size_t>(size), '\0');
      WideCharToMultiByte(CP_UTF8, 0, name, -1, text.data(), size, nullptr, nullptr);
      text.resize(static_cast<std::size_t>(size - 1));
      ZoneText(text.data(), text.size());
    }
  }
  return state.load_file(outer, name, flags, archive, context);
}

inline void __fastcall HookWaitForLoading(void* loader, int32_t request) {
  ZoneScopedN("Wait for loading");
  if (TracyIsConnected) {
    const std::string text = std::to_string(request);
    ZoneText(text.data(), text.size());
  }
  state.wait_for_loading(loader, request);
}

inline void __fastcall HookShowMenu(void* widget, void* player, int32_t order) {
  ZoneScopedN("Show menu");
  if (TracyIsConnected && widget != nullptr) {
    const uint8_t* class_object = nullptr;
    std::memcpy(&class_object, static_cast<const uint8_t*>(widget) + 0x10, sizeof(class_object));
    if (class_object != nullptr) {
      const std::string text = game_objects::ObjectName(class_object);
      if (!text.empty()) {
        ZoneText(text.data(), text.size());
      }
    }
  }
  state.show_menu(widget, player, order);
}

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
  ZoneScopedN("Restore field objects");
  state.return_queue(queue, seconds);
  int32_t after_first = 0;
  int32_t after_second = 0;
  if (queue != nullptr) {
    std::memcpy(&after_first, queue + 0x68, sizeof(after_first));
    std::memcpy(&after_second, queue + 0x78, sizeof(after_second));
  }
  if (TracyIsConnected) {
    const int32_t removed = (before_first + before_second) - (after_first + after_second);
    const int32_t left = after_first + after_second;
    const std::string text = std::format("{} done, {} left", removed, left);
    ZoneText(text.data(), text.size());
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  game_objects::Initialize();
  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra slow_work_stats: main module .text section is unavailable; slow work stats unavailable.");
      return;
    }
    const uint8_t* const load_file =
        pattern_scan::FindUniquePattern(text.begin, text.size, LOAD_FILE_PATTERN);
    if (load_file == nullptr) {
      renodx::utils::log::w(
          "fate-extra slow_work_stats: load file pattern not found; Load file zone unavailable.");
    } else {
      state.load_file = reinterpret_cast<LoadFile>(const_cast<uint8_t*>(load_file));
    }
    const uint8_t* const wait_for_loading =
        pattern_scan::FindUniquePattern(text.begin, text.size, WAIT_FOR_LOADING_PATTERN);
    if (wait_for_loading == nullptr) {
      renodx::utils::log::w(
          "fate-extra slow_work_stats: wait for loading pattern not found; Wait for loading zone unavailable.");
    } else {
      state.wait_for_loading =
          reinterpret_cast<WaitForLoading>(const_cast<uint8_t*>(wait_for_loading));
    }
    const uint8_t* const show_menu =
        pattern_scan::FindUniquePattern(text.begin, text.size, SHOW_MENU_PATTERN);
    if (show_menu == nullptr) {
      renodx::utils::log::w(
          "fate-extra slow_work_stats: show menu pattern not found; Show menu zone unavailable.");
    } else {
      state.show_menu = reinterpret_cast<ShowMenu>(const_cast<uint8_t*>(show_menu));
    }
    const uint8_t* const return_queue =
        pattern_scan::FindUniquePattern(text.begin, text.size, RETURN_QUEUE_PATTERN);
    if (return_queue == nullptr) {
      renodx::utils::log::w(
          "fate-extra slow_work_stats: return queue pattern not found; Restore field objects zone unavailable.");
    } else {
      state.return_queue = reinterpret_cast<ReturnQueue>(const_cast<uint8_t*>(return_queue));
    }
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.load_file != nullptr) {
    hooks.emplace_back(&state.load_file, &HookLoadFile);
  }
  if (state.wait_for_loading != nullptr) {
    hooks.emplace_back(&state.wait_for_loading, &HookWaitForLoading);
  }
  if (state.show_menu != nullptr) {
    hooks.emplace_back(&state.show_menu, &HookShowMenu);
  }
  if (state.return_queue != nullptr) {
    hooks.emplace_back(&state.return_queue, &HookReturnQueue);
  }
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.load_file = nullptr;
    state.wait_for_loading = nullptr;
    state.show_menu = nullptr;
    state.return_queue = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra slow_work_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    if (state.load_file != nullptr) {
      hooks.emplace_back(&state.load_file, &HookLoadFile);
    }
    if (state.wait_for_loading != nullptr) {
      hooks.emplace_back(&state.wait_for_loading, &HookWaitForLoading);
    }
    if (state.show_menu != nullptr) {
      hooks.emplace_back(&state.show_menu, &HookShowMenu);
    }
    if (state.return_queue != nullptr) {
      hooks.emplace_back(&state.return_queue, &HookReturnQueue);
    }
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra slow_work_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::slow_work_stats

#endif
