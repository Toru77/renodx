#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./character_movement.hpp"
#include "./game_objects.hpp"
#include "./options.hpp"
#include "./outline_fade.hpp"
#include "./pattern_scan.hpp"
#include "./visible_characters.hpp"

namespace fate_extra::raw_mouse {

using namespace std::string_view_literals;

using ModifyRawFn = uint8_t*(__fastcall*)(
    uint8_t* modifier, uint8_t* result, uint8_t* player_input, const uint8_t* input,
    float delta_time);
using ModifyDeltaRotatorFn = uint8_t*(__fastcall*)(
    uint8_t* manager, uint8_t* out, float delta_time, const uint8_t* in);

inline constexpr std::size_t MAX_CACHED_CLASSES = 8u;
inline constexpr std::size_t SERIAL_OFFSET = 0x10u;
inline constexpr std::size_t INPUT_VALUE_TYPE_OFFSET = 0x0Cu;
inline constexpr std::size_t INPUT_VALUE_SIZE = 16u;
inline constexpr std::size_t PITCH_OFFSET = 0u;
inline constexpr std::size_t YAW_OFFSET = 4u;
inline constexpr float DEGREES_PER_COUNT = 0.03f;
inline constexpr float GAME_MOUSE_SCALE = 0.07f;

inline constexpr std::array<int, 29> DEAD_ZONE_MODIFY_RAW_PATTERN = {
    0x40, 0x55, 0x48, 0x8B, 0xEC, 0x48, 0x83, 0xEC, 0x50, 0x45, 0x0F, 0xB6, 0x51, 0x0C, 0x45,
    0x84, 0xD2, 0x75, -1, 0x41, 0x0F, 0x10, 0x01, 0x48, 0x8B, 0xC2, 0x0F, 0x11, 0x02,
};

inline constexpr std::array<int, 37> PROCESS_VIEW_ROTATION_PATTERN = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x55, 0x57, 0x41, 0x56,
    0x48, 0x8D, 0x6C, 0x24, 0x90, 0x48, 0x81, 0xEC, 0x70, 0x01, 0x00, 0x00, 0xF2, 0x41, 0x0F,
    0x10, 0x00, 0x48, 0x8D, 0x54, 0x24, 0x50,
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> DEAD_ZONE_MODIFY_RAW_CHECKS = {{
    {.offset = 0x23u, .bytes = "\x44\x0F\xB6\x41\x30"sv},
    {.offset = 0x62u, .bytes = "\xF3\x0F\x10\x59\x28"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 1> EVENT_THUNK_CHECKS = {{
    {.offset = 0x1Eu, .bytes = "\x48\x8B\x15"sv},
}};

struct Names {
  std::array<uint64_t, 2> axis_action{};
  std::array<uint64_t, 2> axis_key{};
  uint64_t input_modifier_dead_zone = 0u;
  uint64_t modify_delta_rotator = 0u;
  uint64_t mouse_smoothing = 0u;
  uint64_t bool_property = 0u;
  uint64_t float_property = 0u;
  std::array<uint64_t, 4> aim_properties{};
};

struct AxisState {
  const uint8_t* modifier = nullptr;
  float current_full_over_shown = 0.f;
  float pending_full_over_shown = 0.f;
};

struct ClassCache {
  const uint8_t* class_object = nullptr;
  int32_t index = 0;
  int32_t serial = 0;
  uint64_t name = 0u;
  std::array<int32_t, 4> aim_offsets = {-1, -1, -1, -1};
};

struct State {
  ModifyRawFn modify_raw = nullptr;
  ModifyDeltaRotatorFn modify_delta_rotator = nullptr;
  reshade::api::device* device = nullptr;
  Names names{};
  std::array<AxisState, 2> axes{};
  std::array<ClassCache, MAX_CACHED_CLASSES> classes{};
  std::size_t next_cache = 0u;
  const uint8_t* camera_base_class = nullptr;
  const uint8_t* smoothing_object = nullptr;
  std::size_t smoothing_offset = 0u;
  uint8_t smoothing_mask = 0u;
  bool smoothing_original = false;
  bool smoothing_applied = false;
  bool smoothing_checked = false;
  bool smoothing_available = false;
  bool installed = false;
};
inline State state;

inline void RestoreSmoothing() {
  if (!state.smoothing_applied) return;
  state.smoothing_applied = false;
  if (!state.smoothing_available || state.smoothing_object == nullptr
      || state.smoothing_mask == 0u) {
    return;
  }
  uint8_t* const address =
      const_cast<uint8_t*>(state.smoothing_object) + state.smoothing_offset;
  const uint8_t current = character_movement::ReadAt<uint8_t>(address, 0u);
  if ((current & state.smoothing_mask) != 0u) return;
  if (state.smoothing_original) {
    character_movement::SetBoolBit(address, state.smoothing_mask);
  }
}

inline uint8_t* __fastcall HookModifyRaw(
    uint8_t* modifier, uint8_t* result, uint8_t* player_input, const uint8_t* input,
    float delta_time) {
  AxisState* axis = nullptr;
  if (modifier != nullptr && input != nullptr && result != nullptr
      && input[INPUT_VALUE_TYPE_OFFSET] != 0u) {
    if (state.axes[0].modifier == modifier) {
      axis = &state.axes[0];
    } else if (state.axes[1].modifier == modifier) {
      axis = &state.axes[1];
    }
  }
  if (axis == nullptr) {
    return state.modify_raw(modifier, result, player_input, input, delta_time);
  }
  const float full = character_movement::ReadAt<float>(input, 0u);
  const float shown = std::clamp(full, -1.f, 1.f);
  std::memcpy(result, input, INPUT_VALUE_SIZE);
  character_movement::WriteAt<float>(result, 0u, shown);
  axis->current_full_over_shown =
      (std::isfinite(full) && shown != 0.f) ? (full / shown) : 0.f;
  return result;
}

inline uint8_t* __fastcall HookModifyDeltaRotator(
    uint8_t* manager, uint8_t* out, float delta_time, const uint8_t* in) {
  uint8_t* const result = state.modify_delta_rotator(manager, out, delta_time, in);
  if (options::raw_mouse == 0.f) return result;
  const float pending_yaw = state.axes[0].pending_full_over_shown;
  const float pending_pitch = state.axes[1].pending_full_over_shown;
  const bool override_yaw =
      pending_yaw != 0.f && result != nullptr && in != nullptr
      && character_movement::ReadAt<float>(result, YAW_OFFSET) != 0.f;
  const bool override_pitch =
      pending_pitch != 0.f && result != nullptr && in != nullptr
      && character_movement::ReadAt<float>(result, PITCH_OFFSET) != 0.f;
  float yaw_aim = 1.f;
  float pitch_aim = 1.f;
  if ((override_yaw || override_pitch) && manager != nullptr
      && visible_characters::state.view_target_actor != nullptr) {
    if (state.camera_base_class == nullptr) {
      state.camera_base_class = static_cast<const uint8_t*>(
          game_objects::Find(L"/Script/Record.RecPlayerCameraBase"));
    }
    const uint8_t* actor = nullptr;
    if (state.camera_base_class != nullptr) {
      const uint8_t* const candidate =
          visible_characters::state.view_target_actor(manager);
      if (candidate != nullptr
          && visible_characters::IsA(candidate, state.camera_base_class)) {
        actor = candidate;
      }
    }
    if (actor != nullptr) {
      const uint8_t* const actor_class = character_movement::ReadAt<const uint8_t*>(
          actor, character_movement::OBJECT_CLASS_OFFSET);
      if (actor_class != nullptr) {
        ClassCache* class_cache = nullptr;
        for (ClassCache& cache : state.classes) {
          if (cache.class_object != actor_class) continue;
          if (outline_fade::IsAliveNamed(
                  cache.class_object, cache.index, cache.serial, cache.name)) {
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
          resolved.index = character_movement::ReadAt<int32_t>(
              actor_class, outline_fade::OBJECT_INDEX_OFFSET);
          if (const uint8_t* item = game_objects::GetItemByIndex(resolved.index);
              item != nullptr) {
            resolved.serial = character_movement::ReadAt<int32_t>(item, SERIAL_OFFSET);
          }
          resolved.name = character_movement::ReadAt<uint64_t>(
              actor_class, outline_fade::OBJECT_NAME_OFFSET);
          if (outline_fade::IsAliveNamed(
                  resolved.class_object, resolved.index, resolved.serial, resolved.name)) {
            const int32_t class_size = character_movement::ReadAt<int32_t>(
                actor_class, character_movement::USTRUCT_SIZE_OFFSET);
            if (class_size > 0) {
              bool valid = true;
              for (std::size_t i = 0u; i < state.names.aim_properties.size(); ++i) {
                const uint8_t* const property = game_objects::FindProperty(
                    actor_class, state.names.aim_properties[i]);
                if (property == nullptr
                    || character_movement::FieldTypeName(property)
                           != state.names.float_property) {
                  valid = false;
                  break;
                }
                const int32_t offset = character_movement::ReadAt<int32_t>(
                    property, character_movement::FPROPERTY_OFFSET_OFFSET);
                if (offset < 0 || static_cast<int64_t>(offset) + 4 > class_size) {
                  valid = false;
                  break;
                }
                resolved.aim_offsets[i] = offset;
              }
              if (!valid) resolved.aim_offsets = {-1, -1, -1, -1};
            }
            *class_cache = resolved;
          }
        }
        if (class_cache != nullptr && class_cache->class_object == actor_class
            && class_cache->aim_offsets[0] >= 0 && class_cache->aim_offsets[1] >= 0
            && class_cache->aim_offsets[2] >= 0 && class_cache->aim_offsets[3] >= 0) {
          const float yaw_max = character_movement::ReadAt<float>(
              actor, static_cast<std::size_t>(class_cache->aim_offsets[0]));
          const float yaw = character_movement::ReadAt<float>(
              actor, static_cast<std::size_t>(class_cache->aim_offsets[1]));
          const float pitch_max = character_movement::ReadAt<float>(
              actor, static_cast<std::size_t>(class_cache->aim_offsets[2]));
          const float pitch = character_movement::ReadAt<float>(
              actor, static_cast<std::size_t>(class_cache->aim_offsets[3]));
          if (std::isfinite(yaw_max) && std::isfinite(yaw) && std::isfinite(pitch_max)
              && std::isfinite(pitch) && yaw_max > 0.f && yaw > 0.f && pitch_max > 0.f
              && pitch > 0.f) {
            yaw_aim = yaw_max / yaw;
            pitch_aim = pitch_max / pitch;
          }
        }
      }
    }
  }
  if (override_yaw || override_pitch) {
    const float gain =
        (DEGREES_PER_COUNT / GAME_MOUSE_SCALE) * (options::mouse_sensitivity / 100.f);
    if (override_yaw) {
      character_movement::WriteAt<float>(
          result, YAW_OFFSET,
          character_movement::ReadAt<float>(in, YAW_OFFSET) * pending_yaw * gain * yaw_aim);
    }
    if (override_pitch) {
      character_movement::WriteAt<float>(
          result, PITCH_OFFSET,
          character_movement::ReadAt<float>(in, PITCH_OFFSET) * pending_pitch * gain
              * pitch_aim);
    }
  }
  state.axes[0].pending_full_over_shown = state.axes[0].current_full_over_shown;
  state.axes[0].current_full_over_shown = 0.f;
  state.axes[1].pending_full_over_shown = state.axes[1].current_full_over_shown;
  state.axes[1].current_full_over_shown = 0.f;
  return result;
}

inline void OnGameTick() {
  if (!state.installed) return;
  if (options::raw_mouse == 0.f) {
    RestoreSmoothing();
    state.axes = {};
    return;
  }
  if (!state.smoothing_checked) {
    state.smoothing_checked = true;
    const uint8_t* const object = static_cast<const uint8_t*>(
        game_objects::Find(L"/Script/Engine.Default__InputSettings"));
    if (object != nullptr) {
      const uint8_t* const object_class = character_movement::ReadAt<const uint8_t*>(
          object, character_movement::OBJECT_CLASS_OFFSET);
      if (object_class != nullptr) {
        const uint8_t* const property = game_objects::FindProperty(
            object_class, state.names.mouse_smoothing);
        if (property != nullptr
            && character_movement::FieldTypeName(property) == state.names.bool_property) {
          const int32_t offset = character_movement::ReadAt<int32_t>(
              property, character_movement::FPROPERTY_OFFSET_OFFSET);
          const uint8_t field_size = character_movement::ReadAt<uint8_t>(
              property, character_movement::FPROPERTY_BOOL_BYTES_OFFSET);
          const uint8_t byte_offset = character_movement::ReadAt<uint8_t>(
              property, character_movement::FPROPERTY_BOOL_BYTES_OFFSET + 1u);
          const uint8_t byte_mask = character_movement::ReadAt<uint8_t>(
              property, character_movement::FPROPERTY_BOOL_BYTES_OFFSET + 2u);
          const int32_t class_size = character_movement::ReadAt<int32_t>(
              object_class, character_movement::USTRUCT_SIZE_OFFSET);
          if (class_size > 0 && offset >= 0 && field_size == 1u && byte_mask != 0u
              && static_cast<int64_t>(offset) + byte_offset + field_size <= class_size) {
            state.smoothing_object = object;
            state.smoothing_offset = static_cast<std::size_t>(offset) + byte_offset;
            state.smoothing_mask = byte_mask;
            state.smoothing_available = true;
          }
        }
      }
    }
    if (!state.smoothing_available) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: bEnableMouseSmoothing property is missing or invalid; "
          "mouse smoothing is unchanged.");
    }
  }
  if (state.smoothing_available && state.smoothing_object != nullptr) {
    uint8_t* const address =
        const_cast<uint8_t*>(state.smoothing_object) + state.smoothing_offset;
    if (!state.smoothing_applied) {
      state.smoothing_original =
          (character_movement::ReadAt<uint8_t>(address, 0u) & state.smoothing_mask) != 0u;
      state.smoothing_applied = true;
    }
    if ((character_movement::ReadAt<uint8_t>(address, 0u) & state.smoothing_mask) != 0u) {
      character_movement::ClearBoolBit(address, state.smoothing_mask);
    }
  }
  const std::array<const uint8_t*, 2> previous_modifiers = {
      state.axes[0].modifier, state.axes[1].modifier};
  state.axes[0].modifier = nullptr;
  state.axes[1].modifier = nullptr;
  character_movement::PlayerChain chain{};
  const bool chain_ok = character_movement::ResolvePlayerChain(
      character_movement::NowSeconds(), false, &chain, nullptr, nullptr);
  const uint8_t* const input = chain_ok ? chain.player_input.ptr : nullptr;
  if (input != nullptr) {
    const uint8_t* const input_class = character_movement::ReadAt<const uint8_t*>(
        input, character_movement::OBJECT_CLASS_OFFSET);
    if (input_class != nullptr
        && character_movement::ResolveDeadZoneLayout(input_class, nullptr)) {
      const auto& shared = character_movement::state.dead.shared;
      character_movement::ArrayView mappings{};
      if (character_movement::ReadArrayAt(
              input, shared.mappings_offset, character_movement::MAX_ARRAY_LOOKUP,
              &mappings)) {
        bool found[2] = {false, false};
        for (int32_t i = 0; i < mappings.count && (!found[0] || !found[1]); ++i) {
          const uint8_t* const element =
              mappings.data
              + static_cast<std::size_t>(i) * static_cast<std::size_t>(shared.mapping_size);
          const uint8_t* const action_ptr = character_movement::ReadAt<const uint8_t*>(
              element, static_cast<std::size_t>(shared.action_offset));
          if (action_ptr == nullptr) continue;
          character_movement::ObjectRef action_ref{};
          if (!character_movement::IdentifyObject(action_ptr, &action_ref)) continue;
          const uint64_t action_name = character_movement::ReadAt<uint64_t>(
              action_ptr, outline_fade::OBJECT_NAME_OFFSET);
          const uint64_t key_name = character_movement::ReadAt<uint64_t>(
              element,
              static_cast<std::size_t>(shared.key_offset + shared.key_name_offset));
          std::size_t axis_index = state.axes.size();
          for (std::size_t axis = 0u; axis < state.axes.size(); ++axis) {
            if (!found[axis] && action_name == state.names.axis_action[axis]
                && key_name == state.names.axis_key[axis]) {
              axis_index = axis;
              break;
            }
          }
          if (axis_index >= state.axes.size()) continue;
          character_movement::ArrayView modifiers{};
          if (!character_movement::ReadArrayAt(
                  element, shared.modifiers_offset, character_movement::MAX_LIVE_MODIFIERS,
                  &modifiers)) {
            continue;
          }
          for (int32_t j = 0; j < modifiers.count; ++j) {
            const uint8_t* const modifier_ptr = character_movement::ReadAt<const uint8_t*>(
                modifiers.data, static_cast<std::size_t>(j) * sizeof(void*));
            if (modifier_ptr == nullptr) continue;
            character_movement::ObjectRef modifier_ref{};
            if (!character_movement::IdentifyObject(modifier_ptr, &modifier_ref)) continue;
            const uint8_t* const modifier_class = character_movement::ReadAt<const uint8_t*>(
                modifier_ptr, character_movement::OBJECT_CLASS_OFFSET);
            if (modifier_class == nullptr) continue;
            character_movement::ObjectRef modifier_class_ref{};
            if (!character_movement::IdentifyObject(modifier_class, &modifier_class_ref)) {
              continue;
            }
            if (character_movement::ReadAt<uint64_t>(
                    modifier_class, outline_fade::OBJECT_NAME_OFFSET)
                != state.names.input_modifier_dead_zone) {
              continue;
            }
            state.axes[axis_index].modifier = modifier_ptr;
            found[axis_index] = true;
            break;
          }
        }
      }
    }
  }
  for (std::size_t i = 0u; i < state.axes.size(); ++i) {
    AxisState& axis = state.axes[i];
    if (axis.modifier == nullptr || axis.modifier != previous_modifiers[i]) {
      axis.current_full_over_shown = 0.f;
      axis.pending_full_over_shown = 0.f;
    }
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    if (!game_objects::Initialize()) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: game objects unavailable; Raw Mouse Input unavailable.");
      return;
    }
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: main module .text section is unavailable; "
          "Raw Mouse Input unavailable.");
      return;
    }
    const uint8_t* const dead_zone = pattern_scan::FindUniquePattern(
        text.begin, text.size, DEAD_ZONE_MODIFY_RAW_PATTERN);
    if (dead_zone == nullptr) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: dead zone pattern not found; Raw Mouse Input unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, dead_zone, DEAD_ZONE_MODIFY_RAW_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: dead zone fields do not match; Raw Mouse Input unavailable.");
      return;
    }
    const uint8_t* const process_view_rotation = pattern_scan::FindUniquePattern(
        text.begin, text.size, PROCESS_VIEW_ROTATION_PATTERN);
    if (process_view_rotation == nullptr) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: camera rotation pattern not found; "
          "Raw Mouse Input unavailable.");
      return;
    }
    const uint8_t* const thunk =
        pattern_scan::ResolveCall(text, process_view_rotation + 0x80);
    if (thunk == nullptr) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: camera rotation call does not match; "
          "Raw Mouse Input unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, thunk, EVENT_THUNK_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: camera rotation event fields do not match; "
          "Raw Mouse Input unavailable.");
      return;
    }
    const uint8_t* const event_name = pattern_scan::ResolveRelative(thunk + 0x21);
    if (event_name == nullptr) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: camera rotation event name is missing; "
          "Raw Mouse Input unavailable.");
      return;
    }
    state.names.axis_action = {
        game_objects::MakeName(L"IA_Axis_Right_X"),
        game_objects::MakeName(L"IA_Axis_Right_Y"),
    };
    state.names.axis_key = {
        game_objects::MakeName(L"MouseX"),
        game_objects::MakeName(L"MouseY"),
    };
    state.names.input_modifier_dead_zone =
        game_objects::MakeName(L"InputModifierDeadZone");
    state.names.modify_delta_rotator = game_objects::MakeName(L"ModifyDeltaRotator");
    state.names.mouse_smoothing = game_objects::MakeName(L"bEnableMouseSmoothing");
    state.names.bool_property = game_objects::MakeName(L"BoolProperty");
    state.names.float_property = game_objects::MakeName(L"FloatProperty");
    state.names.aim_properties = {
        game_objects::MakeName(L"YawSpeedMax"),
        game_objects::MakeName(L"YawSpeed"),
        game_objects::MakeName(L"PitchSpeedMax"),
        game_objects::MakeName(L"PitchSpeed"),
    };
    bool names_ready = state.names.input_modifier_dead_zone != 0u
                       && state.names.modify_delta_rotator != 0u
                       && state.names.mouse_smoothing != 0u
                       && state.names.bool_property != 0u
                       && state.names.float_property != 0u;
    for (const uint64_t name : state.names.axis_action) {
      names_ready = names_ready && name != 0u;
    }
    for (const uint64_t name : state.names.axis_key) {
      names_ready = names_ready && name != 0u;
    }
    for (const uint64_t name : state.names.aim_properties) {
      names_ready = names_ready && name != 0u;
    }
    if (!names_ready) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: names are unavailable; Raw Mouse Input unavailable.");
      return;
    }
    if (character_movement::ReadAt<uint64_t>(event_name, 0u)
        != state.names.modify_delta_rotator) {
      renodx::utils::log::w(
          "fate-extra raw_mouse: camera rotation event name does not match; "
          "Raw Mouse Input unavailable.");
      return;
    }
    state.modify_raw =
        reinterpret_cast<ModifyRawFn>(const_cast<uint8_t*>(dead_zone));
    state.modify_delta_rotator =
        reinterpret_cast<ModifyDeltaRotatorFn>(const_cast<uint8_t*>(thunk));
  }

  if (state.modify_raw == nullptr || state.modify_delta_rotator == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.modify_raw, &HookModifyRaw),
        renodx::utils::detour::Function(
            &state.modify_delta_rotator, &HookModifyDeltaRotator),
    };
    renodx::utils::detour::Install(hooks);
    state.axes = {};
    state.classes = {};
    state.next_cache = 0u;
    state.camera_base_class = nullptr;
    state.smoothing_object = nullptr;
    state.smoothing_offset = 0u;
    state.smoothing_mask = 0u;
    state.smoothing_original = false;
    state.smoothing_applied = false;
    state.smoothing_checked = false;
    state.smoothing_available = false;
    state.installed = true;
  } catch (const std::exception& error) {
    state.modify_raw = nullptr;
    state.modify_delta_rotator = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra raw_mouse: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.modify_raw != nullptr && state.modify_delta_rotator != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.modify_raw, &HookModifyRaw),
          renodx::utils::detour::Function(
              &state.modify_delta_rotator, &HookModifyDeltaRotator),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra raw_mouse: hook removal failed: ", error.what());
    return;
  }
  RestoreSmoothing();
  state.axes = {};
  state.classes = {};
  state.next_cache = 0u;
  state.camera_base_class = nullptr;
  state.smoothing_object = nullptr;
  state.smoothing_offset = 0u;
  state.smoothing_mask = 0u;
  state.smoothing_original = false;
  state.smoothing_applied = false;
  state.smoothing_checked = false;
  state.smoothing_available = false;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::raw_mouse
