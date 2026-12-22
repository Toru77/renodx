#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <exception>

#ifdef FATE_EXTRA_TRACY
#include <chrono>
#include <format>
#include <string>
#endif

#include <include/reshade.hpp>
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::cutscene_state {

using CutscenePlay = void(__fastcall*)(uint8_t* wrapper);
using CutsceneStop = void(__fastcall*)(uint8_t* wrapper);

struct State {
  CutscenePlay cutscene_play = nullptr;
  CutsceneStop cutscene_stop = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool playing = false;
  bool active = false;
  uint64_t tick = 0u;
  uint8_t* playing_wrapper = nullptr;
  int32_t playing_index = 0;
  int32_t playing_serial = 0;
#ifdef FATE_EXTRA_TRACY
  std::chrono::steady_clock::time_point started{};
#endif
};
inline State state;

inline constexpr std::array<int, 65> CUTSCENE_PLAY_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x48, 0x8B, 0xD1, 0x48, 0x8B, 0x0D, -1,
    -1, -1, -1, 0x41, 0xB8, 0x02, 0x00, 0x00, 0x00, 0xE8, -1, -1, -1, -1, 0x48, 0x85,
    0xC0, 0x74, 0x22, 0x48, 0x8B, 0xC8, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x4B, 0x30, 0x48,
    0x8D, 0x54, 0x24, 0x38, 0x48, 0x89, 0x4C, 0x24, 0x38, 0x48, 0x8D, 0x88, 0x80, 0x00, 0x00, 0x00,
    0xE8,
};

inline constexpr std::array<int, 65> CUTSCENE_STOP_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x48, 0x8B, 0xD1, 0x48, 0x8B, 0x0D, -1,
    -1, -1, -1, 0x41, 0xB8, 0x02, 0x00, 0x00, 0x00, 0xE8, -1, -1, -1, -1, 0x48, 0x85,
    0xC0, 0x74, 0x22, 0x48, 0x8B, 0xC8, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x4B, 0x30, 0x48,
    0x8D, 0x54, 0x24, 0x38, 0x48, 0x89, 0x4C, 0x24, 0x38, 0x48, 0x8D, 0x88, 0x90, 0x00, 0x00, 0x00,
    0xE8,
};

inline void __fastcall HookCutscenePlay(uint8_t* wrapper) {
  state.cutscene_play(wrapper);
  if (!game_objects::IsGameThread()) return;

  int32_t index = 0;
  int32_t serial = 0;
  if (wrapper != nullptr) {
    std::memcpy(&index, wrapper + 0x0C, sizeof(index));
    const uint8_t* const item = game_objects::GetItemByIndex(index);
    if (item != nullptr) {
      std::memcpy(&serial, item + 0x10, sizeof(serial));
    }
  }
  state.playing_wrapper = wrapper;
  state.playing_index = index;
  state.playing_serial = serial;
  state.playing = true;
#ifdef FATE_EXTRA_TRACY
  state.started = std::chrono::steady_clock::now();
  if (TracyIsConnected) {
    TracyMessage("Cutscene started", sizeof("Cutscene started") - 1);
  }
#endif
}

inline void __fastcall HookCutsceneStop(uint8_t* wrapper) {
  state.cutscene_stop(wrapper);
  if (!game_objects::IsGameThread()) return;
  if (!state.playing || wrapper != state.playing_wrapper) return;

  state.playing = false;
#ifdef FATE_EXTRA_TRACY
  const double seconds = std::chrono::duration<double>(
      std::chrono::steady_clock::now() - state.started).count();
  if (TracyIsConnected) {
    const std::string message = std::format("Cutscene ended | {:.2f} s", seconds);
    TracyMessage(message.data(), message.size());
  }
#endif
}

inline void OnGameTick() {
  ++state.tick;
  if (state.playing
      && !game_objects::IsAlive(state.playing_wrapper, state.playing_index, state.playing_serial)) {
    state.playing = false;
  }
  state.active = state.playing;
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    TracyPlot("Cutscene playing", static_cast<int64_t>(state.active ? 1 : 0));
  }
#endif
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  if (!game_objects::Initialize()) {
    renodx::utils::log::w(
        "fate-extra cutscene_state: game objects unavailable; "
        "Hold Memory Cleanup In Cutscenes and Slow Event Scripts In Cutscenes unavailable.");
    return;
  }
  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra cutscene_state: main module .text section is unavailable; "
          "Hold Memory Cleanup In Cutscenes and Slow Event Scripts In Cutscenes unavailable.");
      return;
    }
    const uint8_t* const cutscene_play =
        pattern_scan::FindUniquePattern(text.begin, text.size, CUTSCENE_PLAY_PATTERN);
    const uint8_t* const cutscene_stop =
        pattern_scan::FindUniquePattern(text.begin, text.size, CUTSCENE_STOP_PATTERN);
    if (cutscene_play == nullptr || cutscene_stop == nullptr) {
      renodx::utils::log::w(
          "fate-extra cutscene_state: cutscene play or stop pattern was not found; "
          "Hold Memory Cleanup In Cutscenes and Slow Event Scripts In Cutscenes unavailable.");
      return;
    }
    state.cutscene_play = reinterpret_cast<CutscenePlay>(const_cast<uint8_t*>(cutscene_play));
    state.cutscene_stop = reinterpret_cast<CutsceneStop>(const_cast<uint8_t*>(cutscene_stop));
  }

  if (state.cutscene_play == nullptr || state.cutscene_stop == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.cutscene_play, &HookCutscenePlay),
        renodx::utils::detour::Function(&state.cutscene_stop, &HookCutsceneStop),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.cutscene_play = nullptr;
    state.cutscene_stop = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra cutscene_state: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.cutscene_play != nullptr && state.cutscene_stop != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.cutscene_play, &HookCutscenePlay),
          renodx::utils::detour::Function(&state.cutscene_stop, &HookCutsceneStop),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra cutscene_state: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.playing = false;
  state.active = false;
  state.playing_wrapper = nullptr;
  state.playing_index = 0;
  state.playing_serial = 0;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::cutscene_state
