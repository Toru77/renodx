#pragma once

#include <intrin.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <exception>
#include <string_view>
#include <utility>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::render_target_wait {

using namespace std::string_view_literals;

struct alignas(16) Pool {
  uint8_t reserved0[0x30];
  void* targets_data;
  int32_t targets_num;
  int32_t targets_max;
  uint8_t reserved1[0x18];
  void* fence;
};

struct State {
  using TransitionTargetsWritable = void(__fastcall*)(void* pool, void* command_list);
  using WaitForTransitionFence = void(__fastcall*)(void* pool);

  TransitionTargetsWritable transition_targets_writable = nullptr;
  WaitForTransitionFence wait_for_transition_fence = nullptr;
  const uint8_t* tidy_wait_return = nullptr;
  reshade::api::device* device = nullptr;
  std::array<Pool, 32> slots = {};
  uint32_t head = 0u;
  uint32_t count = 0u;
  bool deferring = false;
  bool installed = false;
  const uint8_t* transition_targets_writable_code = nullptr;
};
inline State state;

inline constexpr std::array<int, 50> TRANSITION_TARGETS_WRITABLE_PATTERN = {
    0x48, 0x8B, 0xC4, 0x55, 0x48, 0x8D, 0x68, 0xA1, 0x48, 0x81, 0xEC, 0xE0, 0x00, 0x00, 0x00, 0x48,
    0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0xF0, 0x48, 0x89, 0x78, 0xE8, 0x4C, 0x89, 0x60, 0xE0, 0x4C,
    0x89, 0x68, 0xD8, 0x4C, 0x8B, 0xEA, 0x4C, 0x89, 0x78, 0xC8, 0x4C, 0x8B, 0xF9, 0xE8, -1, -1, -1,
    -1,
};

inline constexpr std::array<int, 38> WAIT_FOR_TRANSITION_FENCE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48,
    0x83, 0x79, 0x58, 0x00, 0x48, 0x8B, 0xF1, 0x74, 0x2E, 0x48, 0x83, 0xC1, 0x58, 0xE8, -1, -1,
    -1, -1, 0x48, 0x8B, 0x4E, 0x58,
};

inline constexpr std::array<int, 24> TIDY_WAIT_CALL_SITE_PATTERN = {
    0x48, 0x8B, 0xCF, 0xE8, -1, -1, -1, -1, 0x44, 0x38, 0x77, 0x61, 0x74, 0x08, 0x44, 0x88,
    0x77, 0x61, 0xC6, 0x47, 0x69, 0x01, 0x65, 0x48,
};

inline constexpr std::array<pattern_scan::ByteCheck, 4> WAIT_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x38u, .bytes = "\xF0\x0F\xC1\x41\x48"sv},  // graph event reference count, shared with render_thread_stop
    pattern_scan::ByteCheck{.offset = 0x47u, .bytes = "\x8B\x46\x3C"sv},  // pending targets max
    pattern_scan::ByteCheck{.offset = 0x4Au, .bytes = "\x48\x8B\x5E\x30"sv},  // pending targets data
    pattern_scan::ByteCheck{.offset = 0x4Eu, .bytes = "\x8B\x7E\x38"sv},  // pending targets count
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> TRANSITION_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x1F1u, .bytes = "\x49\x83\xC7\x58"sv},  // transition fence field
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> EVENT_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x19u, .bytes = "\xF0\x48\x0F\xB1\x4A\x08"sv},  // graph event state
    pattern_scan::ByteCheck{.offset = 0x1Fu, .bytes = "\x48\xC1\xE8\x1A"sv},  // fence complete bit
};

inline bool IsFenceComplete(void* fence) {
  auto& value = *reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(fence) + 8u);
  const uint64_t state_value = std::atomic_ref<uint64_t>(value).load(std::memory_order_acquire);
  return (state_value & (uint64_t{1u} << 26)) != 0u;
}

inline void __fastcall HookTransitionTargetsWritable(void* pool, void* command_list) {
  auto* const pool_data = static_cast<Pool*>(pool);
  while (state.count > 0u) {
    auto& slot = state.slots[state.head];
    if (!IsFenceComplete(slot.fence)) break;
    state.wait_for_transition_fence(&slot);
    state.head = (state.head + 1u) % static_cast<uint32_t>(state.slots.size());
    --state.count;
  }

  if (options::skip_render_target_wait != 0.f
      && pool_data->fence != nullptr
      && !IsFenceComplete(pool_data->fence)
      && state.count < state.slots.size()) {
    auto& slot = state.slots[(state.head + state.count) % static_cast<uint32_t>(state.slots.size())];
    slot.fence = pool_data->fence;
    pool_data->fence = nullptr;
    std::swap(pool_data->targets_data, slot.targets_data);
    std::swap(pool_data->targets_num, slot.targets_num);
    std::swap(pool_data->targets_max, slot.targets_max);
    ++state.count;
    state.deferring = true;
  }

  state.transition_targets_writable(pool, command_list);
  state.deferring = false;
  if (pool_data->fence == nullptr && state.count > 0u) {
    for (uint32_t i = 0u; i < state.count; ++i) {
      auto& slot = state.slots[(state.head + i) % static_cast<uint32_t>(state.slots.size())];
      state.wait_for_transition_fence(&slot);
    }
    state.head = 0u;
    state.count = 0u;
  }
}

inline void __fastcall HookWaitForTransitionFence(void* pool) {
  auto* const pool_data = static_cast<Pool*>(pool);
  if (options::skip_render_target_wait != 0.f
      && reinterpret_cast<const uint8_t*>(_ReturnAddress()) == state.tidy_wait_return
      && pool_data->fence != nullptr
      && !IsFenceComplete(pool_data->fence)
      && state.count < state.slots.size()) {
    return;
  }
  if (!state.deferring) {
    for (uint32_t i = 0u; i < state.count; ++i) {
      auto& slot = state.slots[(state.head + i) % static_cast<uint32_t>(state.slots.size())];
      state.wait_for_transition_fence(&slot);
    }
    state.head = 0u;
    state.count = 0u;
  }
  state.wait_for_transition_fence(pool);
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra render_target_wait: main module .text section is unavailable; Skip Render Target Wait unavailable.");
      return;
    }
    const uint8_t* const transition_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, TRANSITION_TARGETS_WRITABLE_PATTERN);
    const uint8_t* const wait_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, WAIT_FOR_TRANSITION_FENCE_PATTERN);
    if (transition_match == nullptr || wait_match == nullptr) {
      renodx::utils::log::w("fate-extra render_target_wait: render target pool patterns not found; Skip Render Target Wait unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, wait_match, WAIT_CHECKS)
        || !pattern_scan::MatchesAll(text, transition_match, TRANSITION_CHECKS)) {
      renodx::utils::log::w("fate-extra render_target_wait: render target pool fields do not match; Skip Render Target Wait unavailable.");
      return;
    }
    const uint8_t* const event = pattern_scan::ResolveCall(text, wait_match + 0x1D);
    if (event == nullptr || !pattern_scan::MatchesAll(text, event, EVENT_CHECKS)) {
      renodx::utils::log::w("fate-extra render_target_wait: fence wait fields do not match; Skip Render Target Wait unavailable.");
      return;
    }
    if (pattern_scan::ResolveCall(text, transition_match + 0x2D) != wait_match) {
      renodx::utils::log::w("fate-extra render_target_wait: render target pool wait call does not match; Skip Render Target Wait unavailable.");
      return;
    }
    const uint8_t* const tidy_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, TIDY_WAIT_CALL_SITE_PATTERN);
    if (tidy_match == nullptr) {
      renodx::utils::log::w("fate-extra render_target_wait: render target pool tidy-up wait call site pattern not found; tidying waits cannot be skipped.");
    } else if (pattern_scan::ResolveCall(text, tidy_match + 3) != wait_match) {
      renodx::utils::log::w("fate-extra render_target_wait: render target pool tidy-up wait call does not match; tidying waits cannot be skipped.");
    } else {
      state.tidy_wait_return = tidy_match + 8;
    }
    state.transition_targets_writable = reinterpret_cast<State::TransitionTargetsWritable>(
        const_cast<uint8_t*>(transition_match));
    state.wait_for_transition_fence = reinterpret_cast<State::WaitForTransitionFence>(
        const_cast<uint8_t*>(wait_match));
    state.transition_targets_writable_code = transition_match;
  }

  if (state.transition_targets_writable == nullptr || state.wait_for_transition_fence == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(
            &state.transition_targets_writable, &HookTransitionTargetsWritable),
        renodx::utils::detour::Function(
            &state.wait_for_transition_fence, &HookWaitForTransitionFence),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.transition_targets_writable = nullptr;
    state.wait_for_transition_fence = nullptr;
    state.tidy_wait_return = nullptr;
    state.transition_targets_writable_code = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra render_target_wait: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.transition_targets_writable != nullptr && state.wait_for_transition_fence != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(
              &state.transition_targets_writable, &HookTransitionTargetsWritable),
          renodx::utils::detour::Function(
              &state.wait_for_transition_fence, &HookWaitForTransitionFence),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra render_target_wait: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
  state.head = 0u;
  state.count = 0u;
  state.deferring = false;
}

}  // namespace fate_extra::render_target_wait
