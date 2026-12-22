#pragma once

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <intrin.h>
#include <mutex>
#include <unordered_map>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::character_shadows {

using CreateRenderTarget2D = void*(__fastcall*)(
    void* world_context, int32_t width, int32_t height, uint32_t format,
    const float* clear_color, bool auto_generate_mips);
using SetCharacterActive = bool(__fastcall*)(uint8_t* self, const bool* active);
using DrawMaterialToRenderTarget = void(__fastcall*)(
    uint8_t* world_context, void* render_target, void* material);

struct Pending {
  int32_t width = 0;
  int32_t height = 0;
  uint32_t format = 0u;
  std::array<float, 4> clear_color = {};
  bool auto_generate_mips = false;
};

struct State {
  std::mutex mutex;
  CreateRenderTarget2D create_render_target_2d = nullptr;
  SetCharacterActive set_character_active = nullptr;
  DrawMaterialToRenderTarget draw_material_to_render_target = nullptr;
  const uint8_t* activate_return_address = nullptr;
  const uint8_t* start_return_address = nullptr;
  const uint8_t* unpack_return_address = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  std::unordered_map<void*, Pending> pending;
};
inline State state;

inline constexpr std::size_t RENDER_TARGET_OFFSET = 0x4A0u;
inline constexpr std::size_t INTERFACE_OFFSET = 0xB0u;
inline constexpr std::size_t IGNORES_SWITCHING_OFFSET = 0x479u;

inline constexpr std::array<int, 36> CREATE_RENDER_TARGET_2D_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57,
    0x48, 0x83, 0xEC, 0x60, 0x8B, 0xF2, 0x41, 0x8B, 0xF8, 0x48, 0x8B, 0xD1, 0x48, 0x8B, 0xD9, 0x48,
    0x8B, 0x0D, -1, -1,
};

inline constexpr std::array<int, 34> SET_CHARACTER_ACTIVE_PATTERN = {
    0x40, 0x55, 0x53, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xB9, 0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x45, 0x27, 0x80, 0xB9, 0x78, 0x04,
};

inline constexpr std::array<int, 34> DRAW_MATERIAL_TO_RENDER_TARGET_PATTERN = {
    0x40, 0x55, 0x53, 0x41, 0x54, 0x41, 0x56, 0x48, 0x8D, 0xAC, 0x24, 0xC8, 0xFB, 0xFF, 0xFF, 0x48,
    0x81, 0xEC, 0x38, 0x05, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89,
};

inline constexpr std::array<int, 31> ACTIVATE_CALL_SITE_PATTERN = {
    0x41, 0xB9, 0x04, 0x00, 0x00, 0x00, 0x66, 0x0F, 0x7F, 0x45, 0xA7, 0x44, 0x8B, 0xC2, 0x48, 0x89,
    0x44, 0x24, 0x20, 0xE8, -1, -1, -1, -1, 0x48, 0x89, 0x83, 0xF0, 0x03, 0x00, 0x00,
};

inline constexpr std::array<int, 26> START_CALL_SITE_PATTERN = {
    0x48, 0x8B, 0xCB, 0x66, 0x0F, 0x7F, 0x44, 0x24, 0x30, 0x48, 0x89, 0x44, 0x24, 0x20, 0xE8, -1,
    -1, -1, -1, 0x48, 0x89, 0x83, 0xA0, 0x04, 0x00, 0x00,
};

inline constexpr std::array<int, 29> UNPACK_CALL_SITE_PATTERN = {
    0x4C, 0x8B, 0x87, 0xA8, 0x04, 0x00, 0x00, 0x48, 0x8B, 0xCF, 0x48, 0x8B, 0x97, 0xA0, 0x04, 0x00,
    0x00, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x9F, 0xA0, 0x04, 0x00, 0x00,
};

inline constexpr std::size_t ACTIVATE_CALL_OFFSET = 19u;
inline constexpr std::size_t START_CALL_OFFSET = 14u;
inline constexpr std::size_t UNPACK_CALL_OFFSET = 17u;

inline void* __fastcall HookCreateRenderTarget2D(
    void* world_context, int32_t width, int32_t height, uint32_t format,
    const float* clear_color, bool auto_generate_mips) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  if (return_address != state.activate_return_address && return_address != state.start_return_address) {
    return state.create_render_target_2d(
        world_context, width, height, format, clear_color, auto_generate_mips);
  }
  if (options::character_shadows != 0.f && world_context != nullptr && clear_color != nullptr) {
#ifdef FATE_EXTRA_TRACY
    ZoneScopedN("Delay character shadow");
#endif
    Pending pending = {
        .width = width,
        .height = height,
        .format = format,
        .clear_color = {},
        .auto_generate_mips = auto_generate_mips,
    };
    std::memcpy(pending.clear_color.data(), clear_color, sizeof(pending.clear_color));
    const std::unique_lock lock(state.mutex);
    state.pending[world_context] = pending;
    return nullptr;
  }
  if (options::character_shadows == 0.f) {
    const std::unique_lock lock(state.mutex);
    state.pending.erase(world_context);
  }
  return state.create_render_target_2d(
      world_context, width, height, format, clear_color, auto_generate_mips);
}

inline bool __fastcall HookSetCharacterActive(uint8_t* self, const bool* active) {
  const bool is_active = active == nullptr || *active;
  const bool result = state.set_character_active(self, active);
  if (!is_active && self != nullptr && self[IGNORES_SWITCHING_OFFSET] == 0) {
    const std::unique_lock lock(state.mutex);
    state.pending.erase(self - INTERFACE_OFFSET);
  }
  return result;
}

inline void __fastcall HookDrawMaterialToRenderTarget(
    uint8_t* world_context, void* render_target, void* material) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  if (return_address != state.unpack_return_address || render_target != nullptr || world_context == nullptr) {
    state.draw_material_to_render_target(world_context, render_target, material);
    return;
  }
  Pending pending;
  bool found = false;
  {
    const std::unique_lock lock(state.mutex);
    const auto it = state.pending.find(world_context);
    if (it != state.pending.end()) {
      pending = it->second;
      state.pending.erase(it);
      found = true;
    }
  }
  if (!found) {
    state.draw_material_to_render_target(world_context, render_target, material);
    return;
  }
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Create character shadow");
#endif
  void* const created = state.create_render_target_2d(
      world_context, pending.width, pending.height, pending.format,
      pending.clear_color.data(), pending.auto_generate_mips);
  std::memcpy(world_context + RENDER_TARGET_OFFSET, &created, sizeof(created));
  state.draw_material_to_render_target(world_context, created, material);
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
          "fate-extra character_shadows: main module .text section is unavailable; Create Character Shadows When Needed unavailable.");
      return;
    }
    const uint8_t* const create_render_target_2d =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_RENDER_TARGET_2D_PATTERN);
    const uint8_t* const set_character_active =
        pattern_scan::FindUniquePattern(text.begin, text.size, SET_CHARACTER_ACTIVE_PATTERN);
    const uint8_t* const draw_material_to_render_target =
        pattern_scan::FindUniquePattern(text.begin, text.size, DRAW_MATERIAL_TO_RENDER_TARGET_PATTERN);
    const uint8_t* const activate_call =
        pattern_scan::FindUniquePattern(text.begin, text.size, ACTIVATE_CALL_SITE_PATTERN);
    const uint8_t* const start_call =
        pattern_scan::FindUniquePattern(text.begin, text.size, START_CALL_SITE_PATTERN);
    const uint8_t* const unpack_call =
        pattern_scan::FindUniquePattern(text.begin, text.size, UNPACK_CALL_SITE_PATTERN);
    if (create_render_target_2d == nullptr
        || set_character_active == nullptr
        || draw_material_to_render_target == nullptr
        || activate_call == nullptr
        || start_call == nullptr
        || unpack_call == nullptr) {
      renodx::utils::log::w(
          "fate-extra character_shadows: one or more patterns were not found; Create Character Shadows When Needed unavailable.");
      return;
    }

    const auto call_targets = [&](const uint8_t* match, std::size_t call_offset, const uint8_t* function) {
      const std::size_t match_offset = static_cast<std::size_t>(match - text.begin);
      if (match_offset + call_offset + 5u > text.size || match[call_offset] != 0xE8) {
        return false;
      }
      int32_t displacement = 0;
      std::memcpy(&displacement, match + call_offset + 1u, sizeof(displacement));
      const intptr_t target_offset =
          static_cast<intptr_t>(match_offset + call_offset + 5u) + displacement;
      return target_offset >= 0
             && static_cast<std::size_t>(target_offset) < text.size
             && text.begin + target_offset == function;
    };
    if (!call_targets(activate_call, ACTIVATE_CALL_OFFSET, create_render_target_2d)
        || !call_targets(start_call, START_CALL_OFFSET, create_render_target_2d)
        || !call_targets(unpack_call, UNPACK_CALL_OFFSET, draw_material_to_render_target)) {
      renodx::utils::log::w(
          "fate-extra character_shadows: call site checks do not match; Create Character Shadows When Needed unavailable.");
      return;
    }

    state.create_render_target_2d =
        reinterpret_cast<CreateRenderTarget2D>(const_cast<uint8_t*>(create_render_target_2d));
    state.set_character_active =
        reinterpret_cast<SetCharacterActive>(const_cast<uint8_t*>(set_character_active));
    state.draw_material_to_render_target =
        reinterpret_cast<DrawMaterialToRenderTarget>(const_cast<uint8_t*>(draw_material_to_render_target));
    state.activate_return_address = activate_call + ACTIVATE_CALL_OFFSET + 5u;
    state.start_return_address = start_call + START_CALL_OFFSET + 5u;
    state.unpack_return_address = unpack_call + UNPACK_CALL_OFFSET + 5u;
  }

  if (state.create_render_target_2d == nullptr
      || state.set_character_active == nullptr
      || state.draw_material_to_render_target == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.create_render_target_2d, &HookCreateRenderTarget2D),
        renodx::utils::detour::Function(&state.set_character_active, &HookSetCharacterActive),
        renodx::utils::detour::Function(
            &state.draw_material_to_render_target, &HookDrawMaterialToRenderTarget),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.create_render_target_2d = nullptr;
    state.set_character_active = nullptr;
    state.draw_material_to_render_target = nullptr;
    state.activate_return_address = nullptr;
    state.start_return_address = nullptr;
    state.unpack_return_address = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra character_shadows: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.create_render_target_2d != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.create_render_target_2d, &HookCreateRenderTarget2D),
          renodx::utils::detour::Function(&state.set_character_active, &HookSetCharacterActive),
          renodx::utils::detour::Function(
              &state.draw_material_to_render_target, &HookDrawMaterialToRenderTarget),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra character_shadows: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  // Keep the pending map: a component without a texture simply draws nothing, as when inactive.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::character_shadows
