#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./profiling.hpp"
#endif

namespace fate_extra::material_updates {

template <typename T>
inline T ReadAt(const void* base, std::size_t offset) {
  T value = {};
  std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(T));
  return value;
}

inline const uint8_t* DecodeExpressionPointer(const void* expression_set, std::size_t field_offset) {
  const int64_t raw = ReadAt<int64_t>(expression_set, field_offset);
  if ((static_cast<uint64_t>(raw) & 1u) != 0u) {
    return static_cast<const uint8_t*>(expression_set) + field_offset
           + static_cast<intptr_t>(raw >> 1);
  }
  return reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(raw));
}

struct ParameterInfo {
  int32_t name_index = 0;
  int32_t unused = 0;
  int32_t name_number = 0;
  int32_t layer_index = 0;
  uint8_t association = 0;
  uint8_t reserved[3] = {};

  bool operator==(const ParameterInfo& other) const {
    return name_index == other.name_index
           && name_number == other.name_number
           && layer_index == other.layer_index
           && association == other.association;
  }
};
static_assert(offsetof(ParameterInfo, name_index) == 0x0);
static_assert(offsetof(ParameterInfo, unused) == 0x4);
static_assert(offsetof(ParameterInfo, name_number) == 0x8);
static_assert(offsetof(ParameterInfo, layer_index) == 0xC);
static_assert(offsetof(ParameterInfo, association) == 0x10);

struct SetCommand {
  void* proxy = nullptr;
  int32_t name_index = 0;
  int32_t name_number = 0;
  uint8_t association = 0;
  uint8_t reserved[3] = {};
  int32_t layer_index = 0;
};
static_assert(offsetof(SetCommand, proxy) == 0x0);
static_assert(offsetof(SetCommand, name_index) == 0x8);
static_assert(offsetof(SetCommand, name_number) == 0xC);
static_assert(offsetof(SetCommand, association) == 0x10);
static_assert(offsetof(SetCommand, layer_index) == 0x14);
static_assert(sizeof(SetCommand) == 0x18);

using SetParameter = void(__fastcall*)(const SetCommand*, void*);
using Invalidate = void(__fastcall*)(void*, bool);
using FillUniformBuffer = void(__fastcall*)(const void*, const void*, const void*, uint8_t*, int32_t);
using EvaluateExpression = void(__fastcall*)(const void*, const void*, void*, void*, float*);

struct State {
  SetParameter set_scalar = nullptr;
  SetParameter set_vector = nullptr;
  Invalidate invalidate = nullptr;
  FillUniformBuffer fill_uniform_buffer = nullptr;
  EvaluateExpression evaluate_expression = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline thread_local bool inside_setter = false;

struct ReplayState {
  bool active = false;
  bool failed = false;
  const uint8_t* bytes = nullptr;
  int32_t vector_count = 0;
  int32_t scalar_count = 0;
  int32_t call_index = 0;
};
inline thread_local ReplayState replay;

#ifdef FATE_EXTRA_TRACY
struct alignas(16) CheckScratchBlock {
  uint8_t bytes[16];
};
inline thread_local std::vector<CheckScratchBlock> check_scratch;
#endif

struct PendingParameter {
  ParameterInfo info = {};
  bool is_vector = false;
};

struct ProxyState {
  std::vector<PendingParameter> pending;
  bool other = false;
  uint64_t last_change = 0u;
};

struct CacheRecord {
  const void* expression_set = nullptr;
  const void* shader_map = nullptr;
  const void* uniform_buffer = nullptr;
  std::vector<uint8_t> bytes;
  uint64_t last_fill_tick = 0u;
};

struct Records {
  std::shared_mutex mutex;
  uint64_t tick = 0u;
  std::unordered_map<void*, ProxyState> proxies;
  std::unordered_map<const void*, CacheRecord> caches;
#ifdef FATE_EXTRA_TRACY
  uint32_t logged_check_failures = 0u;
#endif
};
inline Records records;

// Caller holds records.mutex.
inline void TrimRecords() {
  if (records.proxies.size() > 8192u || records.caches.size() > 8192u) {
    records.proxies.clear();
    records.caches.clear();
  }
}

inline void ClearRecords() {
  const std::unique_lock lock(records.mutex);
  if (!records.proxies.empty() || !records.caches.empty()) {
    records.proxies.clear();
    records.caches.clear();
  }
}

inline void RecordParameterSet(const SetCommand* set_command, bool is_vector) {
  if (set_command == nullptr) return;
  SetCommand command = {};
  std::memcpy(&command, set_command, sizeof(command));
  const PendingParameter parameter = {
      .info =
          {
              .name_index = command.name_index,
              .unused = 0,
              .name_number = command.name_number,
              .layer_index = command.layer_index,
              .association = command.association,
          },
      .is_vector = is_vector,
  };
  const std::unique_lock lock(records.mutex);
  auto& proxy_state = records.proxies[command.proxy];
  proxy_state.last_change = ++records.tick;
  bool duplicate = false;
  for (const auto& entry : proxy_state.pending) {
    if (entry.is_vector == parameter.is_vector && entry.info == parameter.info) {
      duplicate = true;
      break;
    }
  }
  if (!duplicate) {
    if (proxy_state.pending.size() < 64u) {
      proxy_state.pending.push_back(parameter);
    } else {
      proxy_state.other = true;
    }
  }
  TrimRecords();
}

inline void __fastcall HookSetScalar(const SetCommand* command, void* command_list) {
  if (options::fast_material_updates == 0.f) {
    ClearRecords();
    state.set_scalar(command, command_list);
    return;
  }
  RecordParameterSet(command, false);
  inside_setter = true;
  state.set_scalar(command, command_list);
  inside_setter = false;
}

inline void __fastcall HookSetVector(const SetCommand* command, void* command_list) {
  if (options::fast_material_updates == 0.f) {
    ClearRecords();
    state.set_vector(command, command_list);
    return;
  }
  RecordParameterSet(command, true);
  inside_setter = true;
  state.set_vector(command, command_list);
  inside_setter = false;
}

inline void __fastcall HookInvalidate(void* proxy, bool recreate) {
  if (options::fast_material_updates == 0.f) {
    ClearRecords();
    state.invalidate(proxy, recreate);
    return;
  }
  if (!inside_setter) {
    const std::unique_lock lock(records.mutex);
    auto& proxy_state = records.proxies[proxy];
    proxy_state.last_change = ++records.tick;
    proxy_state.other = true;
    TrimRecords();
  }
  state.invalidate(proxy, recreate);
}

inline void __fastcall HookEvaluateExpression(
    const void* expression_set, const void* context, void* stack, void* data, float* result) {
  if (!replay.active) {
    state.evaluate_expression(expression_set, context, stack, data, result);
    return;
  }
  const int64_t expected_calls =
      static_cast<int64_t>(replay.vector_count) + replay.scalar_count;
  if (static_cast<int64_t>(replay.call_index) >= expected_calls) {
    replay.failed = true;
    state.evaluate_expression(expression_set, context, stack, data, result);
    return;
  }
  if (replay.call_index < replay.vector_count) {
    std::memcpy(result, replay.bytes + static_cast<std::size_t>(replay.call_index) * 16u, 16u);
  } else {
    const std::size_t scalar_offset =
        static_cast<std::size_t>(replay.vector_count) * 16u
        + static_cast<std::size_t>(replay.call_index - replay.vector_count) * 4u;
    std::memcpy(result, replay.bytes + scalar_offset, 4u);
  }
  ++replay.call_index;
}

inline void __fastcall HookFillUniformBuffer(
    const void* expression_set, const void* context, const void* cache,
    uint8_t* buffer, int32_t size) {
#ifdef FATE_EXTRA_TRACY
  const auto start = std::chrono::steady_clock::now();
  bool redone = false;
  bool check_failed = false;
  double check_ms = 0.0;
  int32_t pending_name_index = 0;
  bool had_record = false;
  bool unchanged = false;
#endif
  bool reuse = false;

  if (options::fast_material_updates == 0.f) {
    ClearRecords();
    state.fill_uniform_buffer(expression_set, context, cache, buffer, size);
  } else {
    void* proxy = nullptr;
    const void* uniform_buffer = nullptr;
    const void* shader_map = nullptr;
    uint64_t fill_tick = 0u;
    std::vector<uint8_t> previous_bytes;
    int32_t vector_expression_count = 0;
    int32_t scalar_expression_count = 0;
    std::size_t numeric_size = 0u;
    if (cache != nullptr && context != nullptr) {
      uniform_buffer = ReadAt<const void*>(cache, 0x0);
      shader_map = ReadAt<const void*>(cache, 0x50);
      proxy = ReadAt<void*>(context, 0x0);
      const std::unique_lock lock(records.mutex);
      fill_tick = records.tick;
      const auto cache_it = records.caches.find(cache);
      const void* record_expression_set = nullptr;
      const void* record_shader_map = nullptr;
      const void* record_uniform_buffer = nullptr;
      uint64_t record_last_fill_tick = 0u;
      bool has_record = false;
      if (cache_it != records.caches.end()) {
        has_record = true;
        record_expression_set = cache_it->second.expression_set;
        record_shader_map = cache_it->second.shader_map;
        record_uniform_buffer = cache_it->second.uniform_buffer;
        record_last_fill_tick = cache_it->second.last_fill_tick;
        previous_bytes = std::move(cache_it->second.bytes);
      }
#ifdef FATE_EXTRA_TRACY
      had_record = has_record;
#endif
      ProxyState* proxy_state = nullptr;
      if (proxy != nullptr) {
        const auto proxy_it = records.proxies.find(proxy);
        if (proxy_it != records.proxies.end()) {
          proxy_state = &proxy_it->second;
        }
      }
      if (has_record && size > 0 && buffer != nullptr
          && previous_bytes.size() == static_cast<std::size_t>(size)
          && uniform_buffer != nullptr && record_uniform_buffer == uniform_buffer
          && record_expression_set == expression_set && record_shader_map == shader_map
          && expression_set != nullptr
          && ReadAt<int32_t>(expression_set, 0x88) == 0
          && ReadAt<int32_t>(expression_set, 0xC8) == 0
          && proxy_state != nullptr && !proxy_state->other && !proxy_state->pending.empty()) {
        vector_expression_count = ReadAt<int32_t>(expression_set, 0x08);
        scalar_expression_count = ReadAt<int32_t>(expression_set, 0x18);
        const int64_t computed_size =
            static_cast<int64_t>(vector_expression_count) * 16
            + static_cast<int64_t>(scalar_expression_count) * 4;
        if (vector_expression_count >= 0 && scalar_expression_count >= 0
            && computed_size > 0 && computed_size <= static_cast<int64_t>(size)) {
          numeric_size = static_cast<std::size_t>(computed_size);
          const uintptr_t module_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
          const uintptr_t material_instance_vtable =
              module_base != 0u ? module_base + 0x5222C40u : 0u;
          const void* const proxy_vtable = ReadAt<const void*>(proxy, 0x0);
          bool candidate = material_instance_vtable != 0u
                           && reinterpret_cast<uintptr_t>(proxy_vtable) == material_instance_vtable;
          if (candidate) {
            void* parent = ReadAt<void*>(proxy, 0x90);
            int32_t steps = 0;
            while (parent != nullptr) {
              if (steps >= 16) {
                candidate = false;
                break;
              }
              ++steps;
              const auto parent_it = records.proxies.find(parent);
              if (parent_it != records.proxies.end()
                  && parent_it->second.last_change > record_last_fill_tick) {
                candidate = false;
                break;
              }
              const void* const parent_vtable = ReadAt<const void*>(parent, 0x0);
              if (reinterpret_cast<uintptr_t>(parent_vtable) != material_instance_vtable) break;
              parent = ReadAt<void*>(parent, 0x90);
            }
          }
          if (candidate) {
            const uint8_t* const scalar_table = DecodeExpressionPointer(expression_set, 0x20);
            const int32_t scalar_table_count = ReadAt<int32_t>(expression_set, 0x28);
            const uint8_t* const vector_table = DecodeExpressionPointer(expression_set, 0x30);
            const int32_t vector_table_count = ReadAt<int32_t>(expression_set, 0x38);
            for (const auto& parameter : proxy_state->pending) {
              bool found = false;
              if (parameter.is_vector) {
                if (vector_table != nullptr) {
                  for (int32_t i = 0; i < vector_table_count; ++i) {
                    const ParameterInfo entry = ReadAt<ParameterInfo>(
                        vector_table, static_cast<std::size_t>(i) * 0x24u);
                    if (entry.name_index == parameter.info.name_index && entry == parameter.info) {
                      found = true;
                      break;
                    }
                  }
                }
              } else if (scalar_table != nullptr) {
                for (int32_t i = 0; i < scalar_table_count; ++i) {
                  const ParameterInfo entry = ReadAt<ParameterInfo>(
                      scalar_table, static_cast<std::size_t>(i) * 0x18u);
                  if (entry.name_index == parameter.info.name_index && entry == parameter.info) {
                    found = true;
                    break;
                  }
                }
              }
              if (found) {
                candidate = false;
                break;
              }
            }
          }
          reuse = candidate;
        }
      }
#ifdef FATE_EXTRA_TRACY
      if (proxy_state != nullptr && !proxy_state->pending.empty()) {
        pending_name_index = proxy_state->pending.front().info.name_index;
      }
#endif
      if (proxy_state != nullptr) {
        proxy_state->pending.clear();
        proxy_state->other = false;
      }
    }

    if (size > 0 && buffer != nullptr) {
      std::memset(buffer, 0, static_cast<std::size_t>(size));
    }

    if (reuse) {
      replay.active = true;
      replay.failed = false;
      replay.bytes = previous_bytes.data();
      replay.vector_count = vector_expression_count;
      replay.scalar_count = scalar_expression_count;
      replay.call_index = 0;
      {
        struct ReplayGuard {
          ~ReplayGuard() { replay.active = false; }
        } replay_guard;
        state.fill_uniform_buffer(expression_set, context, cache, buffer, size);
      }
      replay.active = false;
      const int64_t expected_calls =
          static_cast<int64_t>(vector_expression_count) + scalar_expression_count;
      const bool padding_changed =
          numeric_size < static_cast<std::size_t>(size)
          && std::memcmp(buffer + numeric_size, previous_bytes.data() + numeric_size,
                         static_cast<std::size_t>(size) - numeric_size) != 0;
      if (replay.failed || static_cast<int64_t>(replay.call_index) != expected_calls || padding_changed) {
        std::memset(buffer, 0, static_cast<std::size_t>(size));
        state.fill_uniform_buffer(expression_set, context, cache, buffer, size);
#ifdef FATE_EXTRA_TRACY
        redone = true;
#endif
      }
    } else {
      state.fill_uniform_buffer(expression_set, context, cache, buffer, size);
    }

#ifdef FATE_EXTRA_TRACY
    if (reuse && !redone && options::check_material_updates != 0.f) {
      const auto check_start = std::chrono::steady_clock::now();
      const std::size_t check_size = static_cast<std::size_t>(size);
      const std::size_t needed_blocks = (check_size + 15u) / 16u;
      if (needed_blocks > check_scratch.size()) {
        check_scratch.resize(needed_blocks);
      }
      uint8_t* const scratch = reinterpret_cast<uint8_t*>(check_scratch.data());
      std::memset(scratch, 0, check_size);
      state.fill_uniform_buffer(expression_set, context, cache, scratch, size);
      if (std::memcmp(buffer, scratch, check_size) != 0) {
        check_failed = true;
        std::size_t diff_offset = 0u;
        while (diff_offset < check_size && buffer[diff_offset] == scratch[diff_offset]) {
          ++diff_offset;
        }
        uint32_t old_value = 0u;
        uint32_t new_value = 0u;
        const std::size_t copy_size = std::min<std::size_t>(4u, check_size - diff_offset);
        std::memcpy(&old_value, buffer + diff_offset, copy_size);
        std::memcpy(&new_value, scratch + diff_offset, copy_size);
        std::memcpy(buffer, scratch, check_size);
        bool log_failure = false;
        {
          const std::unique_lock lock(records.mutex);
          if (records.logged_check_failures < 40u) {
            ++records.logged_check_failures;
            log_failure = true;
          }
        }
        if (log_failure) {
          renodx::utils::log::w(renodx::utils::log::BuildString(
              "fate-extra material_updates: check failed proxy=",
              renodx::utils::log::AsPtr(proxy),
              " size=", size,
              " numeric_size=", numeric_size,
              " offset=", diff_offset,
              " old=", renodx::utils::log::AsHex(old_value),
              " new=", renodx::utils::log::AsHex(new_value),
              " name_index=", pending_name_index));
        }
      }
      check_ms = std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - check_start).count();
    }
#endif

    if (cache != nullptr && context != nullptr) {
      const std::unique_lock lock(records.mutex);
      auto& record = records.caches[cache];
      record.expression_set = expression_set;
      record.shader_map = shader_map;
      record.uniform_buffer = uniform_buffer;
      const std::size_t byte_count = size > 0 ? static_cast<std::size_t>(size) : 0u;
#ifdef FATE_EXTRA_TRACY
      unchanged = had_record && byte_count == previous_bytes.size()
                  && (byte_count == 0u
                      || (buffer != nullptr
                          && std::memcmp(buffer, previous_bytes.data(), byte_count) == 0));
#endif
      previous_bytes.resize(byte_count);
      if (byte_count > 0u && buffer != nullptr) {
        std::memcpy(previous_bytes.data(), buffer, byte_count);
      }
      record.bytes = std::move(previous_bytes);
      record.last_fill_tick = fill_tick;
      TrimRecords();
    }
  }

#ifdef FATE_EXTRA_TRACY
  const double total_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  {
    const std::unique_lock lock(profiling::frame_stats.mutex);
    auto& values = profiling::frame_stats.values;
    values.material_updates += 1u;
    if (!had_record) {
      values.material_updates_first_time += 1u;
    }
    if (unchanged) {
      values.material_updates_unchanged += 1u;
    }
    if (!profiling::frame_stats.material_update_caches.insert(cache).second) {
      values.material_updates_repeated += 1u;
      values.material_update_repeated_ms += total_ms - check_ms;
    }
    if (reuse) {
      values.material_updates_reused += 1u;
    }
    if (redone) {
      values.material_updates_redone += 1u;
    }
    if (check_failed) {
      values.material_updates_check_failed += 1u;
    }
    values.material_update_ms += total_ms - check_ms;
    values.material_update_check_ms += check_ms;
  }
#endif
}

inline constexpr std::array<int, 30> SET_SCALAR_PATTERN = {
    0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x5B, 0x18, 0x49, 0x89, 0x6B, 0x20, 0x56, 0x57, 0x41, 0x54, 0x41,
    0x55, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x44, 0x8B, 0x61, 0x08, 0x4C, 0x8B, 0xF9,
};

inline constexpr std::array<int, 73> SET_VECTOR_PATTERN = {
    0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x5B, 0x10, 0x49, 0x89, 0x6B, 0x18, 0x49, 0x89, 0x73, 0x20, 0x57,
    0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x44, 0x8B, 0x61, 0x08,
    0x4C, 0x8B, 0xF9, 0x44, 0x8B, 0x69, 0x0C, 0x8B, 0x41, 0x14, 0x45, 0x89, 0x63, 0x98, 0x45, 0x89,
    0x63, 0x9C, 0x45, 0x89, 0x6B, 0xA0, 0x41, 0x89, 0x43, 0x08, 0x48, 0x8B, 0x39, 0x0F, 0xB6, 0x59,
    0x10, 0x89, 0x44, 0x24, 0x2C, 0x88, 0x5C, 0x24, 0x30,
};

inline constexpr std::array<int, 39> INVALIDATE_PATTERN = {
    0x48, 0x89, 0x6C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41,
    0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x20, 0xF6, 0x81, 0x8C, 0x00, 0x00, 0x00, 0x08, 0x44, 0x0F,
    0xB6, 0xF2, 0x48, 0x8B, 0xF9, 0x74, 0x1C,
};

inline constexpr std::array<int, 61> FILL_UNIFORM_BUFFER_PATTERN = {
    0x4C, 0x8B, 0xDC, 0x55, 0x53, 0x49, 0x8D, 0xAB, 0x98, 0xF9, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0x58,
    0x07, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x85,
    0x10, 0x06, 0x00, 0x00, 0x83, 0xB9, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x49, 0x8B, 0xC0, 0x48, 0x89,
    0x45, 0xB8, 0x49, 0x8B, 0xD9, 0x4C, 0x8B, 0xC2, 0x48, 0x89, 0x54, 0x24, 0x30,
};

inline constexpr std::array<int, 20> EVALUATE_EXPRESSION_PATTERN = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x50, 0x10, 0x48, 0x89, 0x48, 0x08, 0x55, 0x57, 0x48, 0x8D, 0xA8,
    0xD8, 0xFE, 0xFF, 0xFF,
};

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra material_updates: main module .text section is unavailable; Fast Material Updates unavailable.");
      return;
    }
    const uint8_t* const set_scalar_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, SET_SCALAR_PATTERN);
    const uint8_t* const set_vector_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, SET_VECTOR_PATTERN);
    const uint8_t* const invalidate_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, INVALIDATE_PATTERN);
    const uint8_t* const fill_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, FILL_UNIFORM_BUFFER_PATTERN);
    const uint8_t* const evaluate_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, EVALUATE_EXPRESSION_PATTERN);
    if (set_scalar_match == nullptr || set_vector_match == nullptr
        || invalidate_match == nullptr || fill_match == nullptr || evaluate_match == nullptr) {
      renodx::utils::log::w("fate-extra material_updates: material update patterns not found; Fast Material Updates unavailable.");
      return;
    }
    const intptr_t fill_offset = static_cast<intptr_t>(fill_match - text.begin);
    const intptr_t evaluate_offset = static_cast<intptr_t>(evaluate_match - text.begin);
    const auto calls_evaluate = [&](intptr_t call_offset) {
      const intptr_t offset = fill_offset + call_offset;
      if (offset < 0 || static_cast<std::size_t>(offset) + 5u > text.size) return false;
      if (text.begin[offset] != 0xE8) return false;
      int32_t displacement = 0;
      std::memcpy(&displacement, text.begin + offset + 1, sizeof(displacement));
      return offset + 5 + displacement == evaluate_offset;
    };
    if (!calls_evaluate(0x2ED) || !calls_evaluate(0x38F)) {
      renodx::utils::log::w("fate-extra material_updates: EvaluateExpression call sites do not match; Fast Material Updates unavailable.");
      return;
    }
    state.set_scalar =
        reinterpret_cast<SetParameter>(const_cast<uint8_t*>(set_scalar_match));
    state.set_vector =
        reinterpret_cast<SetParameter>(const_cast<uint8_t*>(set_vector_match));
    state.invalidate =
        reinterpret_cast<Invalidate>(const_cast<uint8_t*>(invalidate_match));
    state.fill_uniform_buffer =
        reinterpret_cast<FillUniformBuffer>(const_cast<uint8_t*>(fill_match));
    state.evaluate_expression =
        reinterpret_cast<EvaluateExpression>(const_cast<uint8_t*>(evaluate_match));
  }

  if (state.set_scalar == nullptr || state.set_vector == nullptr
      || state.invalidate == nullptr || state.fill_uniform_buffer == nullptr
      || state.evaluate_expression == nullptr) {
    return;
  }
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.set_scalar, &HookSetScalar),
        renodx::utils::detour::Function(&state.set_vector, &HookSetVector),
        renodx::utils::detour::Function(&state.invalidate, &HookInvalidate),
        renodx::utils::detour::Function(&state.fill_uniform_buffer, &HookFillUniformBuffer),
        renodx::utils::detour::Function(&state.evaluate_expression, &HookEvaluateExpression),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.set_scalar = nullptr;
    state.set_vector = nullptr;
    state.invalidate = nullptr;
    state.fill_uniform_buffer = nullptr;
    state.evaluate_expression = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra material_updates: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.set_scalar != nullptr && state.set_vector != nullptr
        && state.invalidate != nullptr && state.fill_uniform_buffer != nullptr
        && state.evaluate_expression != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.set_scalar, &HookSetScalar),
          renodx::utils::detour::Function(&state.set_vector, &HookSetVector),
          renodx::utils::detour::Function(&state.invalidate, &HookInvalidate),
          renodx::utils::detour::Function(&state.fill_uniform_buffer, &HookFillUniformBuffer),
          renodx::utils::detour::Function(&state.evaluate_expression, &HookEvaluateExpression),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra material_updates: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
  // Parameter changes while the hooks are absent are not recorded, so stale records must not be reused.
  ClearRecords();
}

}  // namespace fate_extra::material_updates
