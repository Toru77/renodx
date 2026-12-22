#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::split_object_setup {

using namespace std::string_view_literals;

struct WorkItem {
  void* scene;
  void** objects;
  int32_t count;
  int32_t padding;
};
static_assert(sizeof(WorkItem) == 24u);
static_assert(offsetof(WorkItem, scene) == 0u);
static_assert(offsetof(WorkItem, objects) == 8u);
static_assert(offsetof(WorkItem, count) == 16u);
static_assert(offsetof(WorkItem, padding) == 20u);

using ParallelFor = void(__fastcall*)(int32_t group_count, const WorkItem* item, uint32_t flags);
using Worker = void(__fastcall*)(const WorkItem* item, int32_t index);

struct State {
  ParallelFor parallel_for = nullptr;
  Worker worker = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline std::atomic_bool split_claimed = false;
inline std::atomic<int32_t> split_group_size = 0;
inline std::atomic<void**> split_objects = nullptr;

inline constexpr std::array<int, 20> PARALLEL_FOR_PATTERN = {
    0x40, 0x53, 0x55, 0x41, 0x54, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, 0x45, 0x8B, 0xE0, 0x48,
    0x8B, 0xEA, 0x8B, 0xD9,
};

inline constexpr std::array<int, 58> WORKER_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x8D, 0xAC, 0x24, 0x20, 0xFF, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xE0, 0x01, 0x00, 0x00, 0x48,
    0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x85, 0xD0, 0x00, 0x00, 0x00, 0x33,
    0xC0, 0x48, 0x89, 0x4C, 0x24, 0x30, 0x44, 0x8B, 0xEA,
};

inline constexpr std::array<pattern_scan::ByteCheck, 6> WORKER_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x61u, .bytes = "\x41\xC1\xE5\x06"sv},
    pattern_scan::ByteCheck{.offset = 0x65u, .bytes = "\x41\x8B\x51\x10"sv},
    pattern_scan::ByteCheck{.offset = 0x71u, .bytes = "\x41\x8D\x45\x40"sv},
    pattern_scan::ByteCheck{.offset = 0x90u, .bytes = "\x49\x8B\x41\x08"sv},
    pattern_scan::ByteCheck{.offset = 0x94u, .bytes = "\x4C\x8B\x34\xC8"sv},
    pattern_scan::ByteCheck{.offset = 0x1B0u, .bytes = "\x49\x8B\x09"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> PARALLEL_FOR_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0xE1u, .bytes = "\x0F\x10\x45\x00"sv},
    pattern_scan::ByteCheck{.offset = 0xE7u, .bytes = "\xF2\x0F\x10\x4D\x10"sv},
};

inline void __fastcall HookParallelFor(int32_t group_count, const WorkItem* item, uint32_t flags) {
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Set up objects");
#endif
  bool split = false;
  int32_t groups = group_count;
  if (options::split_object_setup != 0.f
      && item != nullptr
      && item->objects != nullptr
      && item->count > 4
      && group_count == (item->count + 63) / 64) {
    const int32_t count = item->count;
    const int32_t group_size = std::clamp((count + 7) / 8, 4, 64);
    if (group_size < 64) {
      bool expected = false;
      if (split_claimed.compare_exchange_strong(
              expected, true, std::memory_order_acquire, std::memory_order_relaxed)) {
        split_group_size.store(group_size, std::memory_order_relaxed);
        split_objects.store(item->objects, std::memory_order_release);
        groups = (count + group_size - 1) / group_size;
        split = true;
      }
    }
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    const std::string text = std::format(
        "{} objects, {} groups", item != nullptr ? item->count : 0, groups);
    ZoneText(text.data(), text.size());
  }
#endif
  state.parallel_for(groups, item, flags);
  if (split) {
    split_objects.store(nullptr, std::memory_order_release);
    split_claimed.store(false, std::memory_order_release);
  }
}

inline void __fastcall HookWorker(const WorkItem* item, int32_t index) {
  void** const objects = split_objects.load(std::memory_order_acquire);
  if (objects != nullptr && item != nullptr && objects == item->objects) {
    const int32_t group_size = split_group_size.load(std::memory_order_relaxed);
    const int32_t offset = index * group_size;
    const int32_t count = std::min(group_size, item->count - offset);
    if (count <= 0) return;
    const WorkItem split_item = {
        .scene = item->scene,
        .objects = item->objects + offset,
        .count = count,
        .padding = 0,
    };
    state.worker(&split_item, 0);
    return;
  }
  state.worker(item, index);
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
          "fate-extra split_object_setup: main module .text section is unavailable; Split Object Setup unavailable.");
      return;
    }
    const uint8_t* const parallel_for =
        pattern_scan::FindUniquePattern(text.begin, text.size, PARALLEL_FOR_PATTERN);
    const uint8_t* const worker =
        pattern_scan::FindUniquePattern(text.begin, text.size, WORKER_PATTERN);
    if (parallel_for == nullptr || worker == nullptr) {
      renodx::utils::log::w(
          "fate-extra split_object_setup: one or more patterns were not found; Split Object Setup unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, worker, WORKER_CHECKS)
        || !pattern_scan::MatchesAll(text, parallel_for, PARALLEL_FOR_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra split_object_setup: worker checks do not match; Split Object Setup unavailable.");
      return;
    }
    if (pattern_scan::ResolveCall(text, parallel_for + 0x2EE) != worker
        || pattern_scan::ResolveCall(text, parallel_for + 0x415) != worker) {
      renodx::utils::log::w(
          "fate-extra split_object_setup: worker call sites do not match; Split Object Setup unavailable.");
      return;
    }
    state.parallel_for = reinterpret_cast<ParallelFor>(const_cast<uint8_t*>(parallel_for));
    state.worker = reinterpret_cast<Worker>(const_cast<uint8_t*>(worker));
  }

  if (state.parallel_for == nullptr || state.worker == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.parallel_for, &HookParallelFor),
        renodx::utils::detour::Function(&state.worker, &HookWorker),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.parallel_for = nullptr;
    state.worker = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra split_object_setup: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.parallel_for != nullptr && state.worker != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.parallel_for, &HookParallelFor),
          renodx::utils::detour::Function(&state.worker, &HookWorker),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra split_object_setup: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::split_object_setup
