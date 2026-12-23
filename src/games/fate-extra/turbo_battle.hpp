#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "../../utils/settings.hpp"
#include "./character_movement.hpp"
#include "./early_menus.hpp"
#include "./game_objects.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::turbo_battle {

using namespace std::string_view_literals;
using character_movement::ObjectRef;

struct Key {
  uint64_t name = 0u;
  void* details = nullptr;
  void* details_refs = nullptr;
};

using IsPressedFn = bool(__fastcall*)(const uint8_t* player_input, Key* key);

inline constexpr std::size_t UENUM_NAMES_OFFSET = 0x40u;
inline constexpr std::size_t UENUM_NAMES_COUNT_OFFSET = 0x48u;
inline constexpr std::size_t UENUM_NAME_ENTRY_SIZE = 16u;
inline constexpr int32_t MAX_ENUM_NAMES = 64;
inline constexpr std::size_t ENEMY_STAGE_COUNT = 5u;
inline constexpr std::array<int, 25> GET_EFFECTIVE_TIME_DILATION_PATTERN = {
    0xF3, 0x0F, 0x10, 0x81, -1, -1, -1, -1, 0xF3, 0x0F, 0x59, 0x81,
    -1, -1, -1, -1, 0xF3, 0x0F, 0x59, 0x81, -1, -1, -1, -1, 0xC3,
};
inline constexpr std::array<int, 42> IS_PRESSED_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24,
    0x20, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xB9, 0x48, 0x81, 0xEC,
    0x90, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x4C, 0x8D, 0xB1,
};
inline constexpr std::array<pattern_scan::ByteCheck, 2> IS_PRESSED_CHECKS = {{
    {.offset = 0x25Du, .bytes = "\x0F\xB6\x7A\x1C"sv},
    {.offset = 0x265u, .bytes = "\x40\x80\xE7\x01"sv},
}};

enum class Field : uint8_t {
  ENGINE_GAME_SINGLETON,
  GAME_SINGLETON_BATTLE,
  BATTLE_MANAGER_COMPONENT,
  COMPONENT_STAGE,
  LEVEL_OWNING_WORLD,
  WORLD_PERSISTENT_LEVEL,
  LEVEL_WORLD_SETTINGS,
  WORLDSETTINGS_DEMO_DILATION,
  COUNT,
};

struct Names {
  uint64_t game_singleton = 0u;
  uint64_t record_battle_instance = 0u;
  uint64_t battle_manager_component = 0u;
  uint64_t current_battle_stage = 0u;
  uint64_t owning_world = 0u;
  uint64_t persistent_level = 0u;
  uint64_t world_settings = 0u;
  uint64_t demo_play_time_dilation = 0u;
  std::array<uint64_t, ENEMY_STAGE_COUNT> enemy_stage_entries{};
  std::array<uint64_t, 4> keys{};
  std::array<uint64_t, 3> buttons{};
};

struct FieldCache {
  const uint8_t* cls = nullptr;
  int32_t offset = -1;
  bool attempted = false;
};

struct State {
  IsPressedFn is_pressed = nullptr;
  reshade::api::device* device = nullptr;
  Names names{};
  std::array<int32_t, 3> dilation_offsets{};
  std::array<FieldCache, static_cast<std::size_t>(Field::COUNT)> fields{};
  std::array<bool, static_cast<std::size_t>(Field::COUNT)> warned_fields{};
  ObjectRef battle{};
  bool in_battle = false;
  ObjectRef target{};
  std::size_t target_offset = 0u;
  float written = 0.f;
  bool disabled = false;
  bool enemy_stages_decoded = false;
  bool enemy_stages_available = false;
  std::array<uint8_t, ENEMY_STAGE_COUNT> enemy_stages{};
  bool has_shortcut_history = false;
  int key_choice = -1;
  int button_choice = -1;
  bool key_held = false;
  bool button_held = false;
  bool warned_enemy_stages = false;
  bool warned_dilation_offset = false;
  bool installed = false;
};
inline State state;

inline void WarnOnce(bool& warned, const char* message) {
  if (warned) return;
  warned = true;
  renodx::utils::log::w("fate-extra turbo_battle: ", message);
}

inline void ResetShortcuts() {
  state.has_shortcut_history = false;
  state.key_choice = -1;
  state.button_choice = -1;
  state.key_held = false;
  state.button_held = false;
}

inline void Restore() {
  if (state.target.ptr == nullptr) return;
  if (character_movement::IsAliveRef(state.target)) {
    const float current =
        character_movement::ReadAt<float>(state.target.ptr, state.target_offset);
    if (current == state.written) {
      character_movement::WriteAt<float>(
          const_cast<uint8_t*>(state.target.ptr), state.target_offset, 1.f);
    }
  }
  state.target = {};
  state.target_offset = 0u;
  state.written = 0.f;
}

inline bool ResolveCachedField(Field field, const uint8_t* cls, uint64_t name, uint64_t type,
                               int32_t* offset, const char* label) {
  if (offset == nullptr) return false;
  const std::size_t slot = static_cast<std::size_t>(field);
  FieldCache& cache = state.fields[slot];
  if (cache.cls != cls) {
    cache.cls = cls;
    cache.offset = -1;
    cache.attempted = false;
  }
  if (!cache.attempted) {
    cache.attempted = true;
    character_movement::PropertyInfo info{};
    if (cls != nullptr && character_movement::ResolveField(cls, name, type, 0u, &info)) {
      cache.offset = info.offset;
    }
  }
  if (cache.offset < 0) {
    if (!state.warned_fields[slot]) {
      state.warned_fields[slot] = true;
      renodx::utils::log::w(
          "fate-extra turbo_battle: ", label,
          " property is missing or invalid; Turbo Battle is limited.");
    }
    return false;
  }
  *offset = cache.offset;
  return true;
}

inline bool FollowObjectProperty(Field field, const uint8_t* owner, uint64_t name,
                                 const char* label, ObjectRef* out) {
  if (owner == nullptr || out == nullptr) return false;
  const uint8_t* const cls = character_movement::ReadAt<const uint8_t*>(
      owner, character_movement::OBJECT_CLASS_OFFSET);
  int32_t offset = -1;
  if (!ResolveCachedField(field, cls, name, character_movement::state.names.object_property,
                          &offset, label)) {
    return false;
  }
  const uint8_t* const pointer =
      character_movement::ReadAt<const uint8_t*>(owner, static_cast<std::size_t>(offset));
  if (pointer == nullptr) return false;
  return character_movement::IdentifyObject(pointer, out);
}

inline void OnGameTick() {
  if (!state.installed) return;
#ifdef FATE_EXTRA_TRACY
  const auto plot_speed = [](int64_t percent) {
    if (TracyIsConnected) TracyPlot("Battle speed %", percent);
  };
#endif
  if (state.disabled) {
    Restore();
#ifdef FATE_EXTRA_TRACY
    plot_speed(100);
#endif
    return;
  }

  ObjectRef game_singleton_ref{};
  ObjectRef battle_ref{};
  const bool chain_ok =
      character_movement::IsAliveRef(character_movement::state.engine)
      && FollowObjectProperty(Field::ENGINE_GAME_SINGLETON, character_movement::state.engine.ptr,
                              state.names.game_singleton, "GameSingleton", &game_singleton_ref)
      && FollowObjectProperty(Field::GAME_SINGLETON_BATTLE, game_singleton_ref.ptr,
                              state.names.record_battle_instance, "RecordBattleInstance",
                              &battle_ref);
  if (!chain_ok) {
    state.in_battle = false;
    state.battle = {};
    Restore();
    ResetShortcuts();
#ifdef FATE_EXTRA_TRACY
    plot_speed(100);
#endif
    return;
  }
  if (!state.in_battle || !character_movement::SameRef(state.battle, battle_ref)) {
    state.in_battle = true;
    state.battle = battle_ref;
    ResetShortcuts();
  }

  const int key_choice = static_cast<int>(options::turbo_key);
  const int button_choice = static_cast<int>(options::turbo_button);
  const bool key_configured = key_choice >= static_cast<int>(options::TurboKey::CAPS_LOCK)
                              && key_choice <= static_cast<int>(options::TurboKey::V);
  const bool button_configured =
      button_choice >= static_cast<int>(options::TurboButton::SELECT)
      && button_choice <= static_cast<int>(options::TurboButton::START);
  if ((key_configured || button_configured) && state.is_pressed != nullptr) {
    DWORD foreground_process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground_process);
    if (foreground_process != GetCurrentProcessId()) {
      ResetShortcuts();
    } else {
      character_movement::PlayerChain chain{};
      const bool player_chain_ok = character_movement::ResolvePlayerChain(
          character_movement::NowSeconds(), false, &chain, nullptr, nullptr);
      if (!player_chain_ok || chain.player_input.ptr == nullptr) {
        ResetShortcuts();
      } else {
        const auto pressed = [&](uint64_t key_name) {
          Key key{.name = key_name};
          return state.is_pressed(chain.player_input.ptr, &key);
        };
        const bool key_down = key_configured && pressed(state.names.keys[key_choice]);
        const bool button_down = button_configured && pressed(state.names.buttons[button_choice]);
        if (!state.has_shortcut_history || state.key_choice != key_choice
            || state.button_choice != button_choice) {
          state.has_shortcut_history = true;
          state.key_choice = key_choice;
          state.button_choice = button_choice;
          state.key_held = key_down;
          state.button_held = button_down;
        } else {
          const bool flip = (key_down && !state.key_held) || (button_down && !state.button_held);
          state.key_held = key_down;
          state.button_held = button_down;
          if (flip) {
            renodx::utils::settings::UpdateSetting(
                "TurboBattle", (options::turbo_battle == 0.f ? 1.f : 0.f));
          }
        }
      }
    }
  } else {
    ResetShortcuts();
  }

  if (options::turbo_battle == 0.f) {
    Restore();
#ifdef FATE_EXTRA_TRACY
    plot_speed(100);
#endif
    return;
  }

  bool enemy_turn = false;
  ObjectRef component_ref{};
  bool stage_available = false;
  uint8_t stage = 0u;
  if (FollowObjectProperty(Field::BATTLE_MANAGER_COMPONENT, battle_ref.ptr,
                           state.names.battle_manager_component, "BattleManagerComponent",
                           &component_ref)) {
    int32_t stage_offset = -1;
    if (ResolveCachedField(
            Field::COMPONENT_STAGE,
            character_movement::ReadAt<const uint8_t*>(
                component_ref.ptr, character_movement::OBJECT_CLASS_OFFSET),
            state.names.current_battle_stage,
            character_movement::state.names.enum_property, &stage_offset,
            "CurrentBattleStage")) {
      stage = character_movement::ReadAt<uint8_t>(
          component_ref.ptr, static_cast<std::size_t>(stage_offset));
      stage_available = true;
    }
  }
  if (stage_available) {
    if (!state.enemy_stages_decoded) {
      state.enemy_stages_decoded = true;
      const uint8_t* const enum_object =
          static_cast<const uint8_t*>(game_objects::Find(L"/Script/Record.EBattleStage"));
      bool valid = enum_object != nullptr;
      if (valid) {
        const uint8_t* const data =
            character_movement::ReadAt<const uint8_t*>(enum_object, UENUM_NAMES_OFFSET);
        const int32_t count =
            character_movement::ReadAt<int32_t>(enum_object, UENUM_NAMES_COUNT_OFFSET);
        if (data == nullptr || count <= 0 || count > MAX_ENUM_NAMES) {
          valid = false;
        } else {
          std::array<bool, ENEMY_STAGE_COUNT> found{};
          for (int32_t i = 0; i < count && valid; ++i) {
            const std::size_t entry = static_cast<std::size_t>(i) * UENUM_NAME_ENTRY_SIZE;
            const uint64_t entry_name = character_movement::ReadAt<uint64_t>(data, entry);
            for (std::size_t j = 0; j < ENEMY_STAGE_COUNT; ++j) {
              if (entry_name != state.names.enemy_stage_entries[j]) continue;
              const int64_t value = character_movement::ReadAt<int64_t>(data, entry + 8u);
              if (value < 0 || value > 255) {
                valid = false;
                break;
              }
              state.enemy_stages[j] = static_cast<uint8_t>(value);
              found[j] = true;
            }
          }
          for (const bool present : found) {
            if (!present) valid = false;
          }
        }
      }
      state.enemy_stages_available = valid;
      if (!valid) {
        WarnOnce(state.warned_enemy_stages,
                 "EBattleStage enemy stage values are missing; Battle Speed is used.");
      }
    }
    if (state.enemy_stages_available) {
      for (const uint8_t value : state.enemy_stages) {
        if (stage == value) {
          enemy_turn = true;
          break;
        }
      }
    }
  }

  const auto speed_from_option = [](float option) {
    if (!std::isfinite(option)) return 1.f;
    const int index = std::clamp(static_cast<int>(option), 0, 8);
    return 1.f + 0.25f * static_cast<float>(index);
  };
  const float target_speed = (enemy_turn ? speed_from_option(options::enemy_turn_speed)
                                         : speed_from_option(options::battle_speed));
  if (target_speed == 1.f) {
    Restore();
#ifdef FATE_EXTRA_TRACY
    plot_speed(100);
#endif
    return;
  }

  const uint8_t* const level = character_movement::ReadAt<const uint8_t*>(
      battle_ref.ptr, early_menus::OBJECT_OUTER_OFFSET);
  ObjectRef level_ref{};
  ObjectRef world_ref{};
  ObjectRef persistent_level_ref{};
  ObjectRef settings_ref{};
  int32_t dilation_offset = -1;
  bool target_ok = false;
  if (level != nullptr && character_movement::IdentifyObject(level, &level_ref)
      && FollowObjectProperty(Field::LEVEL_OWNING_WORLD, level_ref.ptr,
                              state.names.owning_world, "OwningWorld", &world_ref)
      && FollowObjectProperty(Field::WORLD_PERSISTENT_LEVEL, world_ref.ptr,
                              state.names.persistent_level, "PersistentLevel",
                              &persistent_level_ref)
      && FollowObjectProperty(Field::LEVEL_WORLD_SETTINGS, persistent_level_ref.ptr,
                              state.names.world_settings, "WorldSettings", &settings_ref)) {
    const uint8_t* const settings_class = character_movement::ReadAt<const uint8_t*>(
        settings_ref.ptr, character_movement::OBJECT_CLASS_OFFSET);
    if (ResolveCachedField(Field::WORLDSETTINGS_DEMO_DILATION, settings_class,
                           state.names.demo_play_time_dilation,
                           character_movement::state.names.float_property, &dilation_offset,
                           "DemoPlayTimeDilation")) {
      target_ok = true;
    }
  }
  if (!target_ok) {
    Restore();
#ifdef FATE_EXTRA_TRACY
    plot_speed(100);
#endif
    return;
  }
  bool dilation_offset_valid = false;
  for (const int32_t candidate : state.dilation_offsets) {
    if (candidate == dilation_offset) {
      dilation_offset_valid = true;
      break;
    }
  }
  if (!dilation_offset_valid) {
    WarnOnce(state.warned_dilation_offset,
             "DemoPlayTimeDilation does not match GetEffectiveTimeDilation; Turbo Battle stops.");
    state.disabled = true;
    Restore();
    ResetShortcuts();
#ifdef FATE_EXTRA_TRACY
    plot_speed(100);
#endif
    return;
  }
  if (state.target.ptr != nullptr
      && !character_movement::SameRef(state.target, settings_ref)) {
    Restore();
  }
  const float current = character_movement::ReadAt<float>(
      settings_ref.ptr, static_cast<std::size_t>(dilation_offset));
  if (state.target.ptr != nullptr && !(current == 1.f || current == state.written)) {
    state.target = {};
    state.target_offset = 0u;
    state.written = 0.f;
  }
  const bool can_write = current == 1.f
                         || (state.target.ptr != nullptr && current == state.written);
#ifdef FATE_EXTRA_TRACY
  float effective = current;
#endif
  if (can_write && current != target_speed) {
    character_movement::WriteAt<float>(
        const_cast<uint8_t*>(settings_ref.ptr), static_cast<std::size_t>(dilation_offset),
        target_speed);
    state.target = settings_ref;
    state.target_offset = static_cast<std::size_t>(dilation_offset);
    state.written = target_speed;
#ifdef FATE_EXTRA_TRACY
    effective = target_speed;
#endif
  }
#ifdef FATE_EXTRA_TRACY
  if (!std::isfinite(effective)) effective = 1.f;
  plot_speed(static_cast<int64_t>(effective * 100.f + 0.5f));
#endif
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    if (!game_objects::Initialize()) {
      renodx::utils::log::w(
          "fate-extra turbo_battle: game objects unavailable; Turbo Battle unavailable.");
      return;
    }
    if (!character_movement::state.installed) {
      renodx::utils::log::w(
          "fate-extra turbo_battle: Smooth Character Movement unavailable; "
          "Turbo Battle unavailable.");
      return;
    }
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra turbo_battle: main module .text section is unavailable; "
          "Turbo Battle unavailable.");
      return;
    }
    const uint8_t* const get_effective_time_dilation =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_EFFECTIVE_TIME_DILATION_PATTERN);
    if (get_effective_time_dilation == nullptr) {
      renodx::utils::log::w(
          "fate-extra turbo_battle: GetEffectiveTimeDilation pattern not found; "
          "Turbo Battle unavailable.");
      return;
    }
    state.dilation_offsets = {
        character_movement::ReadAt<int32_t>(get_effective_time_dilation, 4u),
        character_movement::ReadAt<int32_t>(get_effective_time_dilation, 12u),
        character_movement::ReadAt<int32_t>(get_effective_time_dilation, 20u),
    };
    const uint8_t* const is_pressed = pattern_scan::FindUniquePattern(
        text.begin, text.size, IS_PRESSED_PATTERN,
        [&](const uint8_t* match) {
          return pattern_scan::MatchesAll(text, match, IS_PRESSED_CHECKS);
        });
    Names& n = state.names;
    n.game_singleton = game_objects::MakeName(L"GameSingleton");
    n.record_battle_instance = game_objects::MakeName(L"RecordBattleInstance");
    n.battle_manager_component = game_objects::MakeName(L"BattleManagerComponent");
    n.current_battle_stage = game_objects::MakeName(L"CurrentBattleStage");
    n.owning_world = game_objects::MakeName(L"OwningWorld");
    n.persistent_level = game_objects::MakeName(L"PersistentLevel");
    n.world_settings = game_objects::MakeName(L"WorldSettings");
    n.demo_play_time_dilation = game_objects::MakeName(L"DemoPlayTimeDilation");
    n.enemy_stage_entries = {
        game_objects::MakeName(L"EBattleStage::EnemyExtraAction_BeforePlayerDraw"),
        game_objects::MakeName(L"EBattleStage::EnemyExtraAction_AfterPlayerDraw"),
        game_objects::MakeName(L"EBattleStage::EnemyExtraAction_BeforePlayerTurnEnd"),
        game_objects::MakeName(L"EBattleStage::PreEnemyAction"),
        game_objects::MakeName(L"EBattleStage::EnemyAction"),
    };
    n.keys = {0u, game_objects::MakeName(L"CapsLock"), game_objects::MakeName(L"Tab"),
              game_objects::MakeName(L"V")};
    n.buttons = {0u, game_objects::MakeName(L"Gamepad_Special_Left"),
                 game_objects::MakeName(L"Gamepad_Special_Right")};
    bool names_ready = n.game_singleton != 0u && n.record_battle_instance != 0u
                       && n.battle_manager_component != 0u && n.current_battle_stage != 0u
                       && n.owning_world != 0u && n.persistent_level != 0u
                       && n.world_settings != 0u && n.demo_play_time_dilation != 0u;
    for (const uint64_t entry : n.enemy_stage_entries) {
      names_ready = names_ready && entry != 0u;
    }
    if (!names_ready) {
      renodx::utils::log::w(
          "fate-extra turbo_battle: property names unavailable; Turbo Battle unavailable.");
      return;
    }
    bool shortcut_names_ready = true;
    for (std::size_t i = 1u; i < n.keys.size(); ++i) {
      shortcut_names_ready = shortcut_names_ready && n.keys[i] != 0u;
    }
    for (std::size_t i = 1u; i < n.buttons.size(); ++i) {
      shortcut_names_ready = shortcut_names_ready && n.buttons[i] != 0u;
    }
    if (is_pressed != nullptr && shortcut_names_ready) {
      state.is_pressed = reinterpret_cast<IsPressedFn>(const_cast<uint8_t*>(is_pressed));
    } else {
      renodx::utils::log::w(
          "fate-extra turbo_battle: UPlayerInput::IsPressed or shortcut key names "
          "unavailable; shortcuts unavailable.");
    }
  }

  state.device = device;
  state.fields = {};
  state.in_battle = false;
  state.battle = {};
  ResetShortcuts();
  state.installed = true;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  if (game_objects::IsGameThread()) {
    Restore();
  }
  state.installed = false;
  state.in_battle = false;
  state.battle = {};
  ResetShortcuts();
  state.device = nullptr;
}

}  // namespace fate_extra::turbo_battle
