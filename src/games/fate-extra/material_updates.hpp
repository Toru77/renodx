#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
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

namespace fate_extra::material_updates {

inline constexpr int32_t MAX_EXPRESSION_COUNT = 4096;
inline constexpr int32_t MAX_PROGRAM_BYTES = 1024 * 1024;
inline constexpr std::size_t DIRTY_WORD_COUNT =
    (static_cast<std::size_t>(MAX_EXPRESSION_COUNT) * 2u + 63u) / 64u;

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
  const uint64_t* dirty = nullptr;
  int32_t vector_count = 0;
  int32_t scalar_count = 0;
  int32_t call_index = 0;
};
inline thread_local ReplayState replay;

struct PendingParameter {
  ParameterInfo info = {};
  bool is_vector = false;
};

#ifdef FATE_EXTRA_TRACY
struct alignas(16) CheckBlock {
  uint8_t bytes[16] = {};
};
#endif

struct FillThreadState {
  std::array<uint64_t, DIRTY_WORD_COUNT> dirty = {};
#ifdef FATE_EXTRA_TRACY
  std::array<int32_t, 64> pending_name_indices = {};
  int32_t pending_name_count = 0;
  std::vector<CheckBlock> check_storage;
  uint64_t check_counter = 0u;
#endif
};
inline thread_local FillThreadState fill_thread;

#ifdef FATE_EXTRA_TRACY
inline std::atomic<uint64_t> material_fills = 0u;
inline std::atomic<uint64_t> material_fills_reused = 0u;
inline std::atomic<uint64_t> material_values_evaluated = 0u;
inline std::atomic<uint64_t> material_values_copied = 0u;
inline std::atomic<uint64_t> material_reuse_mismatches = 0u;
#endif

struct ProxyState {
  std::vector<PendingParameter> pending;
  bool other = false;
  uint64_t last_change = 0u;
  uint64_t cleared_tick = 0u;
};

struct ExpressionDependencies {
  int32_t vector_expression_count = 0;
  int32_t scalar_expression_count = 0;
  int32_t scalar_table_count = 0;
  int32_t vector_table_count = 0;
  std::vector<uint8_t> source;
  std::vector<uint64_t> always;
  std::vector<uint32_t> scalar_offsets;
  std::vector<uint32_t> vector_offsets;
  std::vector<uint32_t> expression_indices;
};

struct ExpressionSetView {
  int32_t vector_expression_count = 0;
  int32_t scalar_expression_count = 0;
  int32_t scalar_table_count = 0;
  int32_t vector_table_count = 0;
  int32_t program_byte_count = 0;
  const uint8_t* vector_headers = nullptr;
  const uint8_t* scalar_headers = nullptr;
  const uint8_t* scalar_table = nullptr;
  const uint8_t* vector_table = nullptr;
  const uint8_t* program_bytes = nullptr;
};

struct CacheRecord {
  const void* expression_set = nullptr;
  const void* shader_map = nullptr;
  const void* uniform_buffer = nullptr;
  std::vector<uint8_t> bytes;
  uint64_t last_fill_tick = 0u;
  std::shared_ptr<const ExpressionDependencies> dependencies;
};

struct Records {
  std::shared_mutex mutex;
  uint64_t tick = 0u;
  std::unordered_map<void*, ProxyState> proxies;
  std::unordered_map<const void*, CacheRecord> caches;
  std::unordered_map<const void*, std::shared_ptr<const ExpressionDependencies>> dependencies;
};
inline Records records;

// Caller holds records.mutex.
inline void TrimRecords() {
  if (records.proxies.size() > 8192u || records.caches.size() > 8192u
      || records.dependencies.size() > 4096u) {
    records.proxies.clear();
    records.caches.clear();
    records.dependencies.clear();
  }
}

inline void ClearRecords() {
  const std::unique_lock lock(records.mutex);
  if (!records.proxies.empty() || !records.caches.empty() || !records.dependencies.empty()) {
    records.proxies.clear();
    records.caches.clear();
    records.dependencies.clear();
  }
}

// Caller holds records.mutex.
inline std::shared_ptr<const ExpressionDependencies> BuildDependencies(const ExpressionSetView& view) {
  auto built = std::make_shared<ExpressionDependencies>();
  built->vector_expression_count = view.vector_expression_count;
  built->scalar_expression_count = view.scalar_expression_count;
  built->scalar_table_count = view.scalar_table_count;
  built->vector_table_count = view.vector_table_count;
  const std::size_t vector_header_bytes = static_cast<std::size_t>(view.vector_expression_count) * 8u;
  const std::size_t scalar_header_bytes = static_cast<std::size_t>(view.scalar_expression_count) * 8u;
  const std::size_t program_bytes_count = static_cast<std::size_t>(view.program_byte_count);
  built->source.resize(vector_header_bytes + scalar_header_bytes + program_bytes_count);
  if (vector_header_bytes > 0u) {
    std::memcpy(built->source.data(), view.vector_headers, vector_header_bytes);
  }
  if (scalar_header_bytes > 0u) {
    std::memcpy(built->source.data() + vector_header_bytes, view.scalar_headers,
                scalar_header_bytes);
  }
  if (program_bytes_count > 0u) {
    std::memcpy(built->source.data() + vector_header_bytes + scalar_header_bytes,
                view.program_bytes, program_bytes_count);
  }
  const int32_t total_expressions = view.vector_expression_count + view.scalar_expression_count;
  const std::size_t word_count = (static_cast<std::size_t>(total_expressions) + 63u) / 64u;
  built->always.assign(word_count, 0u);
  std::vector<uint32_t> scalar_counts(static_cast<std::size_t>(view.scalar_table_count), 0u);
  std::vector<uint32_t> vector_counts(static_cast<std::size_t>(view.vector_table_count), 0u);
  std::vector<std::pair<uint32_t, uint32_t>> scalar_pairs;
  std::vector<std::pair<uint32_t, uint32_t>> vector_pairs;
  std::vector<uint64_t> scalar_seen(
      (static_cast<std::size_t>(view.scalar_table_count) + 63u) / 64u, 0u);
  std::vector<uint64_t> vector_seen(
      (static_cast<std::size_t>(view.vector_table_count) + 63u) / 64u, 0u);
  std::vector<uint32_t> expression_scalar_parameters;
  std::vector<uint32_t> expression_vector_parameters;
  for (int32_t kind = 0; kind < 2; ++kind) {
    const bool scalar_kind = kind == 1;
    const int32_t expression_count =
        scalar_kind ? view.scalar_expression_count : view.vector_expression_count;
    const uint8_t* const headers =
        scalar_kind ? view.scalar_headers : view.vector_headers;
    const uint32_t expression_base =
        scalar_kind ? static_cast<uint32_t>(view.vector_expression_count) : 0u;
    for (int32_t expression = 0; expression < expression_count; ++expression) {
      std::fill(scalar_seen.begin(), scalar_seen.end(), 0u);
      std::fill(vector_seen.begin(), vector_seen.end(), 0u);
      expression_scalar_parameters.clear();
      expression_vector_parameters.clear();
      const std::size_t header_offset = static_cast<std::size_t>(expression) * 8u;
      const uint32_t program_offset = ReadAt<uint32_t>(headers, header_offset);
      const uint32_t program_size = ReadAt<uint32_t>(headers, header_offset + 4u);
      const uint32_t expression_index = expression_base + static_cast<uint32_t>(expression);
      bool expression_always = false;
      if (static_cast<uint64_t>(program_offset)
              > static_cast<uint64_t>(view.program_byte_count)
          || static_cast<uint64_t>(program_size)
                 > static_cast<uint64_t>(view.program_byte_count)
                       - static_cast<uint64_t>(program_offset)) {
        expression_always = true;
      } else if (program_size > 0u) {
        const uint8_t* cursor = view.program_bytes + program_offset;
        const uint8_t* const end = cursor + program_size;
        while (cursor < end && !expression_always) {
          const uint8_t opcode = *cursor++;
          uint32_t operand_size = 0u;
          switch (opcode) {
            case 1:
            case 5: case 6: case 7: case 8: case 9: case 10: case 11:
            case 12: case 13: case 14: case 15: case 16: case 17: case 18: case 19:
            case 22:
            case 24: case 25: case 26: case 27: case 28: case 29: case 30:
            case 31: case 32: case 33: case 34:
              operand_size = 0u;
              break;
            case 2:
              operand_size = 16u;
              break;
            case 3:
            case 4:
              operand_size = 2u;
              break;
            case 20:
            case 21:
              operand_size = 1u;
              break;
            case 35:
              operand_size = 5u;
              break;
            case 36:
              operand_size = 1u;
              break;
            default:
              expression_always = true;
              break;
          }
          if (expression_always) break;
          if (static_cast<std::size_t>(end - cursor) < operand_size) {
            expression_always = true;
            break;
          }
          if (opcode == 3 || opcode == 4) {
            uint16_t parameter_index = 0u;
            std::memcpy(&parameter_index, cursor, sizeof(parameter_index));
            const int32_t table_count =
                opcode == 3 ? view.scalar_table_count : view.vector_table_count;
            if (static_cast<int32_t>(parameter_index) >= table_count) {
              expression_always = true;
              break;
            }
            auto& seen = opcode == 3 ? scalar_seen : vector_seen;
            const std::size_t word = static_cast<std::size_t>(parameter_index) >> 6;
            const uint64_t bit = uint64_t{1} << (parameter_index & 63u);
            if ((seen[word] & bit) == 0u) {
              seen[word] |= bit;
              if (opcode == 3) {
                expression_scalar_parameters.push_back(parameter_index);
              } else {
                expression_vector_parameters.push_back(parameter_index);
              }
            }
          }
          cursor += operand_size;
        }
      }
      if (expression_always) {
        built->always[expression_index >> 6] |= uint64_t{1} << (expression_index & 63u);
      } else {
        for (const uint32_t parameter_index : expression_scalar_parameters) {
          ++scalar_counts[parameter_index];
          scalar_pairs.emplace_back(parameter_index, expression_index);
        }
        for (const uint32_t parameter_index : expression_vector_parameters) {
          ++vector_counts[parameter_index];
          vector_pairs.emplace_back(parameter_index, expression_index);
        }
      }
    }
  }
  built->scalar_offsets.assign(static_cast<std::size_t>(view.scalar_table_count) + 1u, 0u);
  built->vector_offsets.assign(static_cast<std::size_t>(view.vector_table_count) + 1u, 0u);
  for (int32_t i = 0; i < view.scalar_table_count; ++i) {
    built->scalar_offsets[static_cast<std::size_t>(i) + 1u] =
        built->scalar_offsets[static_cast<std::size_t>(i)]
        + scalar_counts[static_cast<std::size_t>(i)];
  }
  for (int32_t i = 0; i < view.vector_table_count; ++i) {
    built->vector_offsets[static_cast<std::size_t>(i) + 1u] =
        built->vector_offsets[static_cast<std::size_t>(i)]
        + vector_counts[static_cast<std::size_t>(i)];
  }
  const uint32_t scalar_total = built->scalar_offsets.back();
  for (auto& offset : built->vector_offsets) {
    offset += scalar_total;
  }
  built->expression_indices.resize(built->vector_offsets.back());
  std::vector<uint32_t> scalar_cursor(
      built->scalar_offsets.begin(), built->scalar_offsets.end() - 1);
  for (const auto& [parameter_index, expression_index] : scalar_pairs) {
    built->expression_indices[scalar_cursor[parameter_index]++] = expression_index;
  }
  std::vector<uint32_t> vector_cursor(
      built->vector_offsets.begin(), built->vector_offsets.end() - 1);
  for (const auto& [parameter_index, expression_index] : vector_pairs) {
    built->expression_indices[vector_cursor[parameter_index]++] = expression_index;
  }
  return built;
}

// Caller holds records.mutex.
inline std::shared_ptr<const ExpressionDependencies> FindOrBuildDependencies(
    const void* expression_set) {
  if (expression_set == nullptr
      || ReadAt<int32_t>(expression_set, 0x88) != 0
      || ReadAt<int32_t>(expression_set, 0xC8) != 0) {
    return nullptr;
  }
  ExpressionSetView view;
  view.vector_expression_count = ReadAt<int32_t>(expression_set, 0x08);
  view.scalar_expression_count = ReadAt<int32_t>(expression_set, 0x18);
  view.scalar_table_count = ReadAt<int32_t>(expression_set, 0x28);
  view.vector_table_count = ReadAt<int32_t>(expression_set, 0x38);
  view.program_byte_count = ReadAt<int32_t>(expression_set, 0xB8);
  if (view.vector_expression_count < 0 || view.vector_expression_count > MAX_EXPRESSION_COUNT
      || view.scalar_expression_count < 0 || view.scalar_expression_count > MAX_EXPRESSION_COUNT
      || view.scalar_table_count < 0 || view.scalar_table_count > MAX_EXPRESSION_COUNT
      || view.vector_table_count < 0 || view.vector_table_count > MAX_EXPRESSION_COUNT
      || view.program_byte_count < 0 || view.program_byte_count > MAX_PROGRAM_BYTES) {
    return nullptr;
  }
  view.vector_headers = DecodeExpressionPointer(expression_set, 0x00);
  view.scalar_headers = DecodeExpressionPointer(expression_set, 0x10);
  view.scalar_table = DecodeExpressionPointer(expression_set, 0x20);
  view.vector_table = DecodeExpressionPointer(expression_set, 0x30);
  view.program_bytes = DecodeExpressionPointer(expression_set, 0xB0);
  if ((view.vector_expression_count > 0 && view.vector_headers == nullptr)
      || (view.scalar_expression_count > 0 && view.scalar_headers == nullptr)
      || (view.scalar_table_count > 0 && view.scalar_table == nullptr)
      || (view.vector_table_count > 0 && view.vector_table == nullptr)
      || (view.program_byte_count > 0 && view.program_bytes == nullptr)) {
    return nullptr;
  }
  const std::size_t vector_header_bytes = static_cast<std::size_t>(view.vector_expression_count) * 8u;
  const std::size_t scalar_header_bytes = static_cast<std::size_t>(view.scalar_expression_count) * 8u;
  const std::size_t program_bytes_count = static_cast<std::size_t>(view.program_byte_count);
  const std::size_t source_size = vector_header_bytes + scalar_header_bytes + program_bytes_count;
  const auto dependencies_it = records.dependencies.find(expression_set);
  if (dependencies_it != records.dependencies.end() && dependencies_it->second != nullptr) {
    const ExpressionDependencies& existing = *dependencies_it->second;
    if (existing.vector_expression_count == view.vector_expression_count
        && existing.scalar_expression_count == view.scalar_expression_count
        && existing.scalar_table_count == view.scalar_table_count
        && existing.vector_table_count == view.vector_table_count
        && existing.source.size() == source_size
        && (vector_header_bytes == 0u
            || std::memcmp(existing.source.data(), view.vector_headers, vector_header_bytes) == 0)
        && (scalar_header_bytes == 0u
            || std::memcmp(existing.source.data() + vector_header_bytes,
                           view.scalar_headers, scalar_header_bytes) == 0)
        && (program_bytes_count == 0u
            || std::memcmp(existing.source.data() + vector_header_bytes + scalar_header_bytes,
                           view.program_bytes, program_bytes_count) == 0)) {
      return dependencies_it->second;
    }
  }
  auto built = BuildDependencies(view);
  records.dependencies[expression_set] = built;
  return built;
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
  const std::size_t call_index = static_cast<std::size_t>(replay.call_index);
  const bool dirty = (replay.dirty[call_index >> 6] & (uint64_t{1} << (call_index & 63u))) != 0u;
#ifdef FATE_EXTRA_TRACY
  if (dirty) {
    material_values_evaluated.fetch_add(1u, std::memory_order_relaxed);
  } else {
    material_values_copied.fetch_add(1u, std::memory_order_relaxed);
  }
#endif
  if (dirty) {
    state.evaluate_expression(expression_set, context, stack, data, result);
  } else if (replay.call_index < replay.vector_count) {
    std::memcpy(result, replay.bytes + call_index * 16u, 16u);
  } else {
    const std::size_t scalar_offset =
        static_cast<std::size_t>(replay.vector_count) * 16u
        + (call_index - static_cast<std::size_t>(replay.vector_count)) * 4u;
    std::memcpy(result, replay.bytes + scalar_offset, 4u);
  }
  ++replay.call_index;
}

inline void __fastcall HookFillUniformBuffer(
    const void* expression_set, const void* context, const void* cache,
    uint8_t* buffer, int32_t size) {
#ifdef FATE_EXTRA_TRACY
  material_fills.fetch_add(1u, std::memory_order_relaxed);
  fill_thread.pending_name_count = 0;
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
      std::shared_ptr<const ExpressionDependencies> record_dependencies;
      bool has_record = false;
      if (cache_it != records.caches.end()) {
        has_record = true;
        record_expression_set = cache_it->second.expression_set;
        record_shader_map = cache_it->second.shader_map;
        record_uniform_buffer = cache_it->second.uniform_buffer;
        record_last_fill_tick = cache_it->second.last_fill_tick;
        record_dependencies = cache_it->second.dependencies;
        previous_bytes = std::move(cache_it->second.bytes);
      }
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
          && proxy_state != nullptr && !proxy_state->other && !proxy_state->pending.empty()
          && record_dependencies != nullptr
          && record_last_fill_tick >= proxy_state->cleared_tick) {
        vector_expression_count = ReadAt<int32_t>(expression_set, 0x08);
        scalar_expression_count = ReadAt<int32_t>(expression_set, 0x18);
        const int32_t scalar_table_count = ReadAt<int32_t>(expression_set, 0x28);
        const int32_t vector_table_count = ReadAt<int32_t>(expression_set, 0x38);
        const int64_t computed_size =
            static_cast<int64_t>(vector_expression_count) * 16
            + static_cast<int64_t>(scalar_expression_count) * 4;
        if (vector_expression_count >= 0 && scalar_expression_count >= 0
            && vector_expression_count <= MAX_EXPRESSION_COUNT
            && scalar_expression_count <= MAX_EXPRESSION_COUNT
            && scalar_table_count == record_dependencies->scalar_table_count
            && vector_table_count == record_dependencies->vector_table_count
            && record_dependencies->vector_expression_count == vector_expression_count
            && record_dependencies->scalar_expression_count == scalar_expression_count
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
            const uint8_t* const vector_table = DecodeExpressionPointer(expression_set, 0x30);
            const int32_t total_expressions = vector_expression_count + scalar_expression_count;
            const std::size_t word_count =
                (static_cast<std::size_t>(total_expressions) + 63u) / 64u;
            if ((scalar_table_count > 0 && scalar_table == nullptr)
                || (vector_table_count > 0 && vector_table == nullptr)
                || record_dependencies->always.size() != word_count) {
              candidate = false;
            } else {
              uint64_t* const dirty = fill_thread.dirty.data();
              std::memcpy(dirty, record_dependencies->always.data(), word_count * sizeof(uint64_t));
              for (const auto& parameter : proxy_state->pending) {
                const uint8_t* const table = parameter.is_vector ? vector_table : scalar_table;
                const int32_t table_count =
                    parameter.is_vector ? vector_table_count : scalar_table_count;
                if (table == nullptr) continue;
                const auto& offsets =
                    parameter.is_vector ? record_dependencies->vector_offsets
                                        : record_dependencies->scalar_offsets;
                for (int32_t i = 0; i < table_count; ++i) {
                  const ParameterInfo entry = ReadAt<ParameterInfo>(
                      table, static_cast<std::size_t>(i) * (parameter.is_vector ? 0x24u : 0x18u));
                  if (entry.name_index != parameter.info.name_index || !(entry == parameter.info)) {
                    continue;
                  }
                  for (uint32_t pos = offsets[static_cast<std::size_t>(i)];
                       pos < offsets[static_cast<std::size_t>(i) + 1u]; ++pos) {
                    const uint32_t expression_index = record_dependencies->expression_indices[pos];
                    dirty[expression_index >> 6] |= uint64_t{1} << (expression_index & 63u);
                  }
                }
              }
              bool all_dirty = true;
              for (std::size_t word = 0; word < word_count; ++word) {
                uint64_t expected_mask = ~uint64_t{0};
                if (word + 1u == word_count && (total_expressions & 63) != 0) {
                  expected_mask = (uint64_t{1} << (total_expressions & 63)) - 1u;
                }
                if ((dirty[word] & expected_mask) != expected_mask) {
                  all_dirty = false;
                  break;
                }
              }
              if (all_dirty) {
                candidate = false;
              } else {
                reuse = true;
#ifdef FATE_EXTRA_TRACY
                fill_thread.pending_name_count = static_cast<int32_t>(proxy_state->pending.size());
                for (std::size_t i = 0; i < proxy_state->pending.size(); ++i) {
                  fill_thread.pending_name_indices[i] = proxy_state->pending[i].info.name_index;
                }
#endif
              }
            }
          }
        }
      }
      if (proxy_state != nullptr) {
        proxy_state->pending.clear();
        proxy_state->other = false;
        proxy_state->cleared_tick = fill_tick;
      }
    }

    if (size > 0 && buffer != nullptr) {
      std::memset(buffer, 0, static_cast<std::size_t>(size));
    }

    if (reuse) {
#ifdef FATE_EXTRA_TRACY
      material_fills_reused.fetch_add(1u, std::memory_order_relaxed);
#endif
      replay.active = true;
      replay.failed = false;
      replay.bytes = previous_bytes.data();
      replay.dirty = fill_thread.dirty.data();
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
      }
    } else {
      state.fill_uniform_buffer(expression_set, context, cache, buffer, size);
    }

#ifdef FATE_EXTRA_TRACY
    if (reuse) {
      ++fill_thread.check_counter;
      if (fill_thread.check_counter % 16u == 0u) {
        const std::size_t byte_count = static_cast<std::size_t>(size);
        const std::size_t block_count =
            (byte_count + sizeof(CheckBlock) - 1u) / sizeof(CheckBlock);
        if (fill_thread.check_storage.size() < block_count) {
          fill_thread.check_storage.resize(block_count);
        }
        uint8_t* const check_buffer =
            reinterpret_cast<uint8_t*>(fill_thread.check_storage.data());
        std::memset(check_buffer, 0, byte_count);
        state.fill_uniform_buffer(expression_set, context, cache, check_buffer, size);
        if (std::memcmp(buffer, check_buffer, byte_count) != 0) {
          material_reuse_mismatches.fetch_add(1u, std::memory_order_relaxed);
          std::size_t first_difference = 0u;
          while (first_difference < byte_count
                 && buffer[first_difference] == check_buffer[first_difference]) {
            ++first_difference;
          }
          std::memcpy(buffer, check_buffer, byte_count);
          static std::atomic<uint32_t> mismatch_log_count = 0u;
          if (mismatch_log_count.fetch_add(1u, std::memory_order_relaxed) < 10u) {
            int32_t expression_index = -1;
            bool is_vector = false;
            if (first_difference < numeric_size) {
              const std::size_t vector_bytes =
                  static_cast<std::size_t>(vector_expression_count) * 16u;
              if (first_difference < vector_bytes) {
                expression_index = static_cast<int32_t>(first_difference / 16u);
                is_vector = true;
              } else {
                expression_index =
                    static_cast<int32_t>((first_difference - vector_bytes) / 4u);
              }
            }
            std::string pending_names;
            for (int32_t i = 0; i < fill_thread.pending_name_count; ++i) {
              if (i > 0) pending_names += ',';
              pending_names += std::to_string(fill_thread.pending_name_indices[i]);
            }
            renodx::utils::log::w(
                "fate-extra material_updates: reused material value differs: expression ",
                expression_index, " vector ", is_vector ? 1 : 0,
                " pending name indices ", pending_names);
          }
        }
      }
    }
#endif

    if (cache != nullptr && context != nullptr) {
      const std::unique_lock lock(records.mutex);
      auto& record = records.caches[cache];
      const bool same_identity =
          record.expression_set == expression_set
          && record.shader_map == shader_map
          && record.uniform_buffer == uniform_buffer;
      const bool simple_virtual_textures =
          expression_set != nullptr
          && ReadAt<int32_t>(expression_set, 0x88) == 0
          && ReadAt<int32_t>(expression_set, 0xC8) == 0;
      if (!(same_identity && record.dependencies != nullptr && simple_virtual_textures)) {
        record.dependencies = FindOrBuildDependencies(expression_set);
      }
      record.expression_set = expression_set;
      record.shader_map = shader_map;
      record.uniform_buffer = uniform_buffer;
      const std::size_t byte_count = size > 0 ? static_cast<std::size_t>(size) : 0u;
      previous_bytes.resize(byte_count);
      if (byte_count > 0u && buffer != nullptr) {
        std::memcpy(previous_bytes.data(), buffer, byte_count);
      }
      record.bytes = std::move(previous_bytes);
      record.last_fill_tick = fill_tick;
      TrimRecords();
    }
  }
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
