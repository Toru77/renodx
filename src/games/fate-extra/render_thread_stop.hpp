#pragma once

#include <intrin.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./render_target_wait.hpp"
#ifdef FATE_EXTRA_TRACY
#include <chrono>
#include <mutex>

#include "./profiling.hpp"
#endif

namespace fate_extra::render_thread_stop {

using WaitForDispatch = void(__fastcall*)(void* command_list);
using WaitForRhiThread = void(__fastcall*)(void* command_list);
using FlushPipelineCaches = void(__fastcall*)();
using FlushPendingDeletes = void(__fastcall*)(bool flush_deferred);
using CreateRhiFence = void**(__fastcall*)(void* command_list, void** out_fence, bool lock_fence);

struct State {
  WaitForDispatch wait_for_dispatch = nullptr;
  WaitForRhiThread wait_for_rhi_thread = nullptr;
  FlushPipelineCaches flush_pipeline_caches = nullptr;
  FlushPendingDeletes flush_pending_deletes = nullptr;
  CreateRhiFence create_rhi_fence = nullptr;
  const uint8_t* wait_for_dispatch_return = nullptr;
  const uint8_t* wait_for_rhi_thread_return = nullptr;
  const uint8_t* flush_pipeline_caches_return = nullptr;
  const uint8_t* flush_pending_deletes_return = nullptr;
  const uint8_t* flush_pending_deletes_wait_dispatch_return = nullptr;
  const uint8_t* flush_pending_deletes_wait_rhi_thread_return = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  void* fence = nullptr;
  bool previous_complete = false;
  bool skipping = false;
  void* command_list = nullptr;
  uint32_t passes_since_full = 0u;
  std::atomic<bool> pipeline_created = false;
};
inline State state;

inline constexpr std::array<int, 38> RENDER_THREAD_STOP_PATTERN = {
    0x49, 0x8B, 0xCC, 0xE8, -1, -1, -1, -1,
    0x49, 0x8B, 0xCC, 0xE8, -1, -1, -1, -1,
    0xB2, 0x01,
    0x49, 0x8B, 0xCC, 0xE8, -1, -1, -1, -1,
    0xE8, -1, -1, -1, -1,
    0x33, 0xC9,
    0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 17> CREATE_RHI_FENCE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x80,
    0x3D,
};

inline constexpr std::size_t WAIT_DISPATCH_RETURN_OFFSET = 8u;
inline constexpr std::size_t WAIT_RHI_THREAD_RETURN_OFFSET = 16u;
inline constexpr std::size_t WAIT_TASKS_RETURN_OFFSET = 26u;
inline constexpr std::size_t FLUSH_PIPELINE_CACHES_RETURN_OFFSET = 31u;
inline constexpr std::size_t FLUSH_PENDING_DELETES_RETURN_OFFSET = 38u;
inline constexpr std::size_t FLUSH_PENDING_DELETES_WAIT_DISPATCH_RETURN_OFFSET = 0x4Au;
inline constexpr std::size_t FLUSH_PENDING_DELETES_WAIT_RHI_THREAD_RETURN_OFFSET = 0x5Fu;

inline void WaitForHeldFence() {
  if (state.fence == nullptr) return;
#ifdef FATE_EXTRA_TRACY
  const auto start = std::chrono::steady_clock::now();
  const bool complete = render_target_wait::IsFenceComplete(state.fence);
#endif
  render_target_wait::Pool pool = {};
  pool.fence = state.fence;
  render_target_wait::state.wait_for_transition_fence(&pool);
  state.fence = nullptr;
#ifdef FATE_EXTRA_TRACY
  if (!complete) {
    const double elapsed_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    const std::unique_lock lock(profiling::frame_stats.mutex);
    profiling::frame_stats.values.previous_stop_wait_ms += elapsed_ms;
  }
#endif
}

inline void __fastcall HookWaitForDispatch(void* command_list) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  if (return_address == state.flush_pending_deletes_wait_dispatch_return) {
    if (state.skipping) return;
    state.wait_for_dispatch(command_list);
    return;
  }
  if (return_address != state.wait_for_dispatch_return) {
    state.wait_for_dispatch(command_list);
    return;
  }

  if (options::skip_render_thread_stop != 0.f
      && (state.fence != nullptr || state.previous_complete)
      && !state.pipeline_created.load(std::memory_order_acquire)
      && state.passes_since_full < 240u) {
    WaitForHeldFence();
    state.skipping = true;
    state.command_list = command_list;
    ++state.passes_since_full;
    state.previous_complete = false;
#ifdef FATE_EXTRA_TRACY
    {
      const std::unique_lock lock(profiling::frame_stats.mutex);
      profiling::frame_stats.values.render_thread_stops_skipped += 1u;
    }
#endif
    return;
  }

  state.skipping = false;
  state.pipeline_created.exchange(false, std::memory_order_acq_rel);
#ifdef FATE_EXTRA_TRACY
  const auto start = std::chrono::steady_clock::now();
#endif
  state.wait_for_dispatch(command_list);
  state.passes_since_full = 0u;
#ifdef FATE_EXTRA_TRACY
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  {
    const std::unique_lock lock(profiling::frame_stats.mutex);
    auto& values = profiling::frame_stats.values;
    values.render_thread_stops += 1u;
    values.render_thread_stop_ms += elapsed_ms;
  }
#endif
}

inline void __fastcall HookWaitForRhiThread(void* command_list) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  if (return_address == state.flush_pending_deletes_wait_rhi_thread_return) {
    if (state.skipping) return;
    state.wait_for_rhi_thread(command_list);
    return;
  }
  if (return_address != state.wait_for_rhi_thread_return) {
    state.wait_for_rhi_thread(command_list);
    return;
  }
  if (state.skipping) return;

#ifdef FATE_EXTRA_TRACY
  const auto start = std::chrono::steady_clock::now();
#endif
  state.wait_for_rhi_thread(command_list);
#ifdef FATE_EXTRA_TRACY
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  {
    const std::unique_lock lock(profiling::frame_stats.mutex);
    profiling::frame_stats.values.render_thread_stop_ms += elapsed_ms;
  }
#endif
  WaitForHeldFence();
  state.previous_complete = true;
}

inline void __fastcall HookFlushPipelineCaches() {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  if (return_address == state.flush_pipeline_caches_return && state.skipping) return;
  state.flush_pipeline_caches();
}

inline void __fastcall HookFlushPendingDeletes(bool flush_deferred) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  if (return_address != state.flush_pending_deletes_return) {
    state.flush_pending_deletes(flush_deferred);
    return;
  }
#ifdef FATE_EXTRA_TRACY
  const auto start = std::chrono::steady_clock::now();
#endif
  state.flush_pending_deletes(flush_deferred);
  if (state.skipping) {
    void* new_fence = nullptr;
    // Created after cleanup so it covers all commands recorded before this pass.
    state.create_rhi_fence(state.command_list, &new_fence, false);
    state.fence = new_fence;
    if (new_fence == nullptr) {
      state.previous_complete = false;
    }
    state.skipping = false;
  }
#ifdef FATE_EXTRA_TRACY
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  {
    const std::unique_lock lock(profiling::frame_stats.mutex);
    profiling::frame_stats.values.resource_cleanup_ms += elapsed_ms;
  }
#endif
}

inline void OnInitPipeline(
    reshade::api::device* /*device*/, reshade::api::pipeline_layout /*layout*/,
    uint32_t /*subobject_count*/, const reshade::api::pipeline_subobject* /*subobjects*/,
    reshade::api::pipeline /*pipeline*/) {
  state.pipeline_created.store(true, std::memory_order_release);
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;
  if (!render_target_wait::state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra render_thread_stop: main module .text section is unavailable; Skip Render Thread Stop unavailable.");
      return;
    }
    const uint8_t* const stop_match = pattern_scan::FindUniquePattern(
        text.begin, text.size, RENDER_THREAD_STOP_PATTERN);
    if (stop_match == nullptr) {
      renodx::utils::log::w(
          "fate-extra render_thread_stop: stop site pattern not found; Skip Render Thread Stop unavailable.");
      return;
    }
    const std::size_t stop_offset = static_cast<std::size_t>(stop_match - text.begin);
    if (stop_offset > text.size
        || text.size - stop_offset <= FLUSH_PENDING_DELETES_RETURN_OFFSET) {
      renodx::utils::log::w(
          "fate-extra render_thread_stop: stop site return addresses are out of range; Skip Render Thread Stop unavailable.");
      return;
    }
    const auto resolve_call = [&](std::size_t return_offset) -> const uint8_t* {
      if (return_offset < 5u || return_offset >= text.size) return nullptr;
      const std::size_t call_offset = return_offset - 5u;
      if (text.begin[call_offset] != 0xE8) return nullptr;
      int32_t displacement = 0;
      std::memcpy(&displacement, text.begin + call_offset + 1u, sizeof(displacement));
      const intptr_t target_offset =
          static_cast<intptr_t>(return_offset) + displacement;
      if (target_offset < 0 || static_cast<std::size_t>(target_offset) >= text.size) return nullptr;
      return text.begin + target_offset;
    };
    const uint8_t* const wait_for_dispatch =
        resolve_call(stop_offset + WAIT_DISPATCH_RETURN_OFFSET);
    const uint8_t* const wait_for_rhi_thread =
        resolve_call(stop_offset + WAIT_RHI_THREAD_RETURN_OFFSET);
    const uint8_t* const wait_for_tasks =
        resolve_call(stop_offset + WAIT_TASKS_RETURN_OFFSET);
    const uint8_t* const flush_pipeline_caches =
        resolve_call(stop_offset + FLUSH_PIPELINE_CACHES_RETURN_OFFSET);
    const uint8_t* const flush_pending_deletes =
        resolve_call(stop_offset + FLUSH_PENDING_DELETES_RETURN_OFFSET);
    if (wait_for_dispatch == nullptr || wait_for_rhi_thread == nullptr
        || wait_for_tasks == nullptr || flush_pipeline_caches == nullptr
        || flush_pending_deletes == nullptr) {
      renodx::utils::log::w(
          "fate-extra render_thread_stop: stop site targets are missing or outside .text; Skip Render Thread Stop unavailable.");
      return;
    }
    const std::size_t flush_offset = static_cast<std::size_t>(flush_pending_deletes - text.begin);
    if (text.size - flush_offset <= FLUSH_PENDING_DELETES_WAIT_RHI_THREAD_RETURN_OFFSET
        || resolve_call(flush_offset + FLUSH_PENDING_DELETES_WAIT_DISPATCH_RETURN_OFFSET) != wait_for_dispatch
        || resolve_call(flush_offset + FLUSH_PENDING_DELETES_WAIT_RHI_THREAD_RETURN_OFFSET) != wait_for_rhi_thread) {
      renodx::utils::log::w(
          "fate-extra render_thread_stop: FlushPendingDeletes inner waits do not match; Skip Render Thread Stop unavailable.");
      return;
    }
    const uint8_t* const create_rhi_fence = pattern_scan::FindUniquePattern(
        text.begin, text.size, CREATE_RHI_FENCE_PATTERN);
    if (create_rhi_fence == nullptr) {
      renodx::utils::log::w(
          "fate-extra render_thread_stop: CreateRhiFence pattern not found; Skip Render Thread Stop unavailable.");
      return;
    }
    state.wait_for_dispatch = reinterpret_cast<WaitForDispatch>(
        const_cast<uint8_t*>(wait_for_dispatch));
    state.wait_for_rhi_thread = reinterpret_cast<WaitForRhiThread>(
        const_cast<uint8_t*>(wait_for_rhi_thread));
    state.flush_pipeline_caches = reinterpret_cast<FlushPipelineCaches>(
        const_cast<uint8_t*>(flush_pipeline_caches));
    state.flush_pending_deletes = reinterpret_cast<FlushPendingDeletes>(
        const_cast<uint8_t*>(flush_pending_deletes));
    state.create_rhi_fence = reinterpret_cast<CreateRhiFence>(
        const_cast<uint8_t*>(create_rhi_fence));
    state.wait_for_dispatch_return = stop_match + WAIT_DISPATCH_RETURN_OFFSET;
    state.wait_for_rhi_thread_return = stop_match + WAIT_RHI_THREAD_RETURN_OFFSET;
    state.flush_pipeline_caches_return = stop_match + FLUSH_PIPELINE_CACHES_RETURN_OFFSET;
    state.flush_pending_deletes_return = stop_match + FLUSH_PENDING_DELETES_RETURN_OFFSET;
    state.flush_pending_deletes_wait_dispatch_return =
        flush_pending_deletes + FLUSH_PENDING_DELETES_WAIT_DISPATCH_RETURN_OFFSET;
    state.flush_pending_deletes_wait_rhi_thread_return =
        flush_pending_deletes + FLUSH_PENDING_DELETES_WAIT_RHI_THREAD_RETURN_OFFSET;
  }

  if (state.wait_for_dispatch == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.wait_for_dispatch, &HookWaitForDispatch),
        renodx::utils::detour::Function(&state.wait_for_rhi_thread, &HookWaitForRhiThread),
        renodx::utils::detour::Function(&state.flush_pipeline_caches, &HookFlushPipelineCaches),
        renodx::utils::detour::Function(&state.flush_pending_deletes, &HookFlushPendingDeletes),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.wait_for_dispatch = nullptr;
    state.wait_for_rhi_thread = nullptr;
    state.flush_pipeline_caches = nullptr;
    state.flush_pending_deletes = nullptr;
    state.create_rhi_fence = nullptr;
    state.wait_for_dispatch_return = nullptr;
    state.wait_for_rhi_thread_return = nullptr;
    state.flush_pipeline_caches_return = nullptr;
    state.flush_pending_deletes_return = nullptr;
    state.flush_pending_deletes_wait_dispatch_return = nullptr;
    state.flush_pending_deletes_wait_rhi_thread_return = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra render_thread_stop: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.wait_for_dispatch != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.wait_for_dispatch, &HookWaitForDispatch),
          renodx::utils::detour::Function(&state.wait_for_rhi_thread, &HookWaitForRhiThread),
          renodx::utils::detour::Function(&state.flush_pipeline_caches, &HookFlushPipelineCaches),
          renodx::utils::detour::Function(&state.flush_pending_deletes, &HookFlushPendingDeletes),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra render_thread_stop: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
  // The device is being destroyed, so drop a held fence without calling into the game.
  state.fence = nullptr;
  state.previous_complete = false;
  state.skipping = false;
  state.command_list = nullptr;
  state.passes_since_full = 0u;
  state.pipeline_created.store(false, std::memory_order_relaxed);
}

}  // namespace fate_extra::render_thread_stop
