#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <shared_mutex>
#include <string_view>
#include <vector>
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#endif

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::texture_unpacking {

using namespace std::string_view_literals;

using UnpackTextureBlock = void(__fastcall*)(uint8_t* task, void* new_tasks, int32_t thread);

struct Entry {
  uint8_t* task = nullptr;
#ifdef FATE_EXTRA_TRACY
  std::chrono::steady_clock::time_point queued = {};
#endif
};

struct State {
  std::shared_mutex mutex;
  std::condition_variable_any slot_free;
  UnpackTextureBlock unpack_texture_block = nullptr;
  reshade::api::device* device = nullptr;
  std::vector<Entry> ring;
  std::size_t head = 0u;
  std::size_t count = 0u;
  bool busy = false;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 34> UNPACK_TEXTURE_BLOCK_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20,
    0x41, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xFA, 0x48, 0x8B, 0xF1, 0x48, 0x8B, 0x51,
    0x18, 0x41, 0x8B, 0xD8,
};

inline constexpr std::array<int, 43> READ_REQUEST_CONSTRUCTOR_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x41,
    0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x45, 0x33, 0xE4, 0x48, 0x8D, 0x05, -1,
    -1, -1, -1, 0x4C, 0x39, 0xA4, 0x24, 0xA0, 0x00, 0x00, 0x00,
};

inline constexpr std::array<int, 34> PAK_READ_REQUEST_PATTERN = {
    0x44, 0x89, 0x4C, 0x24, 0x20, 0x53, 0x56, 0x41, 0x54, 0x41, 0x55, 0x48, 0x81, 0xEC, 0x88, 0x00,
    0x00, 0x00, 0x48, 0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F, 0x41, 0x8B, 0xD9, 0x4D,
    0x8B, 0xE0,
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> BLOCK_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0xF9u, .bytes = "\x48\x8B\x0E"sv},  // compressed block read request
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> READ_REQUEST_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x10Eu, .bytes = "\x89\x8F\xB0\x00\x00\x00"sv},  // pak read request priority and flags
};

inline void __fastcall HookUnpackTextureBlock(uint8_t* task, void* new_tasks, int32_t thread) {
  bool streaming = false;
  if (options::unpack_textures_on_one_core != 0.f && task != nullptr) {
    uint8_t* block = nullptr;
    std::memcpy(&block, task + 0x18, sizeof(block));
    if (block != nullptr) {
      uint8_t* request = nullptr;
      std::memcpy(&request, block, sizeof(request));
      if (request != nullptr) {
        uint32_t flags = 0u;
        std::memcpy(&flags, request + 0xB0, sizeof(flags));
        streaming = (flags & 0x200u) != 0u;
      }
    }
  }
  if (!streaming) {
    state.unpack_texture_block(task, new_tasks, thread);
    return;
  }

  bool queued = false;
  bool direct = false;
#ifdef FATE_EXTRA_TRACY
  std::size_t waiting = 0u;
#endif
  {
    const std::unique_lock lock(state.mutex);
    if (!state.busy) {
      state.busy = true;
    } else {
      try {
        if (state.count == state.ring.size()) {
          const std::size_t old_size = state.ring.size();
          state.ring.resize(old_size == 0u ? 64u : old_size * 2u);
          if (old_size != 0u && state.head != 0u) {
            std::rotate(
                state.ring.begin(),
                state.ring.begin() + static_cast<std::ptrdiff_t>(state.head),
                state.ring.begin() + static_cast<std::ptrdiff_t>(old_size));
          }
          state.head = 0u;
        }
        const std::size_t tail = (state.head + state.count) % state.ring.size();
#ifdef FATE_EXTRA_TRACY
        state.ring[tail] = {.task = task, .queued = std::chrono::steady_clock::now()};
#else
        state.ring[tail] = {.task = task};
#endif
        ++state.count;
        queued = true;
      } catch (const std::exception&) {
        direct = true;
      }
#ifdef FATE_EXTRA_TRACY
      waiting = state.count;
#endif
    }
  }
#ifdef FATE_EXTRA_TRACY
  if (queued && TracyIsConnected) {
    TracyPlot("Texture blocks waiting", static_cast<int64_t>(waiting));
  }
#endif
  if (direct) {
    renodx::utils::log::e("fate-extra texture_unpacking: pending list allocation failed; unpacking directly.");
    state.unpack_texture_block(task, new_tasks, thread);
    return;
  }
  if (queued) return;

  uint8_t* current = task;
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Unpack textures");
  int32_t blocks = 0;
#endif
  while (true) {
    state.unpack_texture_block(current, new_tasks, thread);
#ifdef FATE_EXTRA_TRACY
    ++blocks;
#endif
    bool has_next = false;
    uint8_t* next = nullptr;
#ifdef FATE_EXTRA_TRACY
    double delay_ms = 0.0;
#endif
    {
      const std::unique_lock lock(state.mutex);
      if (state.count > 0u) {
        const Entry entry = state.ring[state.head];
        state.ring[state.head] = {};
        state.head = (state.head + 1u) % state.ring.size();
        --state.count;
        next = entry.task;
        has_next = true;
#ifdef FATE_EXTRA_TRACY
        delay_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - entry.queued).count();
        waiting = state.count;
#endif
      } else {
        state.busy = false;
        state.slot_free.notify_all();
#ifdef FATE_EXTRA_TRACY
        waiting = 0u;
#endif
      }
    }
#ifdef FATE_EXTRA_TRACY
    if (has_next && TracyIsConnected) {
      TracyPlot("Texture unpack delay ms", delay_ms);
      TracyPlot("Texture blocks waiting", static_cast<int64_t>(waiting));
    }
#endif
    if (!has_next) break;
    current = next;
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    const std::string text = std::format("{}", blocks);
    ZoneText(text.data(), text.size());
  }
#endif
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
          "fate-extra texture_unpacking: main module .text section is unavailable; Unpack Textures On One Core unavailable.");
      return;
    }
    const uint8_t* const unpack_texture_block =
        pattern_scan::FindUniquePattern(text.begin, text.size, UNPACK_TEXTURE_BLOCK_PATTERN);
    if (unpack_texture_block == nullptr) {
      renodx::utils::log::w(
          "fate-extra texture_unpacking: unpack textures pattern not found; Unpack Textures On One Core unavailable.");
      return;
    }
    const uint8_t* const block = pattern_scan::ResolveCall(text, unpack_texture_block + 0x26);
    if (block == nullptr || !pattern_scan::MatchesAll(text, block, BLOCK_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra texture_unpacking: unpack block fields do not match; Unpack Textures On One Core unavailable.");
      return;
    }
    const uint8_t* const read_request_constructor =
        pattern_scan::FindUniquePattern(text.begin, text.size, READ_REQUEST_CONSTRUCTOR_PATTERN);
    if (read_request_constructor == nullptr) {
      renodx::utils::log::w(
          "fate-extra texture_unpacking: read request constructor pattern not found; Unpack Textures On One Core unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, read_request_constructor, READ_REQUEST_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra texture_unpacking: read request fields do not match; Unpack Textures On One Core unavailable.");
      return;
    }
    const uint8_t* const pak_read_request =
        pattern_scan::FindUniquePattern(text.begin, text.size, PAK_READ_REQUEST_PATTERN);
    if (pak_read_request == nullptr) {
      renodx::utils::log::w(
          "fate-extra texture_unpacking: pak read request pattern not found; Unpack Textures On One Core unavailable.");
      return;
    }
    if (pattern_scan::ResolveCall(text, pak_read_request + 0x596) != read_request_constructor) {
      renodx::utils::log::w(
          "fate-extra texture_unpacking: pak read request constructor call does not match; Unpack Textures On One Core unavailable.");
      return;
    }
    state.unpack_texture_block =
        reinterpret_cast<UnpackTextureBlock>(const_cast<uint8_t*>(unpack_texture_block));
  }

  if (state.unpack_texture_block == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.unpack_texture_block, &HookUnpackTextureBlock),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.unpack_texture_block = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra texture_unpacking: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.installed) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.unpack_texture_block, &HookUnpackTextureBlock),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra texture_unpacking: hook removal failed: ", error.what());
    return;
  }
  bool slot_free = false;
  {
    std::unique_lock lock(state.mutex);
    slot_free = state.slot_free.wait_for(
        lock, std::chrono::seconds(2), []() { return !state.busy; });
    if (slot_free) {
      state.ring.clear();
      state.head = 0u;
      state.count = 0u;
    }
  }
  if (!slot_free) {
    renodx::utils::log::e(
        "fate-extra texture_unpacking: device destroyed while a texture block was still unpacking; "
        "pending texture blocks were left for the holder.");
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::texture_unpacking
