#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::material_updates {

using namespace std::string_view_literals;

inline constexpr int32_t MAX_EXPRESSION_COUNT = 4096;
inline constexpr int32_t MAX_PROGRAM_BYTES = 1024 * 1024;
inline constexpr std::size_t DIRTY_WORD_COUNT =
    (static_cast<std::size_t>(MAX_EXPRESSION_COUNT) * 2u + 63u) / 64u;
inline constexpr uint64_t PARALLEL_EVALUATION_THRESHOLD = 2048u;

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
using UpdateDeferred = void(__fastcall*)();

struct FunctionRef {
  void(__fastcall* call)(void* context, const int32_t* index) = nullptr;
  void* context = nullptr;
};
static_assert(sizeof(FunctionRef) == 16u);
static_assert(offsetof(FunctionRef, call) == 0u);
static_assert(offsetof(FunctionRef, context) == 8u);

using ParallelFor = void(__fastcall*)(int32_t count, const FunctionRef* body, uint32_t flags);

struct State {
  SetParameter set_scalar = nullptr;
  SetParameter set_vector = nullptr;
  Invalidate invalidate = nullptr;
  FillUniformBuffer fill_uniform_buffer = nullptr;
  EvaluateExpression evaluate_expression = nullptr;
  UpdateDeferred update_deferred = nullptr;
  ParallelFor parallel_for = nullptr;
  const int32_t* allocation_bit_count = nullptr;
  const uint32_t* inline_allocation_bits = nullptr;
  const uint32_t* const* heap_allocation_bits = nullptr;
  const uint8_t* const* material_elements = nullptr;
  const int32_t* feature_level = nullptr;
  const uint32_t* extra_feature_level_mask = nullptr;
  const void* material_instance_vtable = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool parallel_available = false;
  bool result_reuse_available = false;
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
inline std::atomic<uint64_t> material_values_parallel = 0u;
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

struct FillDecision {
  bool valid = false;
  bool reuse = false;
  int32_t vector_count = 0;
  int32_t scalar_count = 0;
  int32_t total_count = 0;
  std::size_t numeric_size = 0u;
  std::size_t word_count = 0u;
  uint64_t fill_tick = 0u;
  std::shared_ptr<const ExpressionDependencies> dependencies;
  const uint8_t* previous_bytes = nullptr;
  std::size_t previous_byte_count = 0u;
#ifdef FATE_EXTRA_TRACY
  std::array<int32_t, 64> pending_name_indices = {};
  int32_t pending_name_count = 0;
#endif
};

struct alignas(16) WorkerEvaluateStack {
  uint8_t inline_storage[0x400] = {};
  void* heap = nullptr;
  int32_t count = 0;
  int32_t capacity = 0x40;
};
static_assert(sizeof(WorkerEvaluateStack) == 0x410u);
static_assert(offsetof(WorkerEvaluateStack, heap) == 0x400u);
static_assert(offsetof(WorkerEvaluateStack, count) == 0x408u);
static_assert(offsetof(WorkerEvaluateStack, capacity) == 0x40Cu);
inline thread_local WorkerEvaluateStack worker_evaluate_stack;

struct ExpressionData {
  const uint8_t* begin = nullptr;
  const uint8_t* end = nullptr;
  const void* names = nullptr;
  int32_t name_count = 0;
  int32_t padding = 0;
};
static_assert(sizeof(ExpressionData) == 32u);
static_assert(offsetof(ExpressionData, begin) == 0u);
static_assert(offsetof(ExpressionData, end) == 8u);
static_assert(offsetof(ExpressionData, names) == 0x10u);
static_assert(offsetof(ExpressionData, name_count) == 0x18u);

struct EvaluateContext {
  void* proxy = nullptr;
  void* material = nullptr;
  uint8_t byte = 0;
  uint8_t padding[7] = {};
};
static_assert(sizeof(EvaluateContext) == 24u);
static_assert(offsetof(EvaluateContext, proxy) == 0u);
static_assert(offsetof(EvaluateContext, material) == 8u);
static_assert(offsetof(EvaluateContext, byte) == 0x10u);

struct PreparedFill {
  const void* cache = nullptr;
  const void* expression_set = nullptr;
  void* proxy = nullptr;
  void* material = nullptr;
  const void* shader_map = nullptr;
  const void* uniform_buffer = nullptr;
  int32_t size = 0;
  std::size_t bytes_offset = 0u;
  std::size_t dirty_offset = 0u;
  FillDecision decision;
  bool consumed = false;
  bool use_replay = false;
  bool used_worker_results = false;
  int32_t worker_value_count = 0;
};

struct PreparedBatch {
  std::vector<PreparedFill> fills;
  std::vector<uint8_t> bytes;
  std::vector<uint64_t> dirty;
  std::size_t search_cursor = 0u;
};
inline thread_local PreparedBatch prepared_batch;

// Caller holds records.mutex.
inline FillDecision DecideFillLocked(
    const void* expression_set, void* proxy, const void* cache,
    const void* shader_map, const void* uniform_buffer, int32_t size,
    bool buffer_available, std::vector<uint8_t>* moved_previous_bytes) {
  FillDecision decision;
  const uint64_t fill_tick = records.tick;
  decision.fill_tick = fill_tick;

  const void* record_expression_set = nullptr;
  const void* record_shader_map = nullptr;
  const void* record_uniform_buffer = nullptr;
  uint64_t record_last_fill_tick = 0u;
  std::shared_ptr<const ExpressionDependencies> record_dependencies;
  bool has_record = false;
  std::size_t previous_size = 0u;
  const uint8_t* previous_data = nullptr;
  const auto cache_it = records.caches.find(cache);
  if (cache_it != records.caches.end()) {
    has_record = true;
    const CacheRecord& record = cache_it->second;
    record_expression_set = record.expression_set;
    record_shader_map = record.shader_map;
    record_uniform_buffer = record.uniform_buffer;
    record_last_fill_tick = record.last_fill_tick;
    record_dependencies = record.dependencies;
    previous_size = record.bytes.size();
    if (moved_previous_bytes != nullptr) {
      *moved_previous_bytes = std::move(cache_it->second.bytes);
      previous_data = moved_previous_bytes->data();
    } else {
      previous_data = record.bytes.data();
    }
  }
  decision.previous_bytes = previous_data;
  decision.previous_byte_count = previous_size;

  ProxyState* proxy_state = nullptr;
  if (proxy != nullptr) {
    const auto proxy_it = records.proxies.find(proxy);
    if (proxy_it != records.proxies.end()) {
      proxy_state = &proxy_it->second;
    }
  }

  const bool simple_virtual_textures =
      expression_set != nullptr
      && ReadAt<int32_t>(expression_set, 0x88) == 0
      && ReadAt<int32_t>(expression_set, 0xC8) == 0;
  const bool same_identity =
      has_record
      && record_expression_set == expression_set
      && record_shader_map == shader_map
      && record_uniform_buffer == uniform_buffer;
  std::shared_ptr<const ExpressionDependencies> dependencies;
  if (same_identity && record_dependencies != nullptr && simple_virtual_textures) {
    dependencies = record_dependencies;
  } else {
    dependencies = FindOrBuildDependencies(expression_set);
  }
  decision.dependencies = dependencies;

  if (expression_set != nullptr && size > 0 && simple_virtual_textures
      && dependencies != nullptr) {
    const int32_t vector_expression_count = ReadAt<int32_t>(expression_set, 0x08);
    const int32_t scalar_expression_count = ReadAt<int32_t>(expression_set, 0x18);
    const int32_t scalar_table_count = ReadAt<int32_t>(expression_set, 0x28);
    const int32_t vector_table_count = ReadAt<int32_t>(expression_set, 0x38);
    const int64_t computed_size =
        static_cast<int64_t>(vector_expression_count) * 16
        + static_cast<int64_t>(scalar_expression_count) * 4;
    if (vector_expression_count >= 0 && scalar_expression_count >= 0
        && vector_expression_count <= MAX_EXPRESSION_COUNT
        && scalar_expression_count <= MAX_EXPRESSION_COUNT
        && scalar_table_count == dependencies->scalar_table_count
        && vector_table_count == dependencies->vector_table_count
        && dependencies->vector_expression_count == vector_expression_count
        && dependencies->scalar_expression_count == scalar_expression_count
        && computed_size > 0 && computed_size <= static_cast<int64_t>(size)) {
      const int32_t total_expressions = vector_expression_count + scalar_expression_count;
      const std::size_t word_count =
          (static_cast<std::size_t>(total_expressions) + 63u) / 64u;
      const uint8_t* const scalar_table = DecodeExpressionPointer(expression_set, 0x20);
      const uint8_t* const vector_table = DecodeExpressionPointer(expression_set, 0x30);
      if ((scalar_table_count <= 0 || scalar_table != nullptr)
          && (vector_table_count <= 0 || vector_table != nullptr)
          && dependencies->always.size() == word_count) {
        decision.valid = true;
        decision.vector_count = vector_expression_count;
        decision.scalar_count = scalar_expression_count;
        decision.total_count = total_expressions;
        decision.numeric_size = static_cast<std::size_t>(computed_size);
        decision.word_count = word_count;
      }
    }
  }

  bool reuse = false;
  if (decision.valid && buffer_available && has_record
      && previous_size == static_cast<std::size_t>(size)
      && uniform_buffer != nullptr
      && record_uniform_buffer == uniform_buffer
      && record_expression_set == expression_set
      && record_shader_map == shader_map
      && expression_set != nullptr
      && simple_virtual_textures
      && proxy_state != nullptr && !proxy_state->other && !proxy_state->pending.empty()
      && record_dependencies != nullptr
      && record_last_fill_tick >= proxy_state->cleared_tick
      && state.result_reuse_available) {
    const uint8_t* const scalar_table = DecodeExpressionPointer(expression_set, 0x20);
    const uint8_t* const vector_table = DecodeExpressionPointer(expression_set, 0x30);
    const void* const proxy_vtable = ReadAt<const void*>(proxy, 0x0);
    bool candidate = state.material_instance_vtable != nullptr
                     && proxy_vtable == state.material_instance_vtable;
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
        if (parent_vtable != state.material_instance_vtable) break;
        parent = ReadAt<void*>(parent, 0x90);
      }
    }
    if (candidate) {
      uint64_t* const dirty = fill_thread.dirty.data();
      std::memcpy(dirty, record_dependencies->always.data(),
                  decision.word_count * sizeof(uint64_t));
      for (const auto& parameter : proxy_state->pending) {
        const uint8_t* const table = parameter.is_vector ? vector_table : scalar_table;
        const int32_t table_count =
            parameter.is_vector ? record_dependencies->vector_table_count
                                : record_dependencies->scalar_table_count;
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
      for (std::size_t word = 0; word < decision.word_count; ++word) {
        uint64_t expected_mask = ~uint64_t{0};
        if (word + 1u == decision.word_count && (decision.total_count & 63) != 0) {
          expected_mask = (uint64_t{1} << (decision.total_count & 63)) - 1u;
        }
        if ((dirty[word] & expected_mask) != expected_mask) {
          all_dirty = false;
          break;
        }
      }
      if (!all_dirty) reuse = true;
    }
  }
  decision.reuse = reuse;

  if (decision.valid && !reuse) {
    uint64_t* const dirty = fill_thread.dirty.data();
    for (std::size_t word = 0; word < decision.word_count; ++word) {
      dirty[word] = ~uint64_t{0};
    }
    if ((decision.total_count & 63) != 0) {
      dirty[decision.word_count - 1u] =
          (uint64_t{1} << (decision.total_count & 63)) - 1u;
    }
  }

#ifdef FATE_EXTRA_TRACY
  if (decision.valid && proxy_state != nullptr) {
    decision.pending_name_count = static_cast<int32_t>(
        std::min<std::size_t>(proxy_state->pending.size(),
                              decision.pending_name_indices.size()));
    for (int32_t i = 0; i < decision.pending_name_count; ++i) {
      decision.pending_name_indices[static_cast<std::size_t>(i)] =
          proxy_state->pending[static_cast<std::size_t>(i)].info.name_index;
    }
  }
#endif

  if (proxy_state != nullptr) {
    proxy_state->pending.clear();
    proxy_state->other = false;
    proxy_state->cleared_tick = fill_tick;
  }
  return decision;
}

inline void __fastcall EvaluatePreparedFill(void* context, const int32_t* index) {
  if (context == nullptr || index == nullptr) return;
  PreparedBatch& batch = *static_cast<PreparedBatch*>(context);
  const int32_t fill_index = *index;
  if (fill_index < 0 || static_cast<std::size_t>(fill_index) >= batch.fills.size()) {
    return;
  }
  PreparedFill& fill = batch.fills[static_cast<std::size_t>(fill_index)];
  if (!fill.decision.valid || fill.decision.dependencies == nullptr) return;
  const int32_t vector_count = fill.decision.vector_count;
  const int32_t total_count = fill.decision.total_count;
  uint64_t* const dirty = batch.dirty.data() + fill.dirty_offset;
  const ExpressionDependencies& dependencies = *fill.decision.dependencies;
  const uint64_t* const always = dependencies.always.data();
  const uint8_t* const vector_headers = DecodeExpressionPointer(fill.expression_set, 0x00);
  const uint8_t* const scalar_headers = DecodeExpressionPointer(fill.expression_set, 0x10);
  const uint8_t* const program_bytes = DecodeExpressionPointer(fill.expression_set, 0xB0);
  const void* const names = DecodeExpressionPointer(fill.expression_set, 0xA0);
  const int32_t name_count = ReadAt<int32_t>(fill.expression_set, 0xA8);
  const EvaluateContext evaluate_context = {
      .proxy = fill.proxy,
      .material = fill.material,
      .byte = 0,
      .padding = {},
  };
  int32_t evaluated = 0;
  for (int32_t expression_index = 0; expression_index < total_count; ++expression_index) {
    const std::size_t word = static_cast<std::size_t>(expression_index) >> 6;
    const uint64_t bit = uint64_t{1} << (expression_index & 63);
    if ((dirty[word] & bit) == 0u) continue;
    if ((always[word] & bit) != 0u) continue;
    const bool is_vector = expression_index < vector_count;
    const uint8_t* const headers = is_vector ? vector_headers : scalar_headers;
    const std::size_t header_offset =
        static_cast<std::size_t>(
            is_vector ? expression_index : expression_index - vector_count) * 8u;
    const uint32_t program_offset = ReadAt<uint32_t>(headers, header_offset);
    const uint32_t program_size = ReadAt<uint32_t>(headers, header_offset + 4u);
    const uint8_t* const begin = (program_bytes != nullptr ? program_bytes + program_offset : nullptr);
    const uint8_t* const end =
        (program_bytes != nullptr ? program_bytes + program_offset + program_size : nullptr);
    ExpressionData data = {
        .begin = begin,
        .end = end,
        .names = names,
        .name_count = name_count,
        .padding = 0,
    };
    alignas(16) float result[4] = {};
    state.evaluate_expression(fill.expression_set, &evaluate_context,
                              &worker_evaluate_stack, &data, result);
    const std::size_t value_offset =
        is_vector
            ? static_cast<std::size_t>(expression_index) * 16u
            : static_cast<std::size_t>(vector_count) * 16u
                  + static_cast<std::size_t>(expression_index - vector_count) * 4u;
    std::memcpy(batch.bytes.data() + fill.bytes_offset + value_offset,
                result, is_vector ? 16u : 4u);
    dirty[word] &= ~bit;
    ++evaluated;
  }
  fill.worker_value_count = evaluated;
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
#endif
  if (options::fast_material_updates == 0.f) {
    ClearRecords();
    state.fill_uniform_buffer(expression_set, context, cache, buffer, size);
    return;
  }

  void* proxy = context != nullptr ? ReadAt<void*>(context, 0) : nullptr;
  const void* uniform_buffer = cache != nullptr ? ReadAt<const void*>(cache, 0) : nullptr;
  const void* shader_map = cache != nullptr ? ReadAt<const void*>(cache, 0x50) : nullptr;

  PreparedFill* prepared = nullptr;
  if (cache != nullptr && context != nullptr) {
    PreparedBatch& batch = prepared_batch;
    for (std::size_t index = batch.search_cursor; index < batch.fills.size(); ++index) {
      PreparedFill& fill = batch.fills[index];
      if (fill.consumed) continue;
      if (fill.cache == cache
          && fill.expression_set == expression_set
          && fill.proxy == proxy
          && fill.shader_map == shader_map
          && fill.uniform_buffer == uniform_buffer
          && fill.size == size) {
        fill.consumed = true;
        prepared = &fill;
        batch.search_cursor = index + 1u;
        break;
      }
    }
  }

  FillDecision local_decision;
  const FillDecision* decision = nullptr;
  std::vector<uint8_t> previous_bytes;
  if (prepared != nullptr) {
    decision = &prepared->decision;
  } else if (cache != nullptr && context != nullptr) {
    const std::unique_lock lock(records.mutex);
    local_decision = DecideFillLocked(
        expression_set, proxy, cache, shader_map, uniform_buffer, size,
        buffer != nullptr, &previous_bytes);
    decision = &local_decision;
  }

  if (size > 0 && buffer != nullptr) {
    std::memset(buffer, 0, static_cast<std::size_t>(size));
  }

  const bool effective_reuse =
      decision != nullptr && decision->reuse && buffer != nullptr;
  const bool use_replay =
      prepared != nullptr
          ? (prepared->use_replay && buffer != nullptr && decision->valid)
          : effective_reuse;
  const bool used_worker_results =
      prepared != nullptr && prepared->used_worker_results;

  if (use_replay) {
#ifdef FATE_EXTRA_TRACY
    if (effective_reuse) {
      material_fills_reused.fetch_add(1u, std::memory_order_relaxed);
    }
#endif
    const uint8_t* const replay_bytes =
        prepared != nullptr ? prepared_batch.bytes.data() + prepared->bytes_offset
                            : previous_bytes.data();
    const uint64_t* const replay_dirty =
        prepared != nullptr ? prepared_batch.dirty.data() + prepared->dirty_offset
                            : fill_thread.dirty.data();
    replay.active = true;
    replay.failed = false;
    replay.bytes = replay_bytes;
    replay.dirty = replay_dirty;
    replay.vector_count = decision->vector_count;
    replay.scalar_count = decision->scalar_count;
    replay.call_index = 0;
    {
      struct ReplayGuard {
        ~ReplayGuard() {
          replay.active = false;
        }
      } replay_guard;
      state.fill_uniform_buffer(expression_set, context, cache, buffer, size);
    }
    replay.active = false;
    const int64_t expected_calls =
        static_cast<int64_t>(decision->vector_count) + decision->scalar_count;
    bool padding_changed = false;
    if (effective_reuse && decision->numeric_size < static_cast<std::size_t>(size)) {
      const std::size_t padding_size =
          static_cast<std::size_t>(size) - decision->numeric_size;
      padding_changed =
          std::memcmp(buffer + decision->numeric_size,
                      replay_bytes + decision->numeric_size, padding_size) != 0;
    }
    if (replay.failed || static_cast<int64_t>(replay.call_index) != expected_calls
        || padding_changed) {
      std::memset(buffer, 0, static_cast<std::size_t>(size));
      state.fill_uniform_buffer(expression_set, context, cache, buffer, size);
    }
  } else {
    state.fill_uniform_buffer(expression_set, context, cache, buffer, size);
  }

#ifdef FATE_EXTRA_TRACY
  const bool check_fill =
      buffer != nullptr && decision != nullptr
      && (effective_reuse || used_worker_results);
  if (check_fill) {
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
          if (first_difference < decision->numeric_size) {
            const std::size_t vector_bytes =
                static_cast<std::size_t>(decision->vector_count) * 16u;
            if (first_difference < vector_bytes) {
              expression_index = static_cast<int32_t>(first_difference / 16u);
              is_vector = true;
            } else {
              expression_index =
                  static_cast<int32_t>((first_difference - vector_bytes) / 4u);
            }
          }
          std::string pending_names;
          for (int32_t i = 0; i < decision->pending_name_count; ++i) {
            if (i > 0) pending_names += ',';
            pending_names += std::to_string(
                decision->pending_name_indices[static_cast<std::size_t>(i)]);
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

  if (cache != nullptr && context != nullptr && decision != nullptr) {
    const std::unique_lock lock(records.mutex);
    auto& record = records.caches[cache];
    record.expression_set = expression_set;
    record.shader_map = shader_map;
    record.uniform_buffer = uniform_buffer;
    record.dependencies = decision->dependencies;
    const std::size_t byte_count = size > 0 ? static_cast<std::size_t>(size) : 0u;
    if (prepared != nullptr) {
      record.bytes.resize(byte_count);
      if (byte_count > 0u && buffer != nullptr) {
        std::memcpy(record.bytes.data(), buffer, byte_count);
      }
    } else {
      previous_bytes.resize(byte_count);
      if (byte_count > 0u && buffer != nullptr) {
        std::memcpy(previous_bytes.data(), buffer, byte_count);
      }
      record.bytes = std::move(previous_bytes);
    }
    record.last_fill_tick = decision->fill_tick;
    TrimRecords();
  }
}

inline void __fastcall HookUpdateDeferred() {
  const int32_t bit_count = *state.allocation_bit_count;
  if (bit_count == 0
      || options::fast_material_updates == 0.f
      || options::parallel_material_updates == 0.f) {
    state.update_deferred();
    return;
  }
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Update materials");
#endif
  PreparedBatch& batch = prepared_batch;
  batch.fills.clear();
  batch.bytes.clear();
  batch.dirty.clear();
  batch.search_cursor = 0u;

  const int32_t level = *state.feature_level;
  bool prepare = level >= 0 && level < 32;
  uint32_t mask = 0u;
  if (prepare) {
    mask = (uint32_t{1} << level) | *state.extra_feature_level_mask;
    prepare = mask != 0u && (mask & (mask - 1u)) == 0u;
  }
  if (prepare) {
    const uint32_t* const heap_bits = *state.heap_allocation_bits;
    const uint32_t* const bits =
        heap_bits != nullptr ? heap_bits : state.inline_allocation_bits;
    const uint8_t* const elements = *state.material_elements;
    if (bit_count > 0 && bits != nullptr && elements != nullptr) {
      const int32_t word_count = (bit_count + 31) / 32;
      for (int32_t word_index = 0; word_index < word_count; ++word_index) {
        uint32_t word = bits[word_index];
        if (word_index + 1 == word_count && (bit_count & 31) != 0) {
          word &= (uint32_t{1} << (bit_count & 31)) - 1u;
        }
        while (word != 0u) {
          const uint32_t bit = static_cast<uint32_t>(std::countr_zero(word));
          word &= word - 1u;
          const int32_t index = word_index * 32 + static_cast<int32_t>(bit);
          void* const proxy = ReadAt<void*>(
              elements + static_cast<std::size_t>(index) * 16u, 0);
          if (proxy == nullptr) continue;
          const void* const vtable = ReadAt<const void*>(proxy, 0);
          if (vtable == nullptr) continue;
          const void* const get_material_address = ReadAt<const void*>(vtable, 0x40);
          if (get_material_address == nullptr) continue;
          using GetMaterial = void*(__fastcall*)(void*, int32_t);
          const auto get_material = reinterpret_cast<GetMaterial>(
              const_cast<void*>(get_material_address));
          void* const material = get_material(proxy, level);
          if (material == nullptr) continue;
          const void* const shader_map = ReadAt<const void*>(material, 0x28);
          if (shader_map == nullptr) continue;
          const void* const shader_source = ReadAt<const void*>(shader_map, 0x28);
          if (shader_source == nullptr) continue;
          const auto* const expression_set =
              static_cast<const uint8_t*>(shader_source) + 0x70;
          if (ReadAt<int32_t>(expression_set, 0x88) != 0
              || ReadAt<int32_t>(expression_set, 0xC8) != 0) {
            continue;
          }
          const int32_t size = ReadAt<int32_t>(expression_set, 0xE0);
          if (size <= 0) continue;
          const void* const cache = static_cast<const uint8_t*>(proxy) + 0x10;
          const void* const uniform_buffer = ReadAt<const void*>(cache, 0);
          {
            const std::unique_lock lock(records.mutex);
            FillDecision decision = DecideFillLocked(
                expression_set, proxy, cache, shader_map, uniform_buffer, size,
                true, nullptr);
            PreparedFill fill;
            fill.cache = cache;
            fill.expression_set = expression_set;
            fill.proxy = proxy;
            fill.material = material;
            fill.shader_map = shader_map;
            fill.uniform_buffer = uniform_buffer;
            fill.size = size;
            fill.bytes_offset = batch.bytes.size();
            batch.bytes.resize(fill.bytes_offset + static_cast<std::size_t>(size));
            if (decision.reuse && decision.valid && decision.previous_bytes != nullptr) {
              std::memcpy(batch.bytes.data() + fill.bytes_offset,
                          decision.previous_bytes, static_cast<std::size_t>(size));
            }
            fill.dirty_offset = batch.dirty.size();
            if (decision.valid) {
              batch.dirty.resize(batch.dirty.size() + decision.word_count);
              std::memcpy(batch.dirty.data() + fill.dirty_offset,
                          fill_thread.dirty.data(),
                          decision.word_count * sizeof(uint64_t));
            }
            decision.previous_bytes = nullptr;
            decision.previous_byte_count = 0u;
            fill.decision = std::move(decision);
            batch.fills.push_back(std::move(fill));
          }
        }
      }
    }
  }

  uint64_t selected_values = 0u;
  for (const auto& fill : batch.fills) {
    if (!fill.decision.valid || fill.decision.dependencies == nullptr) continue;
    const uint64_t* const dirty = batch.dirty.data() + fill.dirty_offset;
    const uint64_t* const always = fill.decision.dependencies->always.data();
    for (std::size_t word = 0; word < fill.decision.word_count; ++word) {
      selected_values += std::popcount(dirty[word] & ~always[word]);
    }
  }
  uint64_t parallel_values = 0u;
  if (selected_values >= PARALLEL_EVALUATION_THRESHOLD
      && state.parallel_for != nullptr && !batch.fills.empty()) {
    const FunctionRef body = {
        .call = &EvaluatePreparedFill,
        .context = &batch,
    };
    {
#ifdef FATE_EXTRA_TRACY
      ZoneScopedN("Evaluate materials in parallel");
#endif
      state.parallel_for(static_cast<int32_t>(batch.fills.size()), &body, 0u);
    }
    for (auto& fill : batch.fills) {
      if (fill.decision.valid && fill.worker_value_count > 0) {
        fill.used_worker_results = true;
        fill.use_replay = true;
        parallel_values += static_cast<uint64_t>(fill.worker_value_count);
      } else {
        fill.use_replay = fill.decision.reuse;
      }
    }
  } else {
    for (auto& fill : batch.fills) {
      fill.use_replay = fill.decision.reuse;
    }
  }
#ifdef FATE_EXTRA_TRACY
  if (parallel_values > 0u) {
    material_values_parallel.fetch_add(parallel_values, std::memory_order_relaxed);
  }
  if (TracyIsConnected) {
    const std::string text = std::format(
        "{} materials, {} values", batch.fills.size(), parallel_values);
    ZoneText(text.data(), text.size());
  }
#endif

  state.update_deferred();

  bool has_unconsumed = false;
  for (const auto& fill : batch.fills) {
    if (!fill.consumed) {
      has_unconsumed = true;
      break;
    }
  }
  if (has_unconsumed) {
    const std::unique_lock lock(records.mutex);
    for (const auto& fill : batch.fills) {
      if (fill.consumed) continue;
      const auto it = records.caches.find(fill.cache);
      if (it != records.caches.end()) {
        it->second.bytes.clear();
        it->second.last_fill_tick = 0u;
      }
    }
  }
  batch.fills.clear();
  batch.bytes.clear();
  batch.dirty.clear();
  batch.search_cursor = 0u;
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

inline constexpr std::array<int, 30> UPDATE_DEFERRED_PATTERN = {
    0x48, 0x89, 0x74, 0x24, 0x18, 0x4C, 0x89, 0x74, 0x24, 0x20, 0x55, 0x48, 0x8D, 0x6C, 0x24, 0xA9,
    0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x0D, -1, -1, -1, -1,
};

inline constexpr std::array<int, 20> PARALLEL_FOR_PATTERN = {
    0x40, 0x55, 0x57, 0x41, 0x56, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x41, 0x8B, 0xE8, 0x4C,
    0x8B, 0xF2, 0x8B, 0xF9,
};
inline constexpr std::array<int, 32> INSTANCE_RESOURCE_VTABLE_PATTERN = {
    0x80, 0xA0, 0x8C, 0x00, 0x00, 0x00, 0xF4, 0x48, 0x8D, 0x15, -1, -1, -1, -1, 0x48, 0x89,
    0x10, 0xC7, 0x40, 0x08, 0xFF, 0xFF, 0xFF, 0xFF, 0xC6, 0x40, 0x0C, 0x04, 0x48, 0x89, 0x48, 0x10,
};
inline constexpr std::array<std::pair<uint8_t, std::size_t>, 7> OPCODE_HANDLER_OFFSETS = {{
    {2u, 0x185u},
    {3u, 0x2C2u},
    {4u, 0x1D2u},
    {20u, 0xAACu},
    {21u, 0xB7Du},
    {35u, 0x1CA8u},
    {36u, 0x1DCBu},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 1> RESULT_REUSE_PARENT_CHECKS = {{
    {0x0F, "\x48\x8B\x89\x90\x00\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 4> PARAMETER_INFO_CHECKS = {{
    {0x5E, "\x44\x8B\x43\x08"sv},
    {0xF7, "\x8B\x03"sv},
    {0xFD, "\x0F\xB6\x43\x10"sv},
    {0x106, "\x8B\x43\x0C"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 1> EVALUATE_EXPRESSION_SLOT60_CHECKS = {{
    {0x345, "\xFF\x50\x60"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 6> SET_SCALAR_CHECKS = {{
    {0x17, "\x44\x8B\x61\x08"sv},
    {0x1E, "\x44\x8B\x69\x0C"sv},
    {0x22, "\x8B\x41\x14"sv},
    {0x39, "\x48\x8B\x39"sv},
    {0x3C, "\x0F\xB6\x59\x10"sv},
    {0xC3, "\x38\x59\x10"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 12> FILL_UNIFORM_BUFFER_CHECKS = {{
    {0x69, "\x44\x39\x89\xC8\x00\x00\x00"sv},
    {0xEE, "\x41\x83\xBA\x88\x00\x00\x00\x00"sv},
    {0x233, "\x49\x8D\x82\xA0\x00\x00\x00"sv},
    {0x241, "\x4C\x8B\x70\x10"sv},
    {0x275, "\x41\x83\x7A\x08\x00"sv},
    {0x27D, "\x44\x8B\x68\x08"sv},
    {0x290, "\x49\x8B\x12"sv},
    {0x2FE, "\x48\x83\xC7\x08"sv},
    {0x305, "\x48\x83\xC3\x10"sv},
    {0x312, "\x41\x8B\x42\x18"sv},
    {0x321, "\x49\x8D\x7A\x10"sv},
    {0x3A9, "\x48\x83\xC3\x04"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 24> EVALUATE_EXPRESSION_CHECKS = {{
    {0x043, "\x41\x8B\x80\x0C\x04\x00\x00"sv},
    {0x04A, "\x45\x89\xA0\x08\x04\x00\x00"sv},
    {0x081, "\x48\x8D\x15"sv},
    {0x11F, "\x83\xF8\x28"sv},
    {0x12A, "\x8B\x8C\x82"sv},
    {0x131, "\x48\x03\xCA\xFF\xE1"sv},
    {0x18C, "\x49\x8D\x40\x10"sv},
    {0x1F7, "\x48\x8B\x87\x00\x04\x00\x00"sv},
    {0x201, "\x49\x8B\x57\x30"sv},
    {0x20F, "\x48\xC1\xE0\x04"sv},
    {0x216, "\x49\x8D\x40\x02"sv},
    {0x23F, "\x48\x8D\x0C\xC0"sv},
    {0x243, "\x48\x8D\x34\x8A"sv},
    {0x26B, "\x80\x7E\x10\x02"sv},
    {0x2F1, "\x49\x8B\x57\x20"sv},
    {0x2FC, "\x49\x8D\x40\x02"sv},
    {0x326, "\x48\x8D\x0C\x40"sv},
    {0x32A, "\x4C\x8D\x3C\xCA"sv},
    {0x32E, "\x49\x8B\x4D\x00"sv},
    {0x34C, "\x41\x80\x7F\x10\x02"sv},
    {0xAB3, "\x49\x8D\x40\x01"sv},
    {0xB84, "\x49\x8D\x40\x01"sv},
    {0x1CAF, "\x49\x8D\x40\x05"sv},
    {0x1DD2, "\x49\x8D\x40\x01"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 1> UPDATE_DEFERRED_EVALUATE_CALL_CHECKS = {{
    {0x1C3, "\xE8"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 2> EVALUATE_UNIFORM_EXPRESSIONS_FAST_CHECKS = {{
    {0x43, "\x4C\x89\x52\x50"sv},
    {0x3D8, "\x49\x8B\x55\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 6> EVALUATE_UNIFORM_EXPRESSIONS_PARALLEL_CHECKS = {{
    {0x027, "\x49\x8B\x40\x08"sv},
    {0x037, "\x4C\x8B\x50\x28"sv},
    {0x03B, "\x4D\x8B\x7A\x28"sv},
    {0x03F, "\x49\x83\xC7\x70"sv},
    {0x04C, "\x41\x8B\x97\xC8\x00\x00\x00"sv},
    {0x21C, "\x4D\x8D\xB7\xE0\x00\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 12> UPDATE_DEFERRED_PARALLEL_CHECKS = {{
    {0x023, "\x44\x8B\x15"sv},
    {0x02A, "\x4C\x8D\x0D"sv},
    {0x056, "\x48\x8B\x05"sv},
    {0x0CD, "\x4C\x8D\x35"sv},
    {0x13D, "\x48\x8B\x3C\xD1"sv},
    {0x170, "\x8B\x0D"sv},
    {0x176, "\xBB\x01\x00\x00\x00\xD3\xE3"sv},
    {0x17D, "\x0B\x1D"sv},
    {0x19B, "\xFF\x50\x40"sv},
    {0x1A3, "\x48\x39\x70\x28"sv},
    {0x1A9, "\x48\x8D\x57\x10"sv},
    {0x1C3, "\xE8"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 2> PARALLEL_FOR_CHECKS = {{
    {0x0E6, "\x49\x8B\x0E"sv},
    {0x0EE, "\x49\x8B\x46\x08"sv},
}};

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra material_updates: main module .text section is unavailable; "
          "Fast Material Updates unavailable.");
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
    const uint8_t* const update_deferred_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_DEFERRED_PATTERN);
    if (set_scalar_match == nullptr || set_vector_match == nullptr
        || invalidate_match == nullptr || fill_match == nullptr
        || evaluate_match == nullptr || update_deferred_match == nullptr) {
      renodx::utils::log::w(
          "fate-extra material_updates: material update patterns not found; "
          "Fast Material Updates unavailable.");
      return;
    }
    const HMODULE module = GetModuleHandleW(nullptr);
    if (module == nullptr) {
      renodx::utils::log::w(
          "fate-extra material_updates: main module is unavailable; "
          "Fast Material Updates unavailable.");
      return;
    }
    const auto* const module_base = reinterpret_cast<const uint8_t*>(module);
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
      renodx::utils::log::w(
          "fate-extra material_updates: main module headers are invalid; "
          "Fast Material Updates unavailable.");
      return;
    }
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE
        || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
      renodx::utils::log::w(
          "fate-extra material_updates: main module headers are invalid; "
          "Fast Material Updates unavailable.");
      return;
    }
    const uintptr_t image_begin = reinterpret_cast<uintptr_t>(module_base);
    const std::size_t image_size = nt->OptionalHeader.SizeOfImage;
    const auto in_image = [&](const void* pointer, std::size_t size) {
      const uintptr_t address = reinterpret_cast<uintptr_t>(pointer);
      return pointer != nullptr && address >= image_begin && image_size >= size
             && address - image_begin <= image_size - size;
    };

    bool fast_valid =
        pattern_scan::MatchesAll(text, set_scalar_match, SET_SCALAR_CHECKS)
        && pattern_scan::MatchesAll(text, fill_match, FILL_UNIFORM_BUFFER_CHECKS)
        && pattern_scan::MatchesAll(text, evaluate_match, EVALUATE_EXPRESSION_CHECKS)
        && pattern_scan::MatchesAll(
            text, update_deferred_match, UPDATE_DEFERRED_EVALUATE_CALL_CHECKS)
        && pattern_scan::ResolveCall(text, fill_match + 0x2ED) == evaluate_match
        && pattern_scan::ResolveCall(text, fill_match + 0x38F) == evaluate_match;
    const uint8_t* const evaluate_uniform_expressions =
        fast_valid ? pattern_scan::ResolveCall(text, update_deferred_match + 0x1C3) : nullptr;
    fast_valid = fast_valid && evaluate_uniform_expressions != nullptr
                 && pattern_scan::MatchesAll(
                        text, evaluate_uniform_expressions,
                        EVALUATE_UNIFORM_EXPRESSIONS_FAST_CHECKS);
    if (fast_valid) {
      uint32_t table_rva = 0;
      std::memcpy(&table_rva, evaluate_match + 0x12D, sizeof(table_rva));
      const uintptr_t text_begin = reinterpret_cast<uintptr_t>(text.begin);
      const std::size_t table_byte_count = 41u * sizeof(uint32_t);
      if (table_rva > image_size || table_byte_count > image_size - table_rva) {
        fast_valid = false;
      } else {
        const uintptr_t table_address = image_begin + table_rva;
        if (table_address < text_begin || table_address - text_begin > text.size
            || table_byte_count > text.size - (table_address - text_begin)) {
          fast_valid = false;
        } else {
          const uint8_t* const table = module_base + table_rva;
          for (const auto& [opcode, handler_offset] : OPCODE_HANDLER_OFFSETS) {
            uint32_t handler_rva = 0;
            std::memcpy(
                &handler_rva,
                table + static_cast<std::size_t>(opcode - 1u) * sizeof(uint32_t),
                sizeof(handler_rva));
            const uintptr_t handler_address = image_begin + handler_rva;
            if (handler_address != reinterpret_cast<uintptr_t>(evaluate_match) + handler_offset
                || handler_address < text_begin
                || handler_address - text_begin >= text.size) {
              fast_valid = false;
              break;
            }
          }
        }
      }
    }
    if (!fast_valid) {
      renodx::utils::log::w(
          "fate-extra material_updates: material update field checks do not match; "
          "Fast Material Updates unavailable.");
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

    bool result_reuse_valid = false;
    const uint8_t* const instance_vtable_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, INSTANCE_RESOURCE_VTABLE_PATTERN);
    if (instance_vtable_match != nullptr) {
      const uint8_t* const material_instance_vtable =
          pattern_scan::ResolveRelative(instance_vtable_match + 0x7 + 3);
      if (in_image(material_instance_vtable, 0x60u + sizeof(void*))) {
        const uint8_t* const parent_function =
            ReadAt<const uint8_t*>(material_instance_vtable, 0x40);
        const uint8_t* const parameter_info_function =
            ReadAt<const uint8_t*>(material_instance_vtable, 0x60);
        if (pattern_scan::MatchesAll(text, parent_function, RESULT_REUSE_PARENT_CHECKS)
            && pattern_scan::MatchesAll(text, parameter_info_function, PARAMETER_INFO_CHECKS)
            && pattern_scan::MatchesAll(
                   text, evaluate_match, EVALUATE_EXPRESSION_SLOT60_CHECKS)) {
          result_reuse_valid = true;
          state.material_instance_vtable = material_instance_vtable;
        }
      }
    }
    if (result_reuse_valid) {
      state.result_reuse_available = true;
    } else {
      state.material_instance_vtable = nullptr;
      state.result_reuse_available = false;
      renodx::utils::log::w(
          "fate-extra material_updates: result reuse vtable checks do not match; "
          "Result Reuse unavailable.");
    }

    bool parallel_ok = false;
    const uint8_t* const parallel_for_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, PARALLEL_FOR_PATTERN);
    if (parallel_for_match != nullptr
        && pattern_scan::MatchesAll(
               text, update_deferred_match, UPDATE_DEFERRED_PARALLEL_CHECKS)
        && pattern_scan::MatchesAll(
               text, evaluate_uniform_expressions,
               EVALUATE_UNIFORM_EXPRESSIONS_PARALLEL_CHECKS)
        && pattern_scan::MatchesAll(text, parallel_for_match, PARALLEL_FOR_CHECKS)) {
      const uint8_t* const material_set =
          pattern_scan::ResolveRelative(update_deferred_match + 0xCD + 3);
      const uint8_t* const inline_allocation_bits =
          pattern_scan::ResolveRelative(update_deferred_match + 0x2A + 3);
      const uint8_t* const heap_allocation_bits =
          pattern_scan::ResolveRelative(update_deferred_match + 0x56 + 3);
      const uint8_t* const allocation_bit_count =
          pattern_scan::ResolveRelative(update_deferred_match + 0x23 + 3);
      const uint8_t* const feature_level =
          pattern_scan::ResolveRelative(update_deferred_match + 0x170 + 2);
      const uint8_t* const extra_feature_level_mask =
          pattern_scan::ResolveRelative(update_deferred_match + 0x17D + 2);
      const bool aligned_feature_level =
          feature_level != nullptr
          && (reinterpret_cast<uintptr_t>(feature_level) & 3u) == 0u
          && in_image(feature_level, sizeof(uint32_t));
      const bool aligned_extra_mask =
          extra_feature_level_mask != nullptr
          && (reinterpret_cast<uintptr_t>(extra_feature_level_mask) & 3u) == 0u
          && in_image(extra_feature_level_mask, sizeof(uint32_t));
      const bool operands_ok =
          material_set != nullptr
          && reinterpret_cast<uintptr_t>(inline_allocation_bits)
                 == reinterpret_cast<uintptr_t>(material_set) + 0x10u
          && reinterpret_cast<uintptr_t>(heap_allocation_bits)
                 == reinterpret_cast<uintptr_t>(material_set) + 0x20u
          && reinterpret_cast<uintptr_t>(allocation_bit_count)
                 == reinterpret_cast<uintptr_t>(material_set) + 0x28u
          && aligned_feature_level && aligned_extra_mask
          && pattern_scan::ResolveCall(text, evaluate_uniform_expressions + 0x2F7)
                 == fill_match;
      if (operands_ok) {
        parallel_ok = true;
        state.update_deferred = reinterpret_cast<UpdateDeferred>(
            const_cast<uint8_t*>(update_deferred_match));
        state.parallel_for = reinterpret_cast<ParallelFor>(
            const_cast<uint8_t*>(parallel_for_match));
        state.allocation_bit_count =
            reinterpret_cast<const int32_t*>(allocation_bit_count);
        state.inline_allocation_bits =
            reinterpret_cast<const uint32_t*>(inline_allocation_bits);
        state.heap_allocation_bits =
            reinterpret_cast<const uint32_t* const*>(heap_allocation_bits);
        state.material_elements =
            reinterpret_cast<const uint8_t* const*>(material_set);
        state.feature_level =
            reinterpret_cast<const int32_t*>(feature_level);
        state.extra_feature_level_mask =
            reinterpret_cast<const uint32_t*>(extra_feature_level_mask);
      }
    }
    if (!parallel_ok) {
      renodx::utils::log::w(
          "fate-extra material_updates: parallel pattern checks do not match; "
          "Parallel Material Updates unavailable.");
    }
  }

  if (state.set_scalar == nullptr || state.set_vector == nullptr
      || state.invalidate == nullptr || state.fill_uniform_buffer == nullptr
      || state.evaluate_expression == nullptr) {
    return;
  }
  state.device = device;
  try {
    std::vector<renodx::utils::detour::Function> hooks = {
        renodx::utils::detour::Function(&state.set_scalar, &HookSetScalar),
        renodx::utils::detour::Function(&state.set_vector, &HookSetVector),
        renodx::utils::detour::Function(&state.invalidate, &HookInvalidate),
        renodx::utils::detour::Function(&state.fill_uniform_buffer, &HookFillUniformBuffer),
        renodx::utils::detour::Function(&state.evaluate_expression, &HookEvaluateExpression),
    };
    const bool parallel_hook =
        state.update_deferred != nullptr && state.parallel_for != nullptr;
    if (parallel_hook) {
      hooks.emplace_back(&state.update_deferred, &HookUpdateDeferred);
    }
    renodx::utils::detour::Install(hooks);
    state.installed = true;
    state.parallel_available = parallel_hook;
  } catch (const std::exception& error) {
    state.set_scalar = nullptr;
    state.set_vector = nullptr;
    state.invalidate = nullptr;
    state.fill_uniform_buffer = nullptr;
    state.evaluate_expression = nullptr;
    state.update_deferred = nullptr;
    state.parallel_for = nullptr;
    state.allocation_bit_count = nullptr;
    state.inline_allocation_bits = nullptr;
    state.heap_allocation_bits = nullptr;
    state.material_elements = nullptr;
    state.feature_level = nullptr;
    state.extra_feature_level_mask = nullptr;
    state.material_instance_vtable = nullptr;
    state.parallel_available = false;
    state.result_reuse_available = false;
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
      std::vector<renodx::utils::detour::Function> hooks = {
          renodx::utils::detour::Function(&state.set_scalar, &HookSetScalar),
          renodx::utils::detour::Function(&state.set_vector, &HookSetVector),
          renodx::utils::detour::Function(&state.invalidate, &HookInvalidate),
          renodx::utils::detour::Function(&state.fill_uniform_buffer, &HookFillUniformBuffer),
          renodx::utils::detour::Function(&state.evaluate_expression, &HookEvaluateExpression),
      };
      if (state.update_deferred != nullptr && state.parallel_for != nullptr) {
        hooks.emplace_back(&state.update_deferred, &HookUpdateDeferred);
      }
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra material_updates: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
  state.parallel_available = false;
  // Parameter changes while the hooks are absent are not recorded, so stale records must not be reused.
  ClearRecords();
}

}  // namespace fate_extra::material_updates
