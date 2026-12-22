#pragma once

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <intrin.h>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::battle_characters {

using CreateAtOnce = bool(__fastcall*)(void* encounter_manager);

struct State {
  CreateAtOnce create_at_once = nullptr;
  const uint8_t* allowed_return = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 24> CALL_SITE_PATTERN = {
    0x48, 0x8B, 0xCE, 0xE8, -1, -1, -1, -1, 0x84, 0xC0, 0x0F, 0xB6, 0xDB, 0xB9, 0x01, 0x00,
    0x00, 0x00, 0x0F, 0x45, 0xD9, 0x33, 0xD2, 0x48,
};

inline constexpr std::array<int, 69> CREATE_AT_ONCE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x15, -1,
    -1, -1, -1, 0x48, 0x8B, 0xF9, 0x48, 0x8B, 0x19, 0xC6, 0x44, 0x24, 0x30, 0x00, 0xE8,
    -1, -1, -1, -1, 0x48, 0x8B, 0xD0, 0x4C, 0x8D, 0x44, 0x24, 0x30, 0x48, 0x8B, 0xCF, 0xFF,
    0x93, 0x20, 0x02, 0x00, 0x00, 0x80, 0x7C, 0x24, 0x30, 0x00, 0x48, 0x8B, 0x5C, 0x24,
    0x38, 0x0F, 0x95, 0xC0, 0x48, 0x83, 0xC4, 0x20, 0x5F, 0xC3,
};

inline bool __fastcall HookCreateAtOnce(void* encounter_manager) {
  const bool result = state.create_at_once(encounter_manager);
  if (options::create_battle_characters_one_by_one != 0.f
      && result
      && reinterpret_cast<const uint8_t*>(_ReturnAddress()) == state.allowed_return) {
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      TracyMessage("Battle character queued", sizeof("Battle character queued") - 1);
    }
#endif
    return false;
  }
  return result;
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
          "fate-extra battle_characters: main module .text section is unavailable; "
          "Create Battle Characters One By One unavailable.");
      return;
    }
    const uint8_t* const call_site =
        pattern_scan::FindUniquePattern(text.begin, text.size, CALL_SITE_PATTERN);
    if (call_site == nullptr) {
      renodx::utils::log::w(
          "fate-extra battle_characters: call site pattern not found; "
          "Create Battle Characters One By One unavailable.");
      return;
    }
    const std::size_t call_offset = static_cast<std::size_t>(call_site - text.begin);
    if (call_offset + 8u > text.size || call_site[3] != 0xE8) {
      renodx::utils::log::w(
          "fate-extra battle_characters: call site checks do not match; "
          "Create Battle Characters One By One unavailable.");
      return;
    }
    int32_t displacement = 0;
    std::memcpy(&displacement, call_site + 4u, sizeof(displacement));
    const intptr_t target_offset = static_cast<intptr_t>(call_offset + 8u) + displacement;
    if (target_offset < 0
        || static_cast<std::size_t>(target_offset) + CREATE_AT_ONCE_PATTERN.size() > text.size) {
      renodx::utils::log::w(
          "fate-extra battle_characters: call target is outside .text; "
          "Create Battle Characters One By One unavailable.");
      return;
    }
    const uint8_t* const target = text.begin + target_offset;
    for (std::size_t i = 0u; i < CREATE_AT_ONCE_PATTERN.size(); ++i) {
      if (CREATE_AT_ONCE_PATTERN[i] >= 0
          && target[i] != static_cast<uint8_t>(CREATE_AT_ONCE_PATTERN[i])) {
        renodx::utils::log::w(
            "fate-extra battle_characters: target check does not match; "
            "Create Battle Characters One By One unavailable.");
        return;
      }
    }
    state.create_at_once = reinterpret_cast<CreateAtOnce>(const_cast<uint8_t*>(target));
    state.allowed_return = call_site + 0x08u;
  }

  if (state.create_at_once == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.create_at_once, &HookCreateAtOnce),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.create_at_once = nullptr;
    state.allowed_return = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra battle_characters: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.create_at_once != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.create_at_once, &HookCreateAtOnce),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra battle_characters: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::battle_characters
