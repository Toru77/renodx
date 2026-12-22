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
#include <format>
#include <string>

#include "./tracy_zones.hpp"
#endif

namespace fate_extra::memory_cleanup {

using RequestCleanup = void(__fastcall*)(uint8_t* engine, bool full);
using ScriptCleanup = void(__fastcall*)();

struct State {
  RequestCleanup request_cleanup = nullptr;
  ScriptCleanup script_cleanup = nullptr;
  const uint8_t* allowed_return = nullptr;
  reshade::api::device* device = nullptr;
  bool from_script = false;
  bool installed = false;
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

inline void __fastcall HookScriptCleanup() {
  const bool previous = state.from_script;
  state.from_script = true;
  state.script_cleanup();
  state.from_script = previous;
}

inline void __fastcall HookRequestCleanup(uint8_t* engine, bool full) {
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
  state.request_cleanup(engine, call_full);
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
          "fate-extra memory_cleanup: main module .text section is unavailable; Spread Memory Cleanup unavailable.");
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
          "fate-extra memory_cleanup: one or more patterns were not found; Spread Memory Cleanup unavailable.");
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
          "fate-extra memory_cleanup: call site checks do not match; Spread Memory Cleanup unavailable.");
      return;
    }

    state.request_cleanup = reinterpret_cast<RequestCleanup>(const_cast<uint8_t*>(request_cleanup));
    state.script_cleanup = reinterpret_cast<ScriptCleanup>(const_cast<uint8_t*>(script_cleanup));
    state.allowed_return = level_call_site + 0x17u;
  }

  if (state.request_cleanup == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.request_cleanup, &HookRequestCleanup),
        renodx::utils::detour::Function(&state.script_cleanup, &HookScriptCleanup),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.request_cleanup = nullptr;
    state.script_cleanup = nullptr;
    state.allowed_return = nullptr;
    state.from_script = false;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra memory_cleanup: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.request_cleanup != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.request_cleanup, &HookRequestCleanup),
          renodx::utils::detour::Function(&state.script_cleanup, &HookScriptCleanup),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra memory_cleanup: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.from_script = false;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::memory_cleanup
