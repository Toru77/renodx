#pragma once

#include <Windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./character_movement.hpp"
#include "./chromatic_aberration.hpp"
#include "./custom_fov.hpp"
#include "./cutscene_state.hpp"
#include "./early_files.hpp"
#include "./early_menus.hpp"
#include "./engine_settings.hpp"
#include "./film_grain.hpp"
#include "./game_objects.hpp"
#include "./lod_distance.hpp"
#include "./outline_fade.hpp"
#include "./pattern_scan.hpp"
#include "./raw_mouse.hpp"
#include "./texture_loading.hpp"
#include "./turbo_battle.hpp"
#include "./view_distance.hpp"
#include "./visible_characters.hpp"
#ifdef FATE_EXTRA_TRACY
#include <cstring>
#include <string>

#include "./tracy_zones.hpp"

#include "./animation_values.hpp"
#include "./camera_stats.hpp"
#include "./cleanup_stats.hpp"
#include "./event_script_stats.hpp"
#include "./event_scripts.hpp"
#include "./smooth_cutscenes.hpp"
#include "./update_stats.hpp"
#endif

namespace fate_extra::game_tick {

using EngineTick = void(__fastcall*)(void* engine_loop);

struct State {
  EngineTick tick = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool scanned = false;
  std::atomic<uint64_t> tick_count{0};
};
inline State state;

inline constexpr std::array<int, 39> ENGINE_TICK_PATTERN = {
    0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55,
    0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0xF8, 0xFE, 0xFF, 0xFF, 0x48,
    0x81, 0xEC, 0x08, 0x02, 0x00, 0x00, 0x48, 0x8D, 0x85, 0x60, 0x01, 0x00, 0x00,
};

inline void __fastcall HookEngineTick(void* engine_loop) {
  game_objects::game_thread_id.store(GetCurrentThreadId(), std::memory_order_release);
  visible_characters::OnGameTick();
  cutscene_state::OnGameTick();
  outline_fade::OnGameTick();
  character_movement::OnGameTick();
  turbo_battle::OnGameTick();
  raw_mouse::OnGameTick();
  const auto start = std::chrono::steady_clock::now();
#ifdef FATE_EXTRA_TRACY
  update_stats::state.last_actor = nullptr;
  update_stats::state.last_actor_index = -1;
  if (TracyIsConnected) {
    const std::string tick_text = std::to_string(
        state.tick_count.load(std::memory_order_relaxed) + 1u);
    ZoneScopedN("Game tick");
    ZoneText(tick_text.data(), tick_text.size());
    state.tick(engine_loop);
  } else {
    state.tick(engine_loop);
  }
  camera_stats::OnGameTick();
  animation_values::OnGameTick();
  if (TracyIsConnected && game_objects::state.count_address != nullptr) {
    int32_t object_count = 0;
    std::memcpy(&object_count, game_objects::state.count_address, sizeof(object_count));
    TracyPlot("Game objects", static_cast<int64_t>(object_count));
  }
#else
  state.tick(engine_loop);
#endif
  texture_loading::OnGameTick();
  engine_settings::OnGameTick();
  lod_distance::OnGameTick();
  view_distance::OnGameTick();
  chromatic_aberration::OnGameTick();
  film_grain::OnGameTick();
  ++state.tick_count;
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  if (!early_menus::OnGameTick(elapsed_ms)) {
    early_files::OnGameTick(elapsed_ms);
  }
#ifdef FATE_EXTRA_TRACY
  update_stats::OnGameTick();
  cleanup_stats::OnGameTick();
  event_script_stats::OnGameTick();
  event_scripts::OnGameTick();
  smooth_cutscenes::OnGameTick();
#endif
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;
  if (!early_files::state.installed && !early_menus::state.installed && !texture_loading::state.installed
      && !engine_settings::state.installed && !lod_distance::state.installed
      && !view_distance::state.installed && !custom_fov::state.installed
      && !chromatic_aberration::state.installed && !film_grain::state.installed
      && !visible_characters::state.installed && !outline_fade::state.installed
      && !character_movement::state.installed && !raw_mouse::state.installed
      && !turbo_battle::state.installed
#ifdef FATE_EXTRA_TRACY
      && !smooth_cutscenes::state.installed
#endif
  ) {
    static bool warned = false;
    if (!warned) {
      warned = true;
      renodx::utils::log::w(
          "fate-extra game_tick: no game-thread feature is installed; game tick hook is not installed, "
          "so game-thread features do nothing.");
    }
    return;
  }

  if (!state.scanned) {
    state.scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra game_tick: main module .text section is unavailable; game tick hook is not "
          "installed, so game-thread features do nothing.");
      return;
    }
    const uint8_t* const tick =
        pattern_scan::FindUniquePattern(text.begin, text.size, ENGINE_TICK_PATTERN);
    if (tick == nullptr) {
      renodx::utils::log::w(
          "fate-extra game_tick: engine tick pattern not found; game tick hook is not installed, "
          "so game-thread features do nothing.");
      return;
    }
    state.tick = reinterpret_cast<EngineTick>(const_cast<uint8_t*>(tick));
  }

  if (state.tick == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.tick, &HookEngineTick),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.tick = nullptr;
    state.device = nullptr;
    renodx::utils::log::e(
        "fate-extra game_tick: hook installation failed; game tick hook is not installed, "
        "so game-thread features do nothing: ",
        error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.tick != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.tick, &HookEngineTick),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra game_tick: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::game_tick
