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
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::keep_screen_textures {

using FreeUnusedTextures = void(__fastcall*)(void* functor);

struct State {
  FreeUnusedTextures free_unused_textures = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 45> FREE_UNUSED_TEXTURES_PATTERN = {
    0x48, 0x83, 0xEC, 0x48, 0xE8, 0xE7, 0xEE, 0x3A, 0x00, 0x84, 0xC0, 0x0F, 0x85, 0x8A,
    0x00, 0x00, 0x00, 0x38, 0x05, -1, -1, -1, -1, 0x75, 0x1B, 0x38, 0x05, -1, -1, -1,
    -1, 0x74, 0x7A, 0xFF, 0x15, -1, -1, -1, -1, 0x3B, 0x05, -1, -1, -1, -1,
};

inline constexpr std::size_t FREE_UNUSED_TEXTURES_CHECK_SIZE = 0xB0u;
inline constexpr intptr_t FREE_UNUSED_RESOURCES_TARGET_OFFSET = 0x2E9B520 - 0x180A750;
inline constexpr std::size_t FREE_UNUSED_RESOURCES_CHECK_SIZE = 0x0Fu;

inline void __fastcall HookFreeUnusedTextures(void* functor) {
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Free screen textures");
  if (TracyIsConnected) {
    if (options::keep_screen_textures != 0.f) {
      static constexpr char text[] = "skipped";
      ZoneText(text, sizeof(text) - 1u);
    } else {
      static constexpr char text[] = "original";
      ZoneText(text, sizeof(text) - 1u);
    }
  }
#endif
  if (options::keep_screen_textures != 0.f) return;
  state.free_unused_textures(functor);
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
          "fate-extra keep_screen_textures: main module .text section is unavailable; Keep Screen Textures unavailable.");
      return;
    }
    const uint8_t* const free_unused_textures =
        pattern_scan::FindUniquePattern(text.begin, text.size, FREE_UNUSED_TEXTURES_PATTERN);
    if (free_unused_textures == nullptr) {
      renodx::utils::log::w(
          "fate-extra keep_screen_textures: free unused textures pattern was not found; Keep Screen Textures unavailable.");
      return;
    }
    const std::size_t offset = static_cast<std::size_t>(free_unused_textures - text.begin);
    if (offset + FREE_UNUSED_TEXTURES_CHECK_SIZE > text.size
        || free_unused_textures[0x9B] != 0xE8
        || std::memcmp(free_unused_textures + 0xA0, "\x48\x8D\x0D", 3u) != 0
        || std::memcmp(free_unused_textures + 0xA7, "\x48\x83\xC4\x48", 4u) != 0
        || free_unused_textures[0xAB] != 0xE9) {
      renodx::utils::log::w(
          "fate-extra keep_screen_textures: free unused textures checks do not match; Keep Screen Textures unavailable.");
      return;
    }
    int32_t displacement = 0;
    std::memcpy(&displacement, free_unused_textures + 0xAB + 1u, sizeof(displacement));
    const intptr_t target_offset =
        static_cast<intptr_t>(offset + 0xAB + 5u) + displacement;
    if (target_offset != static_cast<intptr_t>(offset) + FREE_UNUSED_RESOURCES_TARGET_OFFSET
        || target_offset < 0
        || static_cast<std::size_t>(target_offset) >= text.size
        || text.size - static_cast<std::size_t>(target_offset) < FREE_UNUSED_RESOURCES_CHECK_SIZE
        || std::memcmp(text.begin + target_offset + 0x07, "\x48\x83\xEC\x28", 4u) != 0
        || std::memcmp(text.begin + target_offset + 0x0B, "\x44\x8B\x61\x28", 4u) != 0) {
      renodx::utils::log::w(
          "fate-extra keep_screen_textures: free unused resources checks do not match; Keep Screen Textures unavailable.");
      return;
    }
    state.free_unused_textures =
        reinterpret_cast<FreeUnusedTextures>(const_cast<uint8_t*>(free_unused_textures));
  }

  if (state.free_unused_textures == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.free_unused_textures, &HookFreeUnusedTextures),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.free_unused_textures = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra keep_screen_textures: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.free_unused_textures != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.free_unused_textures, &HookFreeUnusedTextures),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra keep_screen_textures: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::keep_screen_textures
