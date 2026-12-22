#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../../utils/log.hpp"
#include "./console_variable.hpp"
#include "./options.hpp"
#include "./video_memory.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#include "./early_files.hpp"
#endif

namespace fate_extra::render_texture_pool {

inline constexpr uint64_t LOW_FREE_BYTES = 512ull * 1024ull * 1024ull;
inline constexpr uint64_t RECOVER_FREE_BYTES = 1024ull * 1024ull * 1024ull;

inline bool IsLowVideoMemory(
    bool query_ok, const DXGI_QUERY_VIDEO_MEMORY_INFO& info, bool was_low) {
  if (!query_ok || info.Budget == 0u) return true;
  const uint64_t free_bytes = video_memory::FreeBytes(info);
  if (was_low) return !(free_bytes > RECOVER_FREE_BYTES);
  return free_bytes < LOW_FREE_BYTES;
}

using ElementVirtual = uint32_t(__fastcall*)(uint8_t* element);

struct State {
  const uint8_t* target = nullptr;
  bool available = false;
  console_variable::Variable variable = {};
  int32_t last_written = 0;
  int32_t highest_limit = 0;
  Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
  bool adapter_checked = false;
  bool low_video_memory = false;
  bool video_memory_warned = false;
  std::chrono::steady_clock::time_point last_video_memory_check = {};
#ifdef FATE_EXTRA_TRACY
  std::chrono::steady_clock::time_point last_video_memory_plot = {};
#endif
};
inline State state;

inline uint32_t GetElementSizeKb(uint8_t* element) {
  if (element == nullptr) return 0u;
  void* vtable = nullptr;
  std::memcpy(&vtable, element, sizeof(vtable));
  uint32_t size_bytes = 0u;
  if (vtable != nullptr) {
    void* function = nullptr;
    std::memcpy(&function, static_cast<const uint8_t*>(vtable) + 0x20u, sizeof(function));
    if (function != nullptr) {
      size_bytes = reinterpret_cast<ElementVirtual>(function)(element);
    }
  }
  return static_cast<uint32_t>((static_cast<uint64_t>(size_bytes) + 1023u) / 1024u);
}

inline void SetTarget(const uint8_t* tick_pool) {
  state.target = nullptr;
  state.available = false;
  const auto fail = []() {
    renodx::utils::log::w(
        "fate-extra render_texture_pool: TickPoolElements check failed; Keep Render Textures unavailable.");
  };
  if (tick_pool == nullptr) {
    fail();
    return;
  }
  const uint8_t* const instruction = tick_pool + 0x8Eu;
  static constexpr std::array<uint8_t, 3> PREFIX = {0x48, 0x8B, 0x05};
  static constexpr std::array<uint8_t, 18> SUFFIX = {
      0x8B, 0x48, 0x04, 0x85, 0xC9, 0x79, 0x05, 0x45, 0x8B,
      0xEE, 0xEB, 0x0D, 0x41, 0xBD, 0xD0, 0x07, 0x00, 0x00};
  if (std::memcmp(instruction, PREFIX.data(), PREFIX.size()) != 0
      || std::memcmp(instruction + 7u, SUFFIX.data(), SUFFIX.size()) != 0) {
    fail();
    return;
  }
  int32_t displacement = 0;
  std::memcpy(&displacement, instruction + 3u, sizeof(displacement));
  const intptr_t target_address =
      reinterpret_cast<intptr_t>(instruction + 7u) + displacement;
  const HMODULE module = GetModuleHandleW(nullptr);
  if (module == nullptr) {
    fail();
    return;
  }
  const auto* const module_base = reinterpret_cast<const uint8_t*>(module);
  const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
  const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
  const std::size_t image_size = nt->OptionalHeader.SizeOfImage;
  const intptr_t image_start = reinterpret_cast<intptr_t>(module_base);
  if (target_address < image_start
      || static_cast<std::size_t>(target_address - image_start) > image_size
      || image_size - static_cast<std::size_t>(target_address - image_start) < sizeof(void*)) {
    fail();
    return;
  }
  state.target = reinterpret_cast<const uint8_t*>(target_address);
  state.available = true;
}

inline void BeforeTick(uint8_t* pool, ID3D12Device* device) {
  if (!state.available || pool == nullptr) return;
  int32_t* values = nullptr;
  std::memcpy(&values, state.target, sizeof(values));
  if (values == nullptr) return;
  if (state.variable.values == nullptr) {
    if (!console_variable::AttachRenderThreadVariable(values, 2000, &state.variable)) {
      renodx::utils::log::w(
          "fate-extra render_texture_pool: render target pool limit is not 0 to 2000; Keep Render Textures unavailable.");
      state.available = false;
      return;
    }
    state.last_written = state.variable.original_render_thread_value;
  }
  const int32_t current = console_variable::GetRenderThreadValue(state.variable);
  if (current != state.variable.original_render_thread_value
      && current != state.last_written) {
    state.variable.original_render_thread_value = current;
    state.last_written = current;
  }
  bool restored = options::keep_render_textures == 0.f;
  if (!restored) {
    const auto now = std::chrono::steady_clock::now();
    if (state.last_video_memory_check == std::chrono::steady_clock::time_point{}
        || now - state.last_video_memory_check >= std::chrono::seconds(1)) {
      state.last_video_memory_check = now;
      if (!state.adapter_checked) {
        state.adapter_checked = true;
        state.adapter = video_memory::FindAdapter(device);
      }
      if (state.adapter == nullptr && !state.video_memory_warned) {
        state.video_memory_warned = true;
        renodx::utils::log::w(
            "fate-extra render_texture_pool: video memory adapter is unavailable; keeping the game's texture pool limit.");
      }
      if (state.adapter == nullptr) {
        state.low_video_memory = true;
      } else {
        DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
        const bool query_ok = video_memory::QueryUsage(state.adapter.Get(), &info);
        if (!query_ok || info.Budget == 0u) {
          if (!state.video_memory_warned) {
            state.video_memory_warned = true;
            renodx::utils::log::w(
                "fate-extra render_texture_pool: video memory information is unavailable; keeping the game's texture pool limit.");
          }
        }
        state.low_video_memory = IsLowVideoMemory(query_ok, info, state.low_video_memory);
      }
    }
    restored = state.low_video_memory;
  }
  if (restored) {
    state.highest_limit = 0;
    console_variable::RestoreRenderThreadValue(state.variable);
    state.last_written = state.variable.original_render_thread_value;
  } else {
    uint64_t in_use_kb = 0u;
    const uint8_t* entries = nullptr;
    std::memcpy(&entries, pool + 0x20u, sizeof(entries));
    int32_t count = 0;
    std::memcpy(&count, pool + 0x28u, sizeof(count));
    if (entries != nullptr && count > 0) {
      for (int32_t i = 0; i < count; ++i) {
        uint8_t* element = nullptr;
        std::memcpy(
            &element, entries + static_cast<std::size_t>(i) * sizeof(void*), sizeof(element));
        if (element == nullptr) continue;
        uint8_t transient = 0u;
        std::memcpy(&transient, element + 0x8Cu, sizeof(transient));
        int32_t references = 0;
        std::memcpy(&references, element + 0x80u, sizeof(references));
        uint32_t unused_frames = 0u;
        std::memcpy(&unused_frames, element + 0x84u, sizeof(unused_frames));
        if (transient == 0u && references == 1 && unused_frames >= 2u) continue;
        in_use_kb += GetElementSizeKb(element);
      }
    }
    const int32_t original = state.variable.original_render_thread_value;
    const int32_t computed = static_cast<int32_t>(std::clamp<int64_t>(
        static_cast<int64_t>((in_use_kb + 384u * 1024u + 1023u) / 1024u),
        original, std::max(original, 2000)));
    const int32_t wanted = std::max(state.highest_limit, computed);
    state.highest_limit = wanted;
    console_variable::SetRenderThreadValue(state.variable, wanted);
    state.last_written = wanted;
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    uint32_t pool_size_kb = 0u;
    std::memcpy(&pool_size_kb, pool + 0x50u, sizeof(pool_size_kb));
    TracyPlot("Render texture pool MB", static_cast<double>(pool_size_kb) / 1024.0);
    TracyPlot(
        "Render texture pool limit MB",
        static_cast<double>(console_variable::GetRenderThreadValue(state.variable)));
    const auto now = std::chrono::steady_clock::now();
    if (state.last_video_memory_plot == std::chrono::steady_clock::time_point{}
        || now - state.last_video_memory_plot >= std::chrono::milliseconds(250)) {
      state.last_video_memory_plot = now;
      if (!state.adapter_checked) {
        state.adapter_checked = true;
        state.adapter = video_memory::FindAdapter(device);
      }
      if (state.adapter != nullptr) {
        DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
        if (video_memory::QueryUsage(state.adapter.Get(), &info)) {
          TracyPlot("Video memory MB", static_cast<double>(info.CurrentUsage) / (1024.0 * 1024.0));
          TracyPlot("Video memory budget MB", static_cast<double>(info.Budget) / (1024.0 * 1024.0));
        }
      }
      TracyPlot("Video memory low", state.low_video_memory ? 1.0 : 0.0);
      TracyPlot(
          "Early files kept",
          static_cast<double>(early_files::state.kept_asset_count.load(std::memory_order_relaxed)));
    }
  }
#endif
}

inline void Reset() {
  if (state.variable.values != nullptr) {
    console_variable::RestoreRenderThreadValue(state.variable);
  }
  state.variable = {};
  state.last_written = 0;
  state.highest_limit = 0;
  state.adapter.Reset();
  state.adapter_checked = false;
  state.low_video_memory = false;
  state.video_memory_warned = false;
  state.last_video_memory_check = {};
#ifdef FATE_EXTRA_TRACY
  state.last_video_memory_plot = {};
#endif
}

}  // namespace fate_extra::render_texture_pool
