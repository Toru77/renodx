#pragma once

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::keep_screen_textures {

using namespace std::string_view_literals;

using FreeUnusedTextures = void(__fastcall*)(void* functor);

struct State {
  FreeUnusedTextures free_unused_textures = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 45> FREE_UNUSED_TEXTURES_PATTERN = {
    0x48, 0x83, 0xEC, 0x48, 0xE8, -1, -1, -1, -1, 0x84, 0xC0, 0x0F, 0x85, 0x8A,
    0x00, 0x00, 0x00, 0x38, 0x05, -1, -1, -1, -1, 0x75, 0x1B, 0x38, 0x05, -1, -1, -1,
    -1, 0x74, 0x7A, 0xFF, 0x15, -1, -1, -1, -1, 0x3B, 0x05, -1, -1, -1, -1,
};

inline constexpr std::array<int, 27> FREE_UNUSED_RESOURCES_PATTERN = {
    0x40, 0x53, 0x57, 0x41, 0x54, 0x41, 0x55, 0x48, 0x83, 0xEC, 0x28, 0x44, 0x8B, 0x61,
    0x28, 0x45, 0x33, 0xED, 0x48, 0x8B, 0xF9, 0x41, 0x8B, 0xDD, 0x45, 0x85, 0xE4,
};

inline constexpr std::array<pattern_scan::ByteCheck, 4> FREE_UNUSED_TEXTURES_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x9Bu, .bytes = "\xE8"sv},
    pattern_scan::ByteCheck{.offset = 0xA0u, .bytes = "\x48\x8D\x0D"sv},
    pattern_scan::ByteCheck{.offset = 0xA7u, .bytes = "\x48\x83\xC4\x48"sv},
    pattern_scan::ByteCheck{.offset = 0xABu, .bytes = "\xE9"sv},
};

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
    const uint8_t* const free_unused_resources =
        pattern_scan::FindUniquePattern(text.begin, text.size, FREE_UNUSED_RESOURCES_PATTERN);
    if (free_unused_resources == nullptr) {
      renodx::utils::log::w(
          "fate-extra keep_screen_textures: free unused resources pattern was not found; Keep Screen Textures unavailable.");
      return;
    }
    const uint8_t* const free_unused_textures = pattern_scan::FindUniquePattern(
        text.begin, text.size, FREE_UNUSED_TEXTURES_PATTERN,
        [&](const uint8_t* match) {
          return pattern_scan::MatchesAll(text, match, FREE_UNUSED_TEXTURES_CHECKS)
                 && pattern_scan::ResolveCall(text, match + 0xAB) == free_unused_resources;
        });
    if (free_unused_textures == nullptr) {
      renodx::utils::log::w(
          "fate-extra keep_screen_textures: free unused textures checks do not match; Keep Screen Textures unavailable.");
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
