#pragma once

#include <Windows.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <intrin.h>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./cutscene_state.hpp"
#include "./game_objects.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>

#include "./tracy_zones.hpp"
#endif

namespace fate_extra::memory_cleanup {

using RequestCleanup = void(__fastcall*)(uint8_t* engine, bool full);
using ScriptCleanup = void(__fastcall*)();
using ConditionalCleanup = void(__fastcall*)(uint8_t* engine);
using GetCleanupInterval = float(__fastcall*)(uint8_t* engine);

inline constexpr ULONGLONG HOLD_MIN_FREE_BYTES = 2ull * 1024ull * 1024ull * 1024ull;
inline constexpr std::chrono::seconds HOLD_MAX_DURATION = std::chrono::seconds(180);

struct State {
  RequestCleanup request_cleanup = nullptr;
  ScriptCleanup script_cleanup = nullptr;
  ConditionalCleanup conditional_cleanup = nullptr;
  GetCleanupInterval get_cleanup_interval = nullptr;
  const uint8_t* allowed_return = nullptr;
  reshade::api::device* device = nullptr;
  bool from_script = false;
  bool installed = false;
  bool hold_available = false;
  bool requested = false;
  bool holding = false;
  bool hold_blocked = false;
  std::chrono::steady_clock::time_point hold_started{};
#ifdef FATE_EXTRA_TRACY
  bool request_waiting = false;
  bool request_from_script = false;
  uintptr_t request_caller = 0;
#endif
};
inline State state;

inline constexpr std::array<int, 58> REQUEST_CLEANUP_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB6, 0xFA, 0x48, 0x8B, 0xD9, 0xE8,
    -1, -1, -1, -1, 0x80, 0xBB, 0x4C, 0x0A, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x58, 0x05, -1, -1, -1, -1, 0xF3,
    0x0F, 0x11, 0x83, 0x48, 0x0A, 0x00, 0x00, 0x75, 0x17, 0x40, 0x84, 0xFF, 0x75, 0x12, 0x40, 0x88, 0xBB,
    0x4C, 0x0A, 0x00, 0x00,
};

inline constexpr std::array<int, 16> SCRIPT_CLEANUP_PATTERN = {
    0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0xB2, 0x01, 0xE9, -1, -1, -1, -1, 0xCC, 0xCC,
};

inline constexpr std::array<int, 23> LEVEL_CALL_SITE_PATTERN = {
    0x44, 0x3B, 0x25, -1, -1, -1, -1, 0x7D, 0x0E, 0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0xB2, 0x01, 0xE8,
    -1, -1, -1, -1,
};

inline constexpr std::array<int, 49> CONDITIONAL_CLEANUP_PATTERN = {
    0x40, 0x53, 0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x81, 0x40, 0x0A, 0x00, 0x00, 0x48,
    0x8B, 0xD9, 0x48, 0x39, 0x05, -1, -1, -1, -1, 0x0F, 0x84, -1, -1, -1, -1, 0x80, 0xB9, 0x4C, 0x0A, 0x00,
    0x00, 0x00, 0x48, 0x89, 0xBC, 0x24, 0xF0, 0x00, 0x00, 0x00, 0x74, 0x63,
};

inline constexpr std::array<int, 71> CLEANUP_TIMER_PATTERN = {
    0xF3, 0x0F, 0x10, 0x83, 0x48, 0x0A, 0x00, 0x00, 0x48, 0x8B, 0xCB, 0x0F, 0x5A, 0xC0, 0x0F, 0x29, 0xB4,
    0x24, 0xC0, 0x00, 0x00, 0x00, 0xF2, 0x0F, 0x58, 0x05, -1, -1, -1, -1, 0x66, 0x0F, 0x5A, 0xC0, 0xF3, 0x0F,
    0x11, 0x83, 0x48, 0x0A, 0x00, 0x00, 0xE8, -1, -1, -1, -1, 0x0F, 0x28, 0xF0, 0x40, 0x38, 0xBB, 0x4D, 0x0A,
    0x00, 0x00, 0x74, 0x0C, 0x40, 0x88, 0xBB, 0x4D, 0x0A, 0x00, 0x00, 0xE9, -1, -1, -1, -1,
};

inline void __fastcall HookScriptCleanup() {
  if (!game_objects::IsGameThread()) {
    state.script_cleanup();
    return;
  }
  const bool previous = state.from_script;
  state.from_script = true;
  state.script_cleanup();
  state.from_script = previous;
}

inline void __fastcall HookRequestCleanup(uint8_t* engine, bool full) {
  if (!game_objects::IsGameThread()) {
    state.request_cleanup(engine, full);
    return;
  }
  bool call_full = full;
  if (full) {
    if (options::spread_memory_cleanup != 0.f
        && (state.from_script
            || reinterpret_cast<const uint8_t*>(_ReturnAddress()) == state.allowed_return)) {
      call_full = false;
    }
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      if (call_full) {
        TracyMessage("Full memory cleanup requested", sizeof("Full memory cleanup requested") - 1);
      } else {
        TracyMessage("Memory cleanup spread", sizeof("Memory cleanup spread") - 1);
      }
    }
#endif
  }
#ifdef FATE_EXTRA_TRACY
  state.request_waiting = true;
  state.request_from_script = state.from_script;
  state.request_caller = reinterpret_cast<uintptr_t>(_ReturnAddress())
                         - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  if (TracyIsConnected) {
    const std::string message = std::format(
        "Memory cleanup asked | full {} -> {} | from {}",
        full ? 1 : 0, call_full ? 1 : 0,
        state.request_from_script ? std::string("script")
                                  : std::format("0x{:x}", state.request_caller));
    TracyMessage(message.data(), message.size());
  }
#endif
  state.requested = true;
  state.request_cleanup(engine, call_full);
}

inline void __fastcall HookConditionalCleanup(uint8_t* engine) {
  if (!game_objects::IsGameThread()) {
    state.conditional_cleanup(engine);
    return;
  }

  float elapsed_before = 0.f;
  std::memcpy(&elapsed_before, engine + 0xA48, sizeof(elapsed_before));
  const uint8_t full_flag = engine[0xA4C];
  const bool active = cutscene_state::state.active;
  if (!active) {
    state.hold_blocked = false;
  }

  const auto now = std::chrono::steady_clock::now();
  const bool was_holding = state.holding;
  const bool option_on = options::hold_memory_cleanup != 0.f;
  const bool time_expired =
      was_holding && (now - state.hold_started) >= HOLD_MAX_DURATION;
  if (time_expired && active) {
    state.hold_blocked = true;
  }

  const bool eligible_base =
      active && option_on && !state.requested && full_flag == 0u && !time_expired;
  bool memory_checked = false;
  bool memory_ok = false;
  if (eligible_base && !state.hold_blocked) {
    const float interval =
        state.get_cleanup_interval != nullptr ? state.get_cleanup_interval(engine) : 0.f;
    const bool due = (elapsed_before + 1.f) > interval;
    if (interval > 0.f && due) {
      memory_checked = true;
      MEMORYSTATUSEX memory_status = {.dwLength = sizeof(memory_status)};
      memory_ok = GlobalMemoryStatusEx(&memory_status) != FALSE
                  && memory_status.ullAvailPhys >= HOLD_MIN_FREE_BYTES
                  && memory_status.ullAvailPageFile >= HOLD_MIN_FREE_BYTES;
      if (!memory_ok) {
        state.hold_blocked = true;
      }
    }
  }

  bool hold = false;
  const char* end_reason = nullptr;
  if (was_holding) {
    if (!active) {
      end_reason = "scene end";
    } else if (!option_on) {
      end_reason = "option";
    } else if (state.requested || full_flag != 0u) {
      end_reason = "request";
    } else if (time_expired) {
      end_reason = "time";
    } else if (memory_ok) {
      hold = true;
    } else if (memory_checked) {
      end_reason = "memory";
    } else {
      end_reason = "time";
      state.hold_blocked = true;
    }
  } else if (eligible_base && !state.hold_blocked && memory_ok) {
    hold = true;
  }

  if (hold) {
    engine[0xA4D] = 1u;
  }
  state.conditional_cleanup(engine);
  float elapsed_after = 0.f;
  std::memcpy(&elapsed_after, engine + 0xA48, sizeof(elapsed_after));
  if (elapsed_after < elapsed_before) {
    state.requested = false;
  }

  if (hold) {
    if (!state.holding) {
      state.holding = true;
      state.hold_started = now;
#ifdef FATE_EXTRA_TRACY
      if (TracyIsConnected) {
        TracyMessage("Memory cleanup held", sizeof("Memory cleanup held") - 1);
        TracyPlot("Memory cleanup held", static_cast<int64_t>(1));
      }
#endif
    }
  } else if (state.holding) {
    const double seconds = std::chrono::duration<double>(now - state.hold_started).count();
    state.holding = false;
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      const std::string message = std::format(
          "Memory cleanup hold ended | {} | {:.1f} s",
          end_reason != nullptr ? end_reason : "time", seconds);
      TracyMessage(message.data(), message.size());
      TracyPlot("Memory cleanup held", static_cast<int64_t>(0));
    }
#endif
  }
}

inline std::vector<renodx::utils::detour::Function> MakeHooks() {
  std::vector<renodx::utils::detour::Function> hooks;
  if (state.request_cleanup != nullptr) {
    hooks.emplace_back(&state.request_cleanup, &HookRequestCleanup);
  }
  if (state.script_cleanup != nullptr) {
    hooks.emplace_back(&state.script_cleanup, &HookScriptCleanup);
  }
  if (state.conditional_cleanup != nullptr) {
    hooks.emplace_back(&state.conditional_cleanup, &HookConditionalCleanup);
  }
  return hooks;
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
          "fate-extra memory_cleanup: main module .text section is unavailable; "
          "Spread Memory Cleanup and Hold Memory Cleanup In Cutscenes unavailable.");
      return;
    }
    const uint8_t* const request_cleanup =
        pattern_scan::FindUniquePattern(text.begin, text.size, REQUEST_CLEANUP_PATTERN);
    const uint8_t* const script_cleanup =
        pattern_scan::FindUniquePattern(text.begin, text.size, SCRIPT_CLEANUP_PATTERN);
    const uint8_t* const level_call_site =
        pattern_scan::FindUniquePattern(text.begin, text.size, LEVEL_CALL_SITE_PATTERN);
    if (request_cleanup == nullptr || script_cleanup == nullptr || level_call_site == nullptr) {
      renodx::utils::log::w(
          "fate-extra memory_cleanup: one or more patterns were not found; "
          "Spread Memory Cleanup and Hold Memory Cleanup In Cutscenes unavailable.");
      return;
    }

    const auto call_target = [&](const uint8_t* match, std::size_t instruction_offset) -> const uint8_t* {
      const std::size_t match_offset = static_cast<std::size_t>(match - text.begin);
      if (match_offset + instruction_offset + 5u > text.size) return nullptr;
      int32_t displacement = 0;
      std::memcpy(&displacement, match + instruction_offset + 1u, sizeof(displacement));
      const intptr_t target_offset =
          static_cast<intptr_t>(match_offset + instruction_offset + 5u) + displacement;
      if (target_offset < 0 || static_cast<std::size_t>(target_offset) >= text.size) return nullptr;
      return text.begin + target_offset;
    };
    if (call_target(script_cleanup, 0x09u) != request_cleanup
        || call_target(level_call_site, 0x12u) != request_cleanup) {
      renodx::utils::log::w(
          "fate-extra memory_cleanup: call site checks do not match; "
          "Spread Memory Cleanup and Hold Memory Cleanup In Cutscenes unavailable.");
      return;
    }

    const uint8_t* const conditional_cleanup =
        pattern_scan::FindUniquePattern(text.begin, text.size, CONDITIONAL_CLEANUP_PATTERN);
    const uint8_t* const cleanup_timer =
        pattern_scan::FindUniquePattern(text.begin, text.size, CLEANUP_TIMER_PATTERN);
    const uint8_t* const get_cleanup_interval =
        cleanup_timer != nullptr ? call_target(cleanup_timer, 0x2Au) : nullptr;
    if (conditional_cleanup == nullptr || cleanup_timer == nullptr
        || static_cast<std::size_t>(cleanup_timer - text.begin)
               != static_cast<std::size_t>(conditional_cleanup - text.begin) + 0xF2u
        || get_cleanup_interval == nullptr) {
      renodx::utils::log::w(
          "fate-extra memory_cleanup: conditional cleanup pattern check failed; "
          "Hold Memory Cleanup In Cutscenes unavailable.");
      state.hold_available = false;
    } else {
      state.conditional_cleanup = reinterpret_cast<ConditionalCleanup>(const_cast<uint8_t*>(conditional_cleanup));
      state.get_cleanup_interval = reinterpret_cast<GetCleanupInterval>(const_cast<uint8_t*>(get_cleanup_interval));
      state.hold_available = true;
    }

    state.request_cleanup = reinterpret_cast<RequestCleanup>(const_cast<uint8_t*>(request_cleanup));
    state.script_cleanup = reinterpret_cast<ScriptCleanup>(const_cast<uint8_t*>(script_cleanup));
    state.allowed_return = level_call_site + 0x17u;
  }

  if (state.request_cleanup == nullptr) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(MakeHooks());
    state.installed = true;
  } catch (const std::exception& error) {
    state.request_cleanup = nullptr;
    state.script_cleanup = nullptr;
    state.conditional_cleanup = nullptr;
    state.get_cleanup_interval = nullptr;
    state.allowed_return = nullptr;
    state.from_script = false;
    state.hold_available = false;
    state.holding = false;
    state.hold_blocked = false;
    state.requested = false;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra memory_cleanup: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    const auto hooks = MakeHooks();
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra memory_cleanup: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.from_script = false;
  state.holding = false;
  state.hold_blocked = false;
  state.requested = false;
  state.hold_started = {};
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::memory_cleanup
