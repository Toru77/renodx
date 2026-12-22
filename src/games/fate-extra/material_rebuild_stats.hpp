#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <intrin.h>
#include <string>
#include <vector>

#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./character_file_stats.hpp"
#include "./game_objects.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::material_rebuild_stats {

using RebuildCharacterMaterials = void(__fastcall*)(uint8_t* component, uint8_t quality);
using GatherCharacterMaterials = void(__fastcall*)(uint8_t* component, uint8_t in_background);
using RequestFiles = void*(__fastcall*)(
    void* manager, void* result, void* files, void* callback, int32_t priority, bool, bool, void* debug_name);
using WaitForFiles = uint8_t(__fastcall*)(uint8_t* handle, float timeout, bool start_stalled);
using WasRecentlyRendered = bool(__fastcall*)(uint8_t* actor, float seconds);

struct State {
  RebuildCharacterMaterials rebuild_character_materials = nullptr;
  GatherCharacterMaterials gather_character_materials = nullptr;
  RequestFiles request_files = nullptr;
  WaitForFiles wait_for_files = nullptr;
  WasRecentlyRendered was_recently_rendered = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::size_t MAX_ZONE_TEXT = 4000u;

inline constexpr std::array<int, 25> REBUILD_CHARACTER_MATERIALS_PATTERN = {
    0x40, 0x53, 0x57, 0x48, 0x83, 0xEC, 0x58, 0x48, 0x8B, 0x05, -1, -1, -1, -1,
    0x0F, 0xB6, 0xFA, 0x48, 0x8B, 0xD9, 0x80, 0x38, 0x00, 0x74, 0x2C,
};

inline constexpr std::array<int, 24> GATHER_CHARACTER_MATERIALS_PATTERN = {
    0x88, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x53, 0x56,
    0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xD9,
};

inline constexpr std::array<int, 46> REQUEST_FILES_PATTERN = {
    0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41,
    0x57, 0x48, 0x8D, 0x6C, 0x24, 0xE8, 0x48, 0x81, 0xEC, 0x18, 0x01, 0x00,
    0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89,
    0x45, 0x00, 0x4C, 0x8B, 0xBD, 0x98, 0x00, 0x00, 0x00,
};

inline constexpr std::array<int, 25> WAIT_FOR_FILES_PATTERN = {
    0x44, 0x88, 0x44, 0x24, 0x18, 0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x41, 0x55,
    0x48, 0x8D, 0x6C, 0x24, 0xB1, 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00,
};

inline constexpr std::array<int, 24> WAS_RECENTLY_RENDERED_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B,
    0x01, 0x48, 0x8B, 0xD9, 0x0F, 0x29, 0x7C, 0x24, 0x20, 0x0F, 0x28, 0xF9,
};

inline void CutZoneText(std::string& text) {
  if (text.size() > MAX_ZONE_TEXT) {
    text.resize(MAX_ZONE_TEXT);
  }
}

inline void AppendPaths(std::string& text, const uint8_t* data, int32_t count) {
  if (data == nullptr || count <= 0) return;
  for (int32_t i = 0; i < count && text.size() < MAX_ZONE_TEXT; ++i) {
    text.push_back('\n');
    text += game_objects::NameText(data + static_cast<std::size_t>(i) * 0x18);
  }
}

inline void __fastcall HookRebuildCharacterMaterials(uint8_t* component, uint8_t quality) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.rebuild_character_materials(component, quality);
    return;
  }
  ZoneScopedN("Rebuild character materials");

  const uint8_t* owner = nullptr;
  uint8_t old_quality = 0;
  float fade = 0.0f;
  int32_t meshes = 0;
  bool files_pending = false;
  if (component != nullptr) {
    std::memcpy(&owner, component + 0xA0, sizeof(owner));
    std::memcpy(&old_quality, component + 0x502, sizeof(old_quality));
    std::memcpy(&fade, component + 0x508, sizeof(fade));
    std::memcpy(&meshes, component + 0xC0, sizeof(meshes));
    const uint8_t* pending = nullptr;
    std::memcpy(&pending, component + 0x4C0, sizeof(pending));
    files_pending = pending != nullptr;
  }
  const void* class_object = nullptr;
  uint8_t owner_flags = 0;
  if (owner != nullptr) {
    std::memcpy(&class_object, owner + 0x10, sizeof(class_object));
    std::memcpy(&owner_flags, owner + 0x58, sizeof(owner_flags));
  }
  const std::string owner_name = game_objects::ObjectName(owner);
  const std::string owner_class = game_objects::ObjectName(class_object);
  const bool hidden = (owner_flags & 0x20u) != 0u;

  std::string drawn = "?";
  if (owner != nullptr && state.was_recently_rendered != nullptr) {
    drawn = state.was_recently_rendered(const_cast<uint8_t*>(owner), 0.2f) ? "1" : "0";
  }
  const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress())
                           - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  std::string text = std::format(
      "{} | {} | quality {} -> {} | from 0x{:x} | fade {:.3f} | hidden {} | drawn {} | meshes {} | files pending {}",
      owner_name, owner_class, static_cast<unsigned>(old_quality), static_cast<unsigned>(quality), caller, fade,
      hidden ? 1 : 0, drawn, meshes, files_pending ? 1 : 0);
  CutZoneText(text);
  ZoneText(text.data(), text.size());
  state.rebuild_character_materials(component, quality);
}

inline void __fastcall HookGatherCharacterMaterials(uint8_t* component, uint8_t in_background) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.gather_character_materials(component, in_background);
    return;
  }
  character_file_stats::BeforeGather(component);
  ZoneScopedN("Gather character materials");

  const uint8_t* owner = nullptr;
  if (component != nullptr) {
    std::memcpy(&owner, component + 0xA0, sizeof(owner));
  }
  const std::string owner_name = game_objects::ObjectName(owner);
  state.gather_character_materials(component, in_background);
  int32_t files_requested = 0;
  if (component != nullptr) {
    const uint8_t* handle = nullptr;
    std::memcpy(&handle, component + 0x4C0, sizeof(handle));
    if (handle != nullptr) {
      std::memcpy(&files_requested, handle + 0x70, sizeof(files_requested));
    }
  }
  std::string text = std::format(
      "{} | in background {} | files requested {}", owner_name, in_background != 0u ? 1 : 0, files_requested);
  CutZoneText(text);
  ZoneText(text.data(), text.size());
  character_file_stats::AfterGather(component);
}

inline void* __fastcall HookRequestFiles(
    void* manager, void* result, void* files, void* callback, int32_t priority, bool first_flag, bool second_flag,
    void* debug_name) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.request_files(manager, result, files, callback, priority, first_flag, second_flag, debug_name);
  }
  ZoneScopedN("Request files");

  std::string debug;
  if (debug_name != nullptr) {
    const wchar_t* chars = nullptr;
    int32_t length = 0;
    std::memcpy(&chars, debug_name, sizeof(chars));
    std::memcpy(&length, static_cast<const uint8_t*>(debug_name) + 8, sizeof(length));
    if (chars != nullptr && length > 1) {
      const int size = WideCharToMultiByte(CP_UTF8, 0, chars, length - 1, nullptr, 0, nullptr, nullptr);
      if (size > 0) {
        debug.resize(static_cast<std::size_t>(size));
        WideCharToMultiByte(CP_UTF8, 0, chars, length - 1, debug.data(), size, nullptr, nullptr);
      }
    }
  }
  const uint8_t* data = nullptr;
  int32_t count = 0;
  if (files != nullptr) {
    std::memcpy(&data, files, sizeof(data));
    std::memcpy(&count, static_cast<const uint8_t*>(files) + 8, sizeof(count));
    if (count < 0) {
      count = 0;
    }
  }
  std::string text = debug.empty() ? std::format("files {}", count) : std::format("{} | files {}", debug, count);
  AppendPaths(text, data, count);
  CutZoneText(text);
  ZoneText(text.data(), text.size());
  return state.request_files(manager, result, files, callback, priority, first_flag, second_flag, debug_name);
}

inline uint8_t __fastcall HookWaitForFiles(uint8_t* handle, float timeout, bool start_stalled) {
  if (!game_objects::IsGameThread() || !TracyIsConnected || handle == nullptr) {
    return state.wait_for_files(handle, timeout, start_stalled);
  }
  if (handle[0x10] != 0u) {
    return state.wait_for_files(handle, timeout, start_stalled);
  }
  ZoneScopedN("Wait for files");

  const uint8_t* data = nullptr;
  int32_t count = 0;
  std::memcpy(&data, handle + 0x68, sizeof(data));
  std::memcpy(&count, handle + 0x70, sizeof(count));
  if (count < 0) {
    count = 0;
  }
  std::string text = std::format("files {}", count);
  AppendPaths(text, data, count);
  CutZoneText(text);
  ZoneText(text.data(), text.size());
  return state.wait_for_files(handle, timeout, start_stalled);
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
          "fate-extra material_rebuild_stats: main module .text section is unavailable; material rebuild stats unavailable.");
      return;
    }
    const uint8_t* const rebuild =
        pattern_scan::FindUniquePattern(text.begin, text.size, REBUILD_CHARACTER_MATERIALS_PATTERN);
    if (rebuild == nullptr) {
      renodx::utils::log::w(
          "fate-extra material_rebuild_stats: rebuild character materials pattern not found; Rebuild character materials zone unavailable.");
    } else {
      state.rebuild_character_materials =
          reinterpret_cast<RebuildCharacterMaterials>(const_cast<uint8_t*>(rebuild));
    }
    const uint8_t* const gather =
        pattern_scan::FindUniquePattern(text.begin, text.size, GATHER_CHARACTER_MATERIALS_PATTERN);
    if (gather == nullptr) {
      renodx::utils::log::w(
          "fate-extra material_rebuild_stats: gather character materials pattern not found; Gather character materials zone unavailable.");
    } else {
      state.gather_character_materials =
          reinterpret_cast<GatherCharacterMaterials>(const_cast<uint8_t*>(gather));
    }
    const uint8_t* const request =
        pattern_scan::FindUniquePattern(text.begin, text.size, REQUEST_FILES_PATTERN);
    if (request == nullptr) {
      renodx::utils::log::w(
          "fate-extra material_rebuild_stats: request files pattern not found; Request files zone unavailable.");
    } else {
      state.request_files = reinterpret_cast<RequestFiles>(const_cast<uint8_t*>(request));
    }
    const uint8_t* const wait = pattern_scan::FindUniquePattern(text.begin, text.size, WAIT_FOR_FILES_PATTERN);
    if (wait == nullptr) {
      renodx::utils::log::w(
          "fate-extra material_rebuild_stats: wait for files pattern not found; Wait for files zone unavailable.");
    } else {
      state.wait_for_files = reinterpret_cast<WaitForFiles>(const_cast<uint8_t*>(wait));
    }
    const uint8_t* const was_recently_rendered =
        pattern_scan::FindUniquePattern(text.begin, text.size, WAS_RECENTLY_RENDERED_PATTERN);
    if (was_recently_rendered == nullptr) {
      renodx::utils::log::w(
          "fate-extra material_rebuild_stats: was recently rendered pattern not found; drawn visibility unavailable.");
    } else {
      state.was_recently_rendered =
          reinterpret_cast<WasRecentlyRendered>(const_cast<uint8_t*>(was_recently_rendered));
    }
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.rebuild_character_materials != nullptr) {
    hooks.emplace_back(&state.rebuild_character_materials, &HookRebuildCharacterMaterials);
  }
  if (state.gather_character_materials != nullptr) {
    hooks.emplace_back(&state.gather_character_materials, &HookGatherCharacterMaterials);
  }
  if (state.request_files != nullptr) {
    hooks.emplace_back(&state.request_files, &HookRequestFiles);
  }
  if (state.wait_for_files != nullptr) {
    hooks.emplace_back(&state.wait_for_files, &HookWaitForFiles);
  }
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.rebuild_character_materials = nullptr;
    state.gather_character_materials = nullptr;
    state.request_files = nullptr;
    state.wait_for_files = nullptr;
    state.was_recently_rendered = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra material_rebuild_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    if (state.rebuild_character_materials != nullptr) {
      hooks.emplace_back(&state.rebuild_character_materials, &HookRebuildCharacterMaterials);
    }
    if (state.gather_character_materials != nullptr) {
      hooks.emplace_back(&state.gather_character_materials, &HookGatherCharacterMaterials);
    }
    if (state.request_files != nullptr) {
      hooks.emplace_back(&state.request_files, &HookRequestFiles);
    }
    if (state.wait_for_files != nullptr) {
      hooks.emplace_back(&state.wait_for_files, &HookWaitForFiles);
    }
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra material_rebuild_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::material_rebuild_stats

#endif
