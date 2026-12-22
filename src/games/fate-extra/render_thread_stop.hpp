#pragma once

#include <intrin.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./render_target_wait.hpp"

namespace fate_extra::render_thread_stop {

using namespace std::string_view_literals;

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

inline constexpr std::array<int, 68> RENDER_THREAD_STOP_PATTERN = {
    0x49, 0x8B, 0xCC, 0xE8, -1, -1, -1, -1,
    0x49, 0x8B, 0xCC, 0xE8, -1, -1, -1, -1,
    0xB2, 0x01,
    0x49, 0x8B, 0xCC, 0xE8, -1, -1, -1, -1,
    0xE8, -1, -1, -1, -1,
    0x33, 0xC9,
    0xE8, -1, -1, -1, -1,
    0x8B, 0xD3,
    0x48, 0x8D, 0x0D, -1, -1, -1, -1,
    0xE8, -1, -1, -1, -1,
    0x48, 0x8D, 0x0D, -1, -1, -1, -1,
    0xE8, -1, -1, -1, -1,
    0x49, 0x8B, 0x55, 0x08,
};

// Command list state; extended with neighbouring instructions.
inline constexpr std::array<int, 42> CREATE_RHI_FENCE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x80,
    0x3D, -1, -1, -1, -1, 0x00, 0x41, 0x0F, 0xB6, 0xE8, 0x48, 0x8B, 0xDA, 0x48, 0x8B, 0xF1, 0x0F,
    0x84, -1, -1, -1, -1, 0x4C, 0x8B, 0x49, 0x30,
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> CREATE_RHI_FENCE_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0xD2u, .bytes = "\x48\x89\x03"sv},  // returned fence reference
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
  render_target_wait::Pool pool = {};
  pool.fence = state.fence;
  render_target_wait::state.wait_for_transition_fence(&pool);
  state.fence = nullptr;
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
    return;
  }

  state.skipping = false;
  state.pipeline_created.exchange(false, std::memory_order_acq_rel);
  state.wait_for_dispatch(command_list);
  state.passes_since_full = 0u;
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

  state.wait_for_rhi_thread(command_list);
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
  // render_target_wait proved the shared fence reference count before hooking WAIT.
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
    const uint8_t* const wait_for_dispatch = pattern_scan::ResolveCall(
        text, stop_match + WAIT_DISPATCH_RETURN_OFFSET - 5u);
    const uint8_t* const wait_for_rhi_thread = pattern_scan::ResolveCall(
        text, stop_match + WAIT_RHI_THREAD_RETURN_OFFSET - 5u);
    const uint8_t* const wait_for_tasks = pattern_scan::ResolveCall(
        text, stop_match + WAIT_TASKS_RETURN_OFFSET - 5u);
    const uint8_t* const flush_pipeline_caches = pattern_scan::ResolveCall(
        text, stop_match + FLUSH_PIPELINE_CACHES_RETURN_OFFSET - 5u);
    const uint8_t* const flush_pending_deletes = pattern_scan::ResolveCall(
        text, stop_match + FLUSH_PENDING_DELETES_RETURN_OFFSET - 5u);
    if (wait_for_dispatch == nullptr || wait_for_rhi_thread == nullptr
        || wait_for_tasks == nullptr || flush_pipeline_caches == nullptr
        || flush_pending_deletes == nullptr) {
      renodx::utils::log::w(
          "fate-extra render_thread_stop: stop site targets are missing or outside .text; Skip Render Thread Stop unavailable.");
      return;
    }
    if (pattern_scan::ResolveCall(
            text, flush_pending_deletes + FLUSH_PENDING_DELETES_WAIT_DISPATCH_RETURN_OFFSET - 5u)
            != wait_for_dispatch
        || pattern_scan::ResolveCall(
               text, flush_pending_deletes + FLUSH_PENDING_DELETES_WAIT_RHI_THREAD_RETURN_OFFSET - 5u)
               != wait_for_rhi_thread) {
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
    if (!pattern_scan::MatchesAll(text, create_rhi_fence, CREATE_RHI_FENCE_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra render_thread_stop: CreateRhiFence fields do not match; Skip Render Thread Stop unavailable.");
      return;
    }
    const uint8_t* const transition_code = render_target_wait::state.transition_targets_writable_code;
    if (transition_code == nullptr
        || pattern_scan::ResolveCall(text, transition_code + 0x1EC) != create_rhi_fence) {
      renodx::utils::log::w(
          "fate-extra render_thread_stop: transition fence call does not match; Skip Render Thread Stop unavailable.");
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
