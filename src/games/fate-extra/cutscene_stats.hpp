#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <string>
#include <vector>

#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::cutscene_stats {

using CutscenePlay = void(__fastcall*)(uint8_t* wrapper);
using CutsceneStop = void(__fastcall*)(uint8_t* wrapper);

struct State {
  CutscenePlay cutscene_play = nullptr;
  CutsceneStop cutscene_stop = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool playing = false;
  std::chrono::steady_clock::time_point started{};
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
  if (!game_objects::IsGameThread()) {
    state.cutscene_play(wrapper);
    return;
  }
  state.cutscene_play(wrapper);
  state.playing = true;
  state.started = std::chrono::steady_clock::now();
  if (TracyIsConnected) {
    TracyMessage("Cutscene started", sizeof("Cutscene started") - 1);
  }
}

inline void __fastcall HookCutsceneStop(uint8_t* wrapper) {
  if (!game_objects::IsGameThread()) {
    state.cutscene_stop(wrapper);
    return;
  }
  state.cutscene_stop(wrapper);
  const double seconds = std::chrono::duration<double>(
      std::chrono::steady_clock::now() - state.started).count();
  state.playing = false;
  if (TracyIsConnected) {
    const std::string message = std::format("Cutscene ended | {:.2f} s", seconds);
    TracyMessage(message.data(), message.size());
  }
}

inline void OnGameTick() {
  if (TracyIsConnected) {
    TracyPlot("Cutscene playing", static_cast<int64_t>(state.playing ? 1 : 0));
  }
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
          "fate-extra cutscene_stats: main module .text section is unavailable; cutscene stats unavailable.");
      return;
    }
    const uint8_t* const cutscene_play =
        pattern_scan::FindUniquePattern(text.begin, text.size, CUTSCENE_PLAY_PATTERN);
    if (cutscene_play == nullptr) {
      renodx::utils::log::w(
          "fate-extra cutscene_stats: cutscene play pattern not found; Cutscene started unavailable.");
    } else {
      state.cutscene_play = reinterpret_cast<CutscenePlay>(const_cast<uint8_t*>(cutscene_play));
    }
    const uint8_t* const cutscene_stop =
        pattern_scan::FindUniquePattern(text.begin, text.size, CUTSCENE_STOP_PATTERN);
    if (cutscene_stop == nullptr) {
      renodx::utils::log::w(
          "fate-extra cutscene_stats: cutscene stop pattern not found; Cutscene ended unavailable.");
    } else {
      state.cutscene_stop = reinterpret_cast<CutsceneStop>(const_cast<uint8_t*>(cutscene_stop));
    }
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.cutscene_play != nullptr) {
    hooks.emplace_back(&state.cutscene_play, &HookCutscenePlay);
  }
  if (state.cutscene_stop != nullptr) {
    hooks.emplace_back(&state.cutscene_stop, &HookCutsceneStop);
  }
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.cutscene_play = nullptr;
    state.cutscene_stop = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra cutscene_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    if (state.cutscene_play != nullptr) {
      hooks.emplace_back(&state.cutscene_play, &HookCutscenePlay);
    }
    if (state.cutscene_stop != nullptr) {
      hooks.emplace_back(&state.cutscene_stop, &HookCutsceneStop);
    }
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra cutscene_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::cutscene_stats

#endif
