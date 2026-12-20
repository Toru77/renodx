#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

#include <include/reshade.hpp>
#include <tracy/Tracy.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::slow_work_stats {

using GetNameEntry = const uint8_t*(__fastcall*)(const uint32_t* name_id);
using LoadFile = void*(__fastcall*)(
    void* outer, const wchar_t* name, uint32_t flags, void* archive, void* context);
using WaitForLoading = void(__fastcall*)(void* loader, int32_t request);
using CreateMenu = void*(__fastcall*)(
    void* outer, void* class_object, void* arg3, void* arg4, void* stack_arg);
using ShowMenu = void(__fastcall*)(void* widget, void* player, int32_t order);

struct State {
  GetNameEntry get_name_entry = nullptr;
  LoadFile load_file = nullptr;
  WaitForLoading wait_for_loading = nullptr;
  CreateMenu create_menu = nullptr;
  ShowMenu show_menu = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 20> GET_NAME_ENTRY_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x01, 0x8B, 0xD8, 0xC1, 0xEB, 0x10, 0x80, 0x3D,
    -1, -1, -1, -1, 0x00,
};

inline constexpr std::array<int, 32> LOAD_FILE_PATTERN = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x68, 0x18, 0x48, 0x89, 0x70, 0x20,
    0x48, 0x89, 0x48, 0x08, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83,
    0xEC, 0x40,
};

inline constexpr std::array<int, 21> WAIT_FOR_LOADING_PATTERN = {
    0x40, 0x55, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x63, 0xEA, 0x48, 0x8B, 0xF1,
    0x0F, 0xAE, 0xF8, 0x45, 0x33, 0xFF,
};

inline constexpr std::array<int, 20> CREATE_MENU_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0xAC,
    0x24, 0x70, 0xFF, 0xFF, 0xFF,
};

inline constexpr std::array<int, 21> SHOW_MENU_PATTERN = {
    0x40, 0x55, 0x53, 0x57, 0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0xF8, 0xFB, 0xFF, 0xFF, 0x48,
    0x81, 0xEC, 0x08, 0x05, 0x00, 0x00,
};

inline std::string ObjectName(const void* object) {
  if (object == nullptr || state.get_name_entry == nullptr) return {};
  const auto* const bytes = static_cast<const uint8_t*>(object);
  uint32_t name_id = 0u;
  int32_t number = 0;
  std::memcpy(&name_id, bytes + 0x18, sizeof(name_id));
  std::memcpy(&number, bytes + 0x1C, sizeof(number));
  const uint8_t* const entry = state.get_name_entry(&name_id);
  if (entry == nullptr) return {};
  uint16_t header = 0u;
  std::memcpy(&header, entry, sizeof(header));
  const bool wide = (header & 1u) != 0u;
  const std::size_t length = static_cast<std::size_t>(header >> 6);
  std::string name;
  if (wide) {
    const auto* const chars = reinterpret_cast<const wchar_t*>(entry + 2);
    const int char_count = static_cast<int>(length);
    const int size = WideCharToMultiByte(
        CP_UTF8, 0, chars, char_count, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    name.resize(static_cast<std::size_t>(size));
    WideCharToMultiByte(
        CP_UTF8, 0, chars, char_count, name.data(), size, nullptr, nullptr);
  } else {
    name.assign(reinterpret_cast<const char*>(entry + 2), length);
  }
  if (number != 0) {
    name.push_back('_');
    name += std::to_string(number - 1);
  }
  return name;
}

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

inline void* __fastcall HookCreateMenu(
    void* outer, void* class_object, void* arg3, void* arg4, void* stack_arg) {
  ZoneScopedN("Create menu");
  if (TracyIsConnected && class_object != nullptr) {
    const std::string text = ObjectName(class_object);
    if (!text.empty()) {
      ZoneText(text.data(), text.size());
    }
  }
  return state.create_menu(outer, class_object, arg3, arg4, stack_arg);
}

inline void __fastcall HookShowMenu(void* widget, void* player, int32_t order) {
  ZoneScopedN("Show menu");
  if (TracyIsConnected && widget != nullptr) {
    const uint8_t* class_object = nullptr;
    std::memcpy(&class_object, static_cast<const uint8_t*>(widget) + 0x10, sizeof(class_object));
    if (class_object != nullptr) {
      const std::string text = ObjectName(class_object);
      if (!text.empty()) {
        ZoneText(text.data(), text.size());
      }
    }
  }
  state.show_menu(widget, player, order);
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
          "fate-extra slow_work_stats: main module .text section is unavailable; slow work stats unavailable.");
      return;
    }
    const uint8_t* const get_name_entry =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_NAME_ENTRY_PATTERN);
    if (get_name_entry == nullptr) {
      renodx::utils::log::w(
          "fate-extra slow_work_stats: name entry pattern not found; menu class names unavailable.");
    } else {
      state.get_name_entry =
          reinterpret_cast<GetNameEntry>(const_cast<uint8_t*>(get_name_entry));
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
    const uint8_t* const create_menu =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_MENU_PATTERN);
    if (create_menu == nullptr) {
      renodx::utils::log::w(
          "fate-extra slow_work_stats: create menu pattern not found; Create menu zone unavailable.");
    } else {
      state.create_menu = reinterpret_cast<CreateMenu>(const_cast<uint8_t*>(create_menu));
    }
    const uint8_t* const show_menu =
        pattern_scan::FindUniquePattern(text.begin, text.size, SHOW_MENU_PATTERN);
    if (show_menu == nullptr) {
      renodx::utils::log::w(
          "fate-extra slow_work_stats: show menu pattern not found; Show menu zone unavailable.");
    } else {
      state.show_menu = reinterpret_cast<ShowMenu>(const_cast<uint8_t*>(show_menu));
    }
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.load_file != nullptr) {
    hooks.emplace_back(&state.load_file, &HookLoadFile);
  }
  if (state.wait_for_loading != nullptr) {
    hooks.emplace_back(&state.wait_for_loading, &HookWaitForLoading);
  }
  if (state.create_menu != nullptr) {
    hooks.emplace_back(&state.create_menu, &HookCreateMenu);
  }
  if (state.show_menu != nullptr) {
    hooks.emplace_back(&state.show_menu, &HookShowMenu);
  }
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.get_name_entry = nullptr;
    state.load_file = nullptr;
    state.wait_for_loading = nullptr;
    state.create_menu = nullptr;
    state.show_menu = nullptr;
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
    if (state.create_menu != nullptr) {
      hooks.emplace_back(&state.create_menu, &HookCreateMenu);
    }
    if (state.show_menu != nullptr) {
      hooks.emplace_back(&state.show_menu, &HookShowMenu);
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
