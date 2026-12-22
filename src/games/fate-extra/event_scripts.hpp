#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./cutscene_state.hpp"
#include "./game_objects.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::event_scripts {

using ReceiveTick = void(__fastcall*)(uint8_t* component, float seconds);

struct State {
  ReceiveTick receive_tick = nullptr;
  uint64_t interact_name = 0u;
  uint64_t look_at_name = 0u;
  reshade::api::device* device = nullptr;
  bool installed = false;
#ifdef FATE_EXTRA_TRACY
  uint64_t tick = 0u;
  int64_t skipped = 0;
  int64_t ran = 0;
  bool showing = false;
#endif
};
inline State state;

inline constexpr std::array<int, 53> TICK_COMPONENT_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x41, 0x10, 0x48, 0x8B, 0xD9, 0x8B, 0x90, 0xCC,
    0x00, 0x00, 0x00, 0x8B, 0xC2, 0xC1, 0xE8, 0x12, 0xA8, 0x01, 0x75, 0x08, 0xC1, 0xEA, 0x07, 0xF6,
    0xC2, 0x01, 0x75, 0x4C, 0xE8, -1, -1, -1, -1, 0x83, 0x3D, -1, -1, -1, -1, 0x00, 0x74, 0x3E, 0x48,
    0x8B, 0xCB,
};

inline void __fastcall HookReceiveTick(uint8_t* component, float seconds) {
#ifdef FATE_EXTRA_TRACY
  bool watched = false;
#endif
  if (options::slow_event_scripts != 0.f && cutscene_state::state.active
      && game_objects::IsGameThread() && component != nullptr) {
    if (state.interact_name == 0u) {
      state.interact_name = game_objects::MakeName(L"BP_EventInteractComponent_C");
    }
    if (state.look_at_name == 0u) {
      state.look_at_name = game_objects::MakeName(L"BP_EventLookAtComponent_C");
    }
    uint8_t* object_class = nullptr;
    std::memcpy(&object_class, component + 0x10, sizeof(object_class));
    uint64_t class_name = 0u;
    if (object_class != nullptr) {
      std::memcpy(&class_name, object_class + 0x18, sizeof(class_name));
    }
    if (class_name != 0u
        && (class_name == state.interact_name || class_name == state.look_at_name)) {
#ifdef FATE_EXTRA_TRACY
      watched = true;
#endif
      int32_t index = 0;
      std::memcpy(&index, component + 0x0C, sizeof(index));
      const uint64_t position =
          cutscene_state::state.tick + static_cast<uint64_t>(static_cast<uint32_t>(index));
      if ((position & 7u) != 0u) {
#ifdef FATE_EXTRA_TRACY
        if (TracyIsConnected) ++state.skipped;
#endif
        return;
      }
    }
  }
#ifdef FATE_EXTRA_TRACY
  if (watched && TracyIsConnected) ++state.ran;
#endif
  state.receive_tick(component, seconds);
}

#ifdef FATE_EXTRA_TRACY
inline void OnGameTick() {
  ++state.tick;
  if (!TracyIsConnected) return;
  if (!cutscene_state::state.active) {
    if (!state.showing) return;
    state.showing = false;
    state.skipped = 0;
    state.ran = 0;
    TracyPlot("Event scripts skipped", static_cast<int64_t>(0));
    TracyPlot("Event scripts run", static_cast<int64_t>(0));
    return;
  }
  state.showing = true;
  if ((state.tick % 60u) != 0u) return;
  TracyPlot("Event scripts skipped", state.skipped);
  TracyPlot("Event scripts run", state.ran);
  state.skipped = 0;
  state.ran = 0;
}
#endif

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra event_scripts: main module .text section is unavailable; "
          "Slow Event Scripts In Cutscenes unavailable.");
      return;
    }
    const uint8_t* const tick_component =
        pattern_scan::FindUniquePattern(text.begin, text.size, TICK_COMPONENT_PATTERN);
    if (tick_component == nullptr) {
      renodx::utils::log::w(
          "fate-extra event_scripts: tick component pattern not found; "
          "Slow Event Scripts In Cutscenes unavailable.");
      return;
    }
    const std::size_t match_offset = static_cast<std::size_t>(tick_component - text.begin);
    if (match_offset + 0x29u > text.size || tick_component[0x24] != 0xE8) {
      renodx::utils::log::w(
          "fate-extra event_scripts: tick component call does not match; "
          "Slow Event Scripts In Cutscenes unavailable.");
      return;
    }
    int32_t displacement = 0;
    std::memcpy(&displacement, tick_component + 0x25, sizeof(displacement));
    const intptr_t target_offset = static_cast<intptr_t>(match_offset + 0x29u) + displacement;
    if (target_offset < 0 || static_cast<std::size_t>(target_offset) > text.size
        || text.size - static_cast<std::size_t>(target_offset) < 0x33u) {
      renodx::utils::log::w(
          "fate-extra event_scripts: receive tick target is outside .text; "
          "Slow Event Scripts In Cutscenes unavailable.");
      return;
    }
    const uint8_t* const receive_tick = text.begin + target_offset;
    constexpr std::array<uint8_t, 13> THUNK_HEAD = {
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x15};
    constexpr std::array<uint8_t, 6> PROCESS_EVENT_CALL = {
        0xFF, 0x93, 0x20, 0x02, 0x00, 0x00};
    if (std::memcmp(receive_tick, THUNK_HEAD.data(), THUNK_HEAD.size()) != 0
        || std::memcmp(receive_tick + 0x2D, PROCESS_EVENT_CALL.data(), PROCESS_EVENT_CALL.size()) != 0) {
      renodx::utils::log::w(
          "fate-extra event_scripts: receive tick target checks do not match; "
          "Slow Event Scripts In Cutscenes unavailable.");
      return;
    }
    state.receive_tick = reinterpret_cast<ReceiveTick>(const_cast<uint8_t*>(receive_tick));
  }

  if (state.receive_tick == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.receive_tick, &HookReceiveTick),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.receive_tick = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra event_scripts: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.receive_tick != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.receive_tick, &HookReceiveTick),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra event_scripts: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
#ifdef FATE_EXTRA_TRACY
  state.skipped = 0;
  state.ran = 0;
  state.showing = false;
#endif
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::event_scripts
