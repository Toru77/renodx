#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>
#include <psapi.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>
#include <vector>

#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./memory_cleanup.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::cleanup_stats {

using TryCollect = bool(__fastcall*)(uint32_t keep_flags, bool full);
using Collect = void(__fastcall*)(uint32_t keep_flags, bool full);
using Mark = void(__fastcall*)(void* self, uint32_t keep_flags, bool single_thread, bool with_clusters);
using FindRemoved = void(__fastcall*)(void* clusters, bool full);
using Unhash = bool(__fastcall*)(bool use_time_limit, float seconds);
using PurgeStep = void(__fastcall*)(bool use_time_limit, float seconds);
using GiveBack = void(__fastcall*)(bool full);

struct State {
  TryCollect try_collect = nullptr;
  Collect collect = nullptr;
  Mark mark = nullptr;
  FindRemoved find_removed = nullptr;
  Unhash unhash = nullptr;
  PurgeStep purge_step = nullptr;
  GiveBack give_back = nullptr;
  const uint8_t* purge_pending = nullptr;
  const uint8_t* purge_running = nullptr;
  const uint8_t* removed_count = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  uint64_t tick = 0;
  uint64_t postponed = 0;
  bool has_last_cleanup = false;
  std::chrono::steady_clock::time_point last_cleanup_time{};
  std::chrono::steady_clock::time_point cleanup_start{};
  bool mark_started = false;
  double before_mark_ms = 0.0;
  double mark_ms = 0.0;
  double find_ms = 0.0;
  double unhash_ms = 0.0;
  double purge_ms = 0.0;
  double give_back_ms = 0.0;
  int32_t removed_objects = 0;
  uint64_t purge_steps = 0;
  uint64_t purge_start_tick = 0;
  bool purge_started = false;
  double purge_total_ms = 0.0;
  double purge_longest_ms = 0.0;
};
inline State state;

inline constexpr std::array<int, 40> TRY_COLLECT_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x55, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x20,
    0x48, 0x8B, 0x35, -1, -1, -1, -1, 0x44, 0x8B, 0xF1, 0x0F, 0xB6, 0xEA, 0x40, 0x32, 0xFF,
    0x48, 0x8D, 0x5E, 0x10, 0x48, 0x8B, 0xCB, 0xFF,
};

inline constexpr std::array<int, 39> COLLECT_PATTERN = {
    0x48, 0x8B, 0xC4, 0x57, 0x41, 0x56, 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00, 0x80, 0x3D, -1,
    -1, -1, -1, 0x00, 0x0F, 0xB6, 0xFA, 0x44, 0x8B, 0xF1, 0x0F, 0x85, -1, -1, -1, -1,
    0x48, 0x89, 0x58, 0x08, 0x48, 0x8D, 0x15,
};

inline constexpr std::array<int, 40> MARK_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x57,
    0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0x05, -1,
    -1, -1, -1, 0x44, 0x8B, 0xEA, 0x45, 0x0F,
};

inline constexpr std::array<int, 40> FIND_REMOVED_PATTERN = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x88, 0x50, 0x10, 0x48, 0x89, 0x48, 0x08, 0x55, 0x56,
    0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x45, 0x33, 0xE4,
    0x33, 0xED, 0x4C, 0x89, 0x60, 0x18, 0x44, 0x0F,
};

inline constexpr std::array<int, 40> UNHASH_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x0F,
    0xB6, 0x35, -1, -1, -1, -1, 0x0F, 0xB6, 0xF9, 0x0F, 0x29, 0x74, 0x24, 0x30, 0x48, 0x8D,
    0x0D, -1, -1, -1, -1, 0x0F, 0x29, 0x7C,
};

inline constexpr std::array<int, 40> PURGE_STEP_PATTERN = {
    0x40, 0x56, 0x48, 0x83, 0xEC, 0x40, 0x0F, 0xB6, 0xF1, 0x0F, 0x29, 0x74, 0x24, 0x30, 0x48, 0x8D,
    0x0D, -1, -1, -1, -1, 0x0F, 0x28, 0xF1, 0xE8, -1, -1, -1, -1, 0x80, 0x3D, -1,
    -1, -1, -1, 0x00, 0x74, 0x1A, 0x48, 0x8D,
};

inline constexpr std::array<int, 33> GIVE_BACK_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x83, 0x3D, -1, -1, -1, -1, 0x00, 0x0F, 0xB6,
    0xD9, 0x75, 0x05, 0xE8, -1, -1, -1, -1, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0xC8,
    0xE8,
};

struct MemoryUsage {
  int64_t used = 0;
  int64_t reserved = 0;
  int64_t free = 0;
};

inline MemoryUsage ReadMemoryUsage() {
  MemoryUsage memory;
  MEMORYSTATUSEX status = {.dwLength = sizeof(status)};
  if (GlobalMemoryStatusEx(&status)) {
    memory.free = static_cast<int64_t>(status.ullAvailPhys >> 20u);
  }
  PROCESS_MEMORY_COUNTERS_EX counters = {.cb = sizeof(counters)};
  if (K32GetProcessMemoryInfo(
          GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
    memory.used = static_cast<int64_t>(counters.WorkingSetSize >> 20u);
    memory.reserved = static_cast<int64_t>(counters.PrivateUsage >> 20u);
  }
  return memory;
}

inline double ElapsedMs(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

inline void OnGameTick() {
  ++state.tick;
  if (!TracyIsConnected) return;
  if (state.tick % 30u != 0u) return;
  const MemoryUsage memory = ReadMemoryUsage();
  TracyPlot("Memory used MB", memory.used);
  TracyPlot("Memory reserved MB", memory.reserved);
  TracyPlot("Memory free MB", memory.free);
}

inline bool __fastcall HookTryCollect(uint32_t keep_flags, bool full) {
  if (!game_objects::IsGameThread()) return state.try_collect(keep_flags, full);
  const bool result = state.try_collect(keep_flags, full);
  if (!result) {
    ++state.postponed;
  }
  return result;
}

inline void __fastcall HookCollect(uint32_t keep_flags, bool full) {
  if (!game_objects::IsGameThread()) {
    state.collect(keep_flags, full);
    return;
  }
  const bool requested = memory_cleanup::state.request_waiting;
  const bool from_script = memory_cleanup::state.request_from_script;
  const uintptr_t caller = memory_cleanup::state.request_caller;
  const uint64_t postponed = state.postponed;
  const auto now = std::chrono::steady_clock::now();
  const bool has_last = state.has_last_cleanup;
  const double since_last = has_last
                                ? std::chrono::duration<double>(now - state.last_cleanup_time).count()
                                : 0.0;
  memory_cleanup::state.request_waiting = false;
  state.postponed = 0;
  state.last_cleanup_time = now;
  state.has_last_cleanup = true;
  if (!TracyIsConnected) {
    state.collect(keep_flags, full);
    return;
  }

  const char* const reason = full ? "full" : (requested ? "requested" : "timer");
  std::string from = "-";
  if (requested) {
    from = from_script ? "script" : std::format("0x{:x}", caller);
  }
  int32_t object_count = 0;
  if (game_objects::state.count_address != nullptr) {
    std::memcpy(&object_count, game_objects::state.count_address, sizeof(object_count));
  }
  const MemoryUsage before = ReadMemoryUsage();
  const std::string start_message = std::format(
      "Memory cleanup start | reason {} | from {} | {} | postponed {} | object table {} | "
      "used {} | reserved {} | free {}",
      reason, from,
      has_last ? std::format("{:.1f} s since last", since_last) : std::string("- s since last"),
      postponed, object_count, before.used, before.reserved, before.free);
  TracyMessage(start_message.data(), start_message.size());

  state.before_mark_ms = 0.0;
  state.mark_ms = 0.0;
  state.find_ms = 0.0;
  state.unhash_ms = 0.0;
  state.purge_ms = 0.0;
  state.give_back_ms = 0.0;
  state.removed_objects = 0;
  state.mark_started = false;
  state.cleanup_start = std::chrono::steady_clock::now();
  const auto start = state.cleanup_start;
  {
    ZoneScopedN("Memory cleanup");
    state.collect(keep_flags, full);
  }
  const double total_ms = ElapsedMs(start);
  const MemoryUsage after = ReadMemoryUsage();
  const double other_ms = total_ms
                          - (state.before_mark_ms + state.mark_ms + state.find_ms
                             + state.unhash_ms + state.purge_ms + state.give_back_ms);
  const std::string done_message = std::format(
      "Memory cleanup done | {:.2f} ms | before mark {:.2f} | mark {:.2f} | find {:.2f} | "
      "unhash {:.2f} | purge {:.2f} | give back {:.2f} | other {:.2f} | removed {} objects | "
      "used {} -> {} | reserved {} -> {} | free {} -> {}",
      total_ms, state.before_mark_ms, state.mark_ms, state.find_ms, state.unhash_ms,
      state.purge_ms, state.give_back_ms, other_ms, state.removed_objects, before.used,
      after.used, before.reserved, after.reserved, before.free, after.free);
  TracyMessage(done_message.data(), done_message.size());
}

inline void __fastcall HookMark(
    void* self, uint32_t keep_flags, bool single_thread, bool with_clusters) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.mark(self, keep_flags, single_thread, with_clusters);
    return;
  }
  if (!state.mark_started) {
    state.before_mark_ms = ElapsedMs(state.cleanup_start);
    state.unhash_ms = 0.0;
    state.purge_ms = 0.0;
    state.mark_started = true;
  }
  ZoneScopedN("Cleanup mark");
  const auto start = std::chrono::steady_clock::now();
  state.mark(self, keep_flags, single_thread, with_clusters);
  state.mark_ms += ElapsedMs(start);
}

inline void __fastcall HookFindRemoved(void* clusters, bool full) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.find_removed(clusters, full);
    return;
  }
  ZoneScopedN("Cleanup find removed");
  const auto start = std::chrono::steady_clock::now();
  state.find_removed(clusters, full);
  state.find_ms += ElapsedMs(start);
  if (state.removed_count != nullptr) {
    int32_t removed = 0;
    std::memcpy(&removed, state.removed_count, sizeof(removed));
    state.removed_objects = removed;
  }
  state.purge_ms = 0.0;
  state.purge_steps = 0;
  state.purge_start_tick = 0;
  state.purge_started = false;
  state.purge_total_ms = 0.0;
  state.purge_longest_ms = 0.0;
}

inline bool __fastcall HookUnhash(bool use_time_limit, float seconds) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    return state.unhash(use_time_limit, seconds);
  }
  ZoneScopedN("Cleanup unhash");
  const auto start = std::chrono::steady_clock::now();
  const bool result = state.unhash(use_time_limit, seconds);
  state.unhash_ms += ElapsedMs(start);
  return result;
}

inline void __fastcall HookPurgeStep(bool use_time_limit, float seconds) {
  if (!game_objects::IsGameThread() || !TracyIsConnected || state.purge_pending == nullptr
      || state.purge_running == nullptr) {
    state.purge_step(use_time_limit, seconds);
    return;
  }
  uint8_t pending = 0u;
  uint8_t running = 0u;
  std::memcpy(&pending, state.purge_pending, sizeof(pending));
  std::memcpy(&running, state.purge_running, sizeof(running));
  if (pending == 0u && running == 0u) {
    state.purge_step(use_time_limit, seconds);
    return;
  }
  ZoneScopedN("Cleanup purge step");
  const double unhash_before = state.unhash_ms;
  const auto start = std::chrono::steady_clock::now();
  state.purge_step(use_time_limit, seconds);
  const double elapsed = ElapsedMs(start);
  state.purge_ms += elapsed - (state.unhash_ms - unhash_before);
  if (!state.purge_started) {
    state.purge_started = true;
    state.purge_start_tick = state.tick;
  }
  ++state.purge_steps;
  state.purge_total_ms += elapsed;
  if (elapsed > state.purge_longest_ms) {
    state.purge_longest_ms = elapsed;
  }
  std::memcpy(&pending, state.purge_pending, sizeof(pending));
  std::memcpy(&running, state.purge_running, sizeof(running));
  if (pending != 0u || running != 0u) return;
  const MemoryUsage memory = ReadMemoryUsage();
  const uint64_t ticks = state.purge_start_tick <= state.tick
                             ? state.tick - state.purge_start_tick + 1u
                             : 1u;
  const std::string message = std::format(
      "Memory cleanup purged | {} objects | {} steps in {} ticks | {:.2f} ms | "
      "longest {:.2f} ms | reserved {} | free {}",
      state.removed_objects, state.purge_steps, ticks, state.purge_total_ms,
      state.purge_longest_ms, memory.reserved, memory.free);
  TracyMessage(message.data(), message.size());
  state.purge_started = false;
}

inline void __fastcall HookGiveBack(bool full) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.give_back(full);
    return;
  }
  ZoneScopedN("Cleanup give back");
  const auto start = std::chrono::steady_clock::now();
  state.give_back(full);
  state.give_back_ms += ElapsedMs(start);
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
          "fate-extra cleanup_stats: main module .text section is unavailable; cleanup stats unavailable.");
      return;
    }
    const uint8_t* const purge_step =
        pattern_scan::FindUniquePattern(text.begin, text.size, PURGE_STEP_PATTERN);
    if (purge_step == nullptr) {
      renodx::utils::log::w(
          "fate-extra cleanup_stats: purge step pattern not found; purge step stats unavailable.");
    } else {
      bool addresses_ok = false;
      const std::size_t match_offset = static_cast<std::size_t>(purge_step - text.begin);
      if (match_offset + 0xADu <= text.size && purge_step[0x40] == 0x80
          && purge_step[0x41] == 0x3D && purge_step[0x5A] == 0xC6
          && purge_step[0x5B] == 0x05 && purge_step[0xA7] == 0x8B
          && purge_step[0xA8] == 0x05) {
        const HMODULE module = GetModuleHandleW(nullptr);
        const auto* const module_base = reinterpret_cast<const uint8_t*>(module);
        const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
        const auto* const nt =
            reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
        const uintptr_t module_begin = reinterpret_cast<uintptr_t>(module_base);
        const uintptr_t module_end = module_begin + nt->OptionalHeader.SizeOfImage;
        const auto resolve = [&](std::size_t rel_offset, std::size_t next_offset) -> const uint8_t* {
          int32_t displacement = 0;
          std::memcpy(&displacement, purge_step + rel_offset, sizeof(displacement));
          const uint8_t* const target = reinterpret_cast<const uint8_t*>(
              reinterpret_cast<uintptr_t>(purge_step) + next_offset
              + static_cast<intptr_t>(displacement));
          const uintptr_t value = reinterpret_cast<uintptr_t>(target);
          if (value < module_begin || value >= module_end) return nullptr;
          return target;
        };
        state.purge_pending = resolve(0x42, 0x47);
        state.purge_running = resolve(0x5C, 0x61);
        state.removed_count = resolve(0xA9, 0xAD);
        addresses_ok = state.purge_pending != nullptr && state.purge_running != nullptr
                       && state.removed_count != nullptr;
      }
      if (!addresses_ok) {
        renodx::utils::log::w(
            "fate-extra cleanup_stats: purge step addresses do not match; cleanup stats unavailable.");
        state.purge_pending = nullptr;
        state.purge_running = nullptr;
        state.removed_count = nullptr;
        return;
      }
      state.purge_step = reinterpret_cast<PurgeStep>(const_cast<uint8_t*>(purge_step));
    }
    const uint8_t* const try_collect =
        pattern_scan::FindUniquePattern(text.begin, text.size, TRY_COLLECT_PATTERN);
    if (try_collect == nullptr) {
      renodx::utils::log::w(
          "fate-extra cleanup_stats: try collect pattern not found; postponed cleanup count unavailable.");
    } else {
      state.try_collect = reinterpret_cast<TryCollect>(const_cast<uint8_t*>(try_collect));
    }
    const uint8_t* const collect =
        pattern_scan::FindUniquePattern(text.begin, text.size, COLLECT_PATTERN);
    if (collect == nullptr) {
      renodx::utils::log::w(
          "fate-extra cleanup_stats: collect pattern not found; memory cleanup messages and zone unavailable.");
    } else {
      state.collect = reinterpret_cast<Collect>(const_cast<uint8_t*>(collect));
    }
    const uint8_t* const mark =
        pattern_scan::FindUniquePattern(text.begin, text.size, MARK_PATTERN);
    if (mark == nullptr) {
      renodx::utils::log::w(
          "fate-extra cleanup_stats: mark pattern not found; Cleanup mark zone unavailable.");
    } else {
      state.mark = reinterpret_cast<Mark>(const_cast<uint8_t*>(mark));
    }
    const uint8_t* const find_removed =
        pattern_scan::FindUniquePattern(text.begin, text.size, FIND_REMOVED_PATTERN);
    if (find_removed == nullptr) {
      renodx::utils::log::w(
          "fate-extra cleanup_stats: find removed pattern not found; Cleanup find removed zone unavailable.");
    } else {
      state.find_removed =
          reinterpret_cast<FindRemoved>(const_cast<uint8_t*>(find_removed));
    }
    const uint8_t* const unhash =
        pattern_scan::FindUniquePattern(text.begin, text.size, UNHASH_PATTERN);
    if (unhash == nullptr) {
      renodx::utils::log::w(
          "fate-extra cleanup_stats: unhash pattern not found; Cleanup unhash zone unavailable.");
    } else {
      state.unhash = reinterpret_cast<Unhash>(const_cast<uint8_t*>(unhash));
    }
    const uint8_t* const give_back =
        pattern_scan::FindUniquePattern(text.begin, text.size, GIVE_BACK_PATTERN);
    if (give_back == nullptr) {
      renodx::utils::log::w(
          "fate-extra cleanup_stats: give back pattern not found; Cleanup give back zone unavailable.");
    } else {
      state.give_back = reinterpret_cast<GiveBack>(const_cast<uint8_t*>(give_back));
    }
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.try_collect != nullptr) {
    hooks.emplace_back(&state.try_collect, &HookTryCollect);
  }
  if (state.collect != nullptr) {
    hooks.emplace_back(&state.collect, &HookCollect);
  }
  if (state.mark != nullptr) {
    hooks.emplace_back(&state.mark, &HookMark);
  }
  if (state.find_removed != nullptr) {
    hooks.emplace_back(&state.find_removed, &HookFindRemoved);
  }
  if (state.unhash != nullptr) {
    hooks.emplace_back(&state.unhash, &HookUnhash);
  }
  if (state.purge_step != nullptr) {
    hooks.emplace_back(&state.purge_step, &HookPurgeStep);
  }
  if (state.give_back != nullptr) {
    hooks.emplace_back(&state.give_back, &HookGiveBack);
  }
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.try_collect = nullptr;
    state.collect = nullptr;
    state.mark = nullptr;
    state.find_removed = nullptr;
    state.unhash = nullptr;
    state.purge_step = nullptr;
    state.give_back = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra cleanup_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    if (state.try_collect != nullptr) {
      hooks.emplace_back(&state.try_collect, &HookTryCollect);
    }
    if (state.collect != nullptr) {
      hooks.emplace_back(&state.collect, &HookCollect);
    }
    if (state.mark != nullptr) {
      hooks.emplace_back(&state.mark, &HookMark);
    }
    if (state.find_removed != nullptr) {
      hooks.emplace_back(&state.find_removed, &HookFindRemoved);
    }
    if (state.unhash != nullptr) {
      hooks.emplace_back(&state.unhash, &HookUnhash);
    }
    if (state.purge_step != nullptr) {
      hooks.emplace_back(&state.purge_step, &HookPurgeStep);
    }
    if (state.give_back != nullptr) {
      hooks.emplace_back(&state.give_back, &HookGiveBack);
    }
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra cleanup_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::cleanup_stats

#endif
