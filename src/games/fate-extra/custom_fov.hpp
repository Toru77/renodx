#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./cutscene_state.hpp"
#include "./game_objects.hpp"
#include "./material_copies.hpp"
#include "./options.hpp"
#include "./outline_fade.hpp"
#include "./pattern_scan.hpp"
#include "./visible_characters.hpp"

namespace fate_extra::custom_fov {

using namespace std::string_view_literals;

using GetCameraViewFn = void(__fastcall*)(uint8_t* component, float delta_time, uint8_t* view);

inline constexpr std::size_t MAX_CACHED_CLASSES = 8u;
inline constexpr std::size_t OWNER_OFFSET = 0xA0u;
inline constexpr std::size_t OBJECT_CLASS_OFFSET = 0x10u;
inline constexpr std::size_t SERIAL_OFFSET = 0x10u;
inline constexpr std::size_t USTRUCT_SIZE_OFFSET = 0x58u;
inline constexpr std::size_t FFIELD_CLASS_OFFSET = 0x08u;
inline constexpr std::size_t FPROPERTY_OFFSET_OFFSET = 0x4Cu;
inline constexpr std::size_t FPROPERTY_BOOL_BYTES_OFFSET = 0x78u;
inline constexpr std::size_t VIEW_FOV_OFFSET = 0x18u;
inline constexpr float MIN_FOV = 5.f;
inline constexpr float MAX_FOV = 170.f;
inline constexpr double FOV_EASE_SECONDS = 0.35;
inline constexpr uint64_t NO_TICK = ~uint64_t{0};

inline constexpr std::array<pattern_scan::ByteCheck, 1> FOV_STORE_CHECKS = {{
    {.offset = 0xEFAu, .bytes = "\xF3\x0F\x11\x47\x18"sv},
}};

struct ClassCache {
  const uint8_t* class_object = nullptr;
  int32_t index = 0;
  int32_t serial = 0;
  uint64_t name = 0u;
  int32_t fov_origin_offset = -1;
  int32_t skip_fov_control_offset = -1;
  uint8_t skip_fov_control_mask = 0u;
};

struct State {
  GetCameraViewFn get_camera_view = nullptr;
  reshade::api::device* device = nullptr;
  const uint8_t* camera_class = nullptr;
  uint64_t fov_origin_name = 0u;
  uint64_t skip_fov_control_name = 0u;
  uint64_t float_property = 0u;
  uint64_t bool_property = 0u;
  std::array<ClassCache, MAX_CACHED_CLASSES> classes = {};
  std::size_t next_cache = 0u;
  uint64_t last_tick = NO_TICK;
  uint64_t last_evaluated_tick = NO_TICK;
  std::chrono::steady_clock::time_point last_time{};
  float weight = 0.f;
  bool last_off = false;
  bool warned_missing_properties = false;
  bool installed = false;
};
inline State state;

inline uint64_t FieldTypeName(const uint8_t* property) {
  if (property == nullptr) return 0u;
  const uint8_t* const field_class =
      material_copies::ReadAt<const uint8_t*>(property, FFIELD_CLASS_OFFSET);
  if (field_class == nullptr) return 0u;
  return material_copies::ReadAt<uint64_t>(field_class, 0u);
}

inline void __fastcall HookGetCameraView(uint8_t* component, float delta_time, uint8_t* view) {
  state.get_camera_view(component, delta_time, view);
  if (options::custom_fov == 0.f && state.weight <= 0.f) {
    state.last_off = true;
    return;
  }
  if (component == nullptr || view == nullptr) return;
  const uint8_t* const owner =
      material_copies::ReadAt<const uint8_t*>(component, OWNER_OFFSET);
  if (owner == nullptr) return;
  if (state.camera_class == nullptr) {
    state.camera_class =
        static_cast<const uint8_t*>(game_objects::Find(L"/Script/Record.RecPlayerCameraBase"));
  }
  if (!visible_characters::IsA(owner, state.camera_class)) return;
  // Wait for game_tick so cutscene_state.active is updated.
  if (cutscene_state::state.tick == 0u) return;

  const uint8_t* const actor_class =
      material_copies::ReadAt<const uint8_t*>(owner, OBJECT_CLASS_OFFSET);
  if (actor_class == nullptr) return;

  ClassCache* class_cache = nullptr;
  for (ClassCache& cache : state.classes) {
    if (cache.class_object != actor_class) continue;
    if (outline_fade::IsAliveNamed(cache.class_object, cache.index, cache.serial, cache.name)) {
      class_cache = &cache;
    } else {
      cache = {};
    }
    break;
  }
  if (class_cache == nullptr) {
    for (ClassCache& cache : state.classes) {
      if (cache.class_object == nullptr) {
        class_cache = &cache;
        break;
      }
    }
    if (class_cache == nullptr) {
      class_cache = &state.classes[state.next_cache % state.classes.size()];
      ++state.next_cache;
    }

    ClassCache resolved{};
    resolved.class_object = actor_class;
    resolved.index =
        material_copies::ReadAt<int32_t>(actor_class, outline_fade::OBJECT_INDEX_OFFSET);
    if (const uint8_t* item = game_objects::GetItemByIndex(resolved.index); item != nullptr) {
      resolved.serial = material_copies::ReadAt<int32_t>(item, SERIAL_OFFSET);
    }
    resolved.name =
        material_copies::ReadAt<uint64_t>(actor_class, outline_fade::OBJECT_NAME_OFFSET);
    if (!outline_fade::IsAliveNamed(
            resolved.class_object, resolved.index, resolved.serial, resolved.name)) {
      return;
    }
    const int32_t class_size =
        material_copies::ReadAt<int32_t>(actor_class, USTRUCT_SIZE_OFFSET);
    const uint8_t* const fov_property =
        game_objects::FindProperty(actor_class, state.fov_origin_name);
    const uint8_t* const skip_property =
        game_objects::FindProperty(actor_class, state.skip_fov_control_name);
    if (class_size > 0 && fov_property != nullptr && skip_property != nullptr
        && FieldTypeName(fov_property) == state.float_property
        && FieldTypeName(skip_property) == state.bool_property) {
      const int32_t fov_offset =
          material_copies::ReadAt<int32_t>(fov_property, FPROPERTY_OFFSET_OFFSET);
      const int32_t skip_offset =
          material_copies::ReadAt<int32_t>(skip_property, FPROPERTY_OFFSET_OFFSET);
      const uint8_t field_size =
          material_copies::ReadAt<uint8_t>(skip_property, FPROPERTY_BOOL_BYTES_OFFSET);
      const uint8_t byte_offset =
          material_copies::ReadAt<uint8_t>(skip_property, FPROPERTY_BOOL_BYTES_OFFSET + 1u);
      const uint8_t byte_mask =
          material_copies::ReadAt<uint8_t>(skip_property, FPROPERTY_BOOL_BYTES_OFFSET + 2u);
      if (fov_offset >= 0 && static_cast<int64_t>(fov_offset) + 4 <= class_size
          && skip_offset >= 0 && field_size == 1u && byte_mask != 0u
          && static_cast<int64_t>(skip_offset) + byte_offset + field_size <= class_size) {
        resolved.fov_origin_offset = fov_offset;
        resolved.skip_fov_control_offset = skip_offset + byte_offset;
        resolved.skip_fov_control_mask = byte_mask;
      }
    }
    if (resolved.fov_origin_offset < 0 || resolved.skip_fov_control_offset < 0) {
      if (!state.warned_missing_properties) {
        state.warned_missing_properties = true;
        renodx::utils::log::w(
            "fate-extra custom_fov: FOVOrigin or SkipFOVControl property is missing or invalid; "
            "that camera keeps the game's FOV.");
      }
    }
    *class_cache = resolved;
  }
  if (class_cache->fov_origin_offset < 0 || class_cache->skip_fov_control_offset < 0) return;

  const uint8_t skip_byte = material_copies::ReadAt<uint8_t>(
      owner, static_cast<std::size_t>(class_cache->skip_fov_control_offset));
  const bool skip_control = (skip_byte & class_cache->skip_fov_control_mask) != 0u;

  const uint64_t tick = cutscene_state::state.tick;
  if (state.last_tick != tick) {
    const auto now = std::chrono::steady_clock::now();
    const bool off = options::custom_fov == 0.f;
    const bool target_active =
        !off && !cutscene_state::state.active && !skip_control;
    const float target_weight = target_active ? 1.f : 0.f;
    const bool toggled_on = state.last_off && !off && state.weight <= 0.f;
    const bool evaluated_previous = state.last_evaluated_tick != NO_TICK
                                    && state.last_evaluated_tick + 1u == tick;
    if (toggled_on) {
      // The Off fast path skips ticks, so start the On fade from zero now.
      state.weight = 0.f;
    } else if (!evaluated_previous) {
      state.weight = target_weight;
    } else {
      const double elapsed =
          std::chrono::duration<double>(now - state.last_time).count();
      const float step = static_cast<float>(elapsed / FOV_EASE_SECONDS);
      if (step > 0.f) {
        if (state.weight < target_weight) {
          state.weight = std::min(target_weight, state.weight + step);
        } else if (state.weight > target_weight) {
          state.weight = std::max(target_weight, state.weight - step);
        }
      }
    }
    state.last_tick = tick;
    state.last_time = now;
    state.last_evaluated_tick = tick;
    state.last_off = off;
  }
  if (state.weight <= 0.f) return;

  const float game_fov = material_copies::ReadAt<float>(view, VIEW_FOV_OFFSET);
  if (!std::isfinite(game_fov)) return;
  const float origin = material_copies::ReadAt<float>(
      owner, static_cast<std::size_t>(class_cache->fov_origin_offset));
  const float ratio =
      (std::isfinite(origin) && origin > 0.f) ? (game_fov / origin) : 1.f;
  const float target =
      std::clamp(options::camera_fov * ratio, MIN_FOV, MAX_FOV);
  const float shown = game_fov + (target - game_fov) * state.weight;
  std::memcpy(view + VIEW_FOV_OFFSET, &shown, sizeof(shown));
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    if (!cutscene_state::state.installed) {
      renodx::utils::log::w(
          "fate-extra custom_fov: cutscene state unavailable; Custom FOV unavailable.");
      return;
    }
    if (!game_objects::Initialize()) {
      renodx::utils::log::w(
          "fate-extra custom_fov: game objects unavailable; Custom FOV unavailable.");
      return;
    }
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra custom_fov: main module .text section is unavailable; "
          "Custom FOV unavailable.");
      return;
    }
    const uint8_t* const rename =
        pattern_scan::FindUniquePattern(text.begin, text.size, game_objects::RENAME_PATTERN);
    const uint8_t* const cine_camera_view = pattern_scan::FindUniquePattern(
        text.begin, text.size, visible_characters::CINE_CAMERA_VIEW_PATTERN);
    if (rename == nullptr || cine_camera_view == nullptr) {
      renodx::utils::log::w(
          "fate-extra custom_fov: camera view pattern was not found; Custom FOV unavailable.");
      return;
    }
    const uint8_t* const get_camera_view =
        pattern_scan::ResolveCall(text, cine_camera_view + 0x26);
    if (get_camera_view == nullptr) {
      renodx::utils::log::w(
          "fate-extra custom_fov: camera view call does not match; Custom FOV unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, rename, visible_characters::RENAME_CHECKS)
        || !pattern_scan::MatchesAll(
            text, get_camera_view, visible_characters::CAMERA_VIEW_CHECKS)
        || !pattern_scan::MatchesAll(text, get_camera_view, FOV_STORE_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra custom_fov: camera view fields do not match; Custom FOV unavailable.");
      return;
    }
    state.fov_origin_name = game_objects::MakeName(L"FOVOrigin");
    state.skip_fov_control_name = game_objects::MakeName(L"SkipFOVControl");
    state.float_property = game_objects::MakeName(L"FloatProperty");
    state.bool_property = game_objects::MakeName(L"BoolProperty");
    if (state.fov_origin_name == 0u || state.skip_fov_control_name == 0u
        || state.float_property == 0u || state.bool_property == 0u) {
      renodx::utils::log::w(
          "fate-extra custom_fov: names are unavailable; Custom FOV unavailable.");
      return;
    }
    state.get_camera_view =
        reinterpret_cast<GetCameraViewFn>(const_cast<uint8_t*>(get_camera_view));
  }

  if (state.get_camera_view == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.get_camera_view, &HookGetCameraView),
    };
    renodx::utils::detour::Install(hooks);
    state.last_tick = NO_TICK;
    state.last_evaluated_tick = NO_TICK;
    state.last_time = {};
    state.weight = 0.f;
    state.last_off = options::custom_fov == 0.f;
    state.installed = true;
  } catch (const std::exception& error) {
    state.get_camera_view = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra custom_fov: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.get_camera_view != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.get_camera_view, &HookGetCameraView),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra custom_fov: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the scan results for the next device.
  state.camera_class = nullptr;
  state.classes = {};
  state.next_cache = 0u;
  state.last_tick = NO_TICK;
  state.last_evaluated_tick = NO_TICK;
  state.last_time = {};
  state.weight = 0.f;
  state.last_off = false;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::custom_fov
