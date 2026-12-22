#pragma once

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <span>
#include <string_view>
#include <vector>

#include <include/reshade.hpp>

#ifdef FATE_EXTRA_TRACY
#include <atomic>

#include "./tracy_zones.hpp"
#endif

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::material_copies {

using namespace std::string_view_literals;

inline constexpr int32_t MAX_PARAMETER_COUNT = 4096;
inline constexpr int32_t MAX_CHAIN_LEVELS = 16;
inline constexpr uint8_t GLOBAL_ASSOCIATION = 2;

inline constexpr std::size_t PARENT_OFFSET = 0xD8;
inline constexpr std::size_t OWN_LAYER_TABLE_OFFSET = 0x190;
inline constexpr std::size_t BASE_TABLE_OFFSET = 0x288;
inline constexpr std::size_t PARAMETER_TABLE_STRIDE = 0x30;
inline constexpr std::size_t INFO_SIZE = 16;
inline constexpr std::size_t INFO_VALUE_OFFSET = 0x10;
inline constexpr std::size_t INFO_VALUE_SIZE = 16;
inline constexpr std::size_t ARRAY_COUNT_OFFSET = 8;
inline constexpr std::size_t ARRAY_CAPACITY_OFFSET = 0xC;
inline constexpr std::size_t TABLE_HASHES_OFFSET = 0;
inline constexpr std::size_t TABLE_HASH_COUNT_OFFSET = 8;
inline constexpr std::size_t TABLE_INFOS_OFFSET = 0x10;
inline constexpr std::size_t TABLE_INFO_COUNT_OFFSET = 0x18;
inline constexpr std::size_t VALUE_ARRAY_COUNT_OFFSET = 8;
inline constexpr std::size_t ENTRY_INFO_SIZE = 16;

inline constexpr std::array<std::size_t, 3> ARRAY_OFFSETS = {0xE8, 0xF8, 0x108};
inline constexpr std::array<int32_t, 3> ENTRY_SIZES = {0x24, 0x30, 0x28};
inline constexpr std::array<int32_t, 3> VALUE_SIZES = {4, 16, 8};
inline constexpr std::array<std::size_t, 3> BASE_VALUE_OFFSETS = {0x378, 0x388, 0x398};

inline constexpr std::array<std::size_t, 11> VTABLE_CHECK_SLOTS = {
    0x280, 0x310, 0x318, 0x320, 0x328, 0x330, 0x3A8, 0x3B8, 0x3D8, 0x3E0, 0x3E8};
inline constexpr std::array<std::size_t, 3> GETTER_SLOTS = {0x3A8, 0x3B8, 0x3D8};

template <typename T>
inline T ReadAt(const void* base, std::size_t offset) {
  T value = {};
  std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(T));
  return value;
}

enum class CopyFallbackReason : uint8_t {
  NONE,
  DEST_VTABLE,
  CHAIN_VTABLE,
  CHAIN_NULL_PARENT,
  CHAIN_TOO_DEEP,
  DEST_IN_SOURCE_CHAIN,
  DEST_LAYER_TABLE,
  SOURCE_LAYER_TABLE,
  BASE_SPECIAL_TABLES,
  BASE_TABLE_COUNTS,
  UNSORTED_TABLE,
  DUPLICATE_KEY,
  COUNT,
};

struct ResolvedEntry {
  const uint8_t* info = nullptr;
  const uint8_t* value = nullptr;
};

struct ResolvedType {
  std::vector<ResolvedEntry> entries;
};

struct ResolveSlot {
  int32_t name_index = 0;
  int32_t name_number = 0;
  int32_t layer_index = 0;
  int32_t position = -1;
};

struct ResolveScratch {
  std::array<ResolvedType, 3> types;
  std::vector<const uint8_t*> base_values;
  std::vector<ResolveSlot> slots;
};

inline thread_local ResolveScratch resolve_scratch;

using CopyMaterialValues = void(__fastcall*)(void*, void*);
using ClearMaterialValues = void(__fastcall*)(void*, uint8_t);
using NotifyMaterialValues = void(__fastcall*)(void*);
using ResizeArray = void(__fastcall*)(void*, int32_t);

struct State {
  CopyMaterialValues copy_material_values = nullptr;
  ClearMaterialValues clear_material_values = nullptr;
  NotifyMaterialValues notify_material_values = nullptr;
  std::array<ResizeArray, 3> resize = {};
  std::array<const void*, 4> instance_vtables = {};
  const void* base_vtable = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline CopyFallbackReason ResolveCopy(
    const void* dest, const void* source, ResolveScratch* scratch) {
  if (dest == nullptr || source == nullptr || scratch == nullptr
      || state.base_vtable == nullptr) {
    return CopyFallbackReason::CHAIN_VTABLE;
  }

  const auto is_instance_vtable = [&](const void* vtable) {
    for (const void* const candidate : state.instance_vtables) {
      if (candidate != nullptr && vtable == candidate) return true;
    }
    return false;
  };
  const void* const base_vtable = state.base_vtable;

  struct Chain {
    std::array<const void*, MAX_CHAIN_LEVELS> instances = {};
    int32_t count = 0;
    const void* base = nullptr;
  };
  const auto walk_chain = [&](const void* start, Chain& chain) {
    const void* node = start;
    for (;;) {
      if (node == nullptr) return CopyFallbackReason::CHAIN_NULL_PARENT;
      const void* const vtable = ReadAt<const void*>(node, 0);
      if (vtable == base_vtable) {
        chain.base = node;
        return CopyFallbackReason::NONE;
      }
      if (!is_instance_vtable(vtable)) return CopyFallbackReason::CHAIN_VTABLE;
      if (chain.count >= MAX_CHAIN_LEVELS) return CopyFallbackReason::CHAIN_TOO_DEEP;
      chain.instances[static_cast<std::size_t>(chain.count)] = node;
      ++chain.count;
      node = ReadAt<const void*>(node, PARENT_OFFSET);
    }
  };

  if (!is_instance_vtable(ReadAt<const void*>(dest, 0))) {
    return CopyFallbackReason::DEST_VTABLE;
  }
  Chain dest_chain = {};
  Chain source_chain = {};
  auto reason = walk_chain(dest, dest_chain);
  if (reason != CopyFallbackReason::NONE) return reason;
  reason = walk_chain(source, source_chain);
  if (reason != CopyFallbackReason::NONE) return reason;
  for (int32_t i = 0; i < source_chain.count; ++i) {
    if (source_chain.instances[static_cast<std::size_t>(i)] == dest) {
      return CopyFallbackReason::DEST_IN_SOURCE_CHAIN;
    }
  }

  const auto table_is_empty = [](const uint8_t* table) {
    return ReadAt<int32_t>(table, TABLE_HASH_COUNT_OFFSET) == 0
           && ReadAt<int32_t>(table, TABLE_INFO_COUNT_OFFSET) == 0;
  };
  const uint8_t* const dest_bytes = static_cast<const uint8_t*>(dest);
  for (std::size_t type = 0u; type < 5u; ++type) {
    if (!table_is_empty(dest_bytes + OWN_LAYER_TABLE_OFFSET + type * PARAMETER_TABLE_STRIDE)) {
      return CopyFallbackReason::DEST_LAYER_TABLE;
    }
  }
  for (int32_t i = 0; i < source_chain.count; ++i) {
    const uint8_t* const instance =
        static_cast<const uint8_t*>(source_chain.instances[static_cast<std::size_t>(i)]);
    for (std::size_t type = 0u; type < 3u; ++type) {
      if (!table_is_empty(instance + OWN_LAYER_TABLE_OFFSET + type * PARAMETER_TABLE_STRIDE)) {
        return CopyFallbackReason::SOURCE_LAYER_TABLE;
      }
    }
  }
  const uint8_t* const dest_base_bytes = static_cast<const uint8_t*>(dest_chain.base);
  const uint8_t* const source_base_bytes = static_cast<const uint8_t*>(source_chain.base);
  for (std::size_t type = 3u; type < 5u; ++type) {
    if (!table_is_empty(dest_base_bytes + BASE_TABLE_OFFSET + type * PARAMETER_TABLE_STRIDE)) {
      return CopyFallbackReason::BASE_SPECIAL_TABLES;
    }
  }

  struct BaseTypeTable {
    const uint8_t* hashes = nullptr;
    const uint8_t* infos = nullptr;
    const uint8_t* values = nullptr;
    int32_t count = 0;
  };
  std::array<BaseTypeTable, 3> dest_tables = {};
  std::array<BaseTypeTable, 3> source_tables = {};
  const auto load_base_tables = [&](const uint8_t* base,
                                    std::array<BaseTypeTable, 3>* tables) {
    for (std::size_t type = 0u; type < 3u; ++type) {
      const uint8_t* const table =
          base + BASE_TABLE_OFFSET + type * PARAMETER_TABLE_STRIDE;
      const uint8_t* const hashes = ReadAt<const uint8_t*>(table, TABLE_HASHES_OFFSET);
      const uint8_t* const infos = ReadAt<const uint8_t*>(table, TABLE_INFOS_OFFSET);
      const uint8_t* const values = ReadAt<const uint8_t*>(base, BASE_VALUE_OFFSETS[type]);
      const int32_t hash_count = ReadAt<int32_t>(table, TABLE_HASH_COUNT_OFFSET);
      const int32_t info_count = ReadAt<int32_t>(table, TABLE_INFO_COUNT_OFFSET);
      const int32_t value_count =
          ReadAt<int32_t>(base, BASE_VALUE_OFFSETS[type] + VALUE_ARRAY_COUNT_OFFSET);
      if (hash_count != info_count || hash_count != value_count
          || hash_count < 0 || hash_count > MAX_PARAMETER_COUNT) {
        return CopyFallbackReason::BASE_TABLE_COUNTS;
      }
      if (hash_count > 0 && (hashes == nullptr || infos == nullptr || values == nullptr)) {
        return CopyFallbackReason::BASE_TABLE_COUNTS;
      }
      for (int32_t i = 1; i < hash_count; ++i) {
        const std::size_t previous = static_cast<std::size_t>(i - 1);
        const std::size_t current = static_cast<std::size_t>(i);
        const uint64_t previous_hash = ReadAt<uint64_t>(hashes, previous * 8u);
        const uint64_t current_hash = ReadAt<uint64_t>(hashes, current * 8u);
        const uint8_t* const previous_info = infos + previous * INFO_SIZE;
        const uint8_t* const current_info = infos + current * INFO_SIZE;
        const uint8_t previous_association = ReadAt<uint8_t>(previous_info, 8);
        const uint8_t current_association = ReadAt<uint8_t>(current_info, 8);
        const int32_t previous_layer = ReadAt<int32_t>(previous_info, 0xC);
        const int32_t current_layer = ReadAt<int32_t>(current_info, 0xC);
        const bool ordered =
            previous_hash < current_hash
            || (previous_hash == current_hash
                && (previous_association < current_association
                    || (previous_association == current_association
                        && previous_layer <= current_layer)));
        if (!ordered) return CopyFallbackReason::UNSORTED_TABLE;
      }
      (*tables)[type] = {
          .hashes = hashes,
          .infos = infos,
          .values = values,
          .count = hash_count,
      };
    }
    return CopyFallbackReason::NONE;
  };
  reason = load_base_tables(dest_base_bytes, &dest_tables);
  if (reason != CopyFallbackReason::NONE) return reason;
  reason = load_base_tables(source_base_bytes, &source_tables);
  if (reason != CopyFallbackReason::NONE) return reason;

  for (std::size_t type = 0u; type < 3u; ++type) {
    const BaseTypeTable& dest_table = dest_tables[type];
    const BaseTypeTable& source_table = source_tables[type];
    ResolvedType& resolved = scratch->types[type];
    resolved.entries.clear();
    scratch->base_values.clear();
    int32_t list_count = 0;
    for (int32_t i = 0; i < dest_table.count; ++i) {
      const uint8_t* const info =
          dest_table.infos + static_cast<std::size_t>(i) * INFO_SIZE;
      if (ReadAt<uint8_t>(info, 8) == GLOBAL_ASSOCIATION) ++list_count;
    }
    resolved.entries.resize(static_cast<std::size_t>(list_count));
    scratch->base_values.resize(static_cast<std::size_t>(list_count));
    if (list_count == 0) continue;

    uint32_t capacity = 2u;
    while (capacity < static_cast<uint32_t>(list_count) * 2u) capacity <<= 1;
    if (scratch->slots.size() < capacity) scratch->slots.resize(capacity);
    for (uint32_t i = 0u; i < capacity; ++i) {
      scratch->slots[i].position = -1;
    }
    const uint32_t mask = capacity - 1u;
    const auto probe = [&](int32_t name_index, int32_t name_number, int32_t layer_index) {
      const uint64_t hash =
          (static_cast<uint64_t>(static_cast<uint32_t>(name_index)) * 0x9E3779B185EBCA87ull)
          ^ (static_cast<uint64_t>(static_cast<uint32_t>(name_number)) * 0xC2B2AE3D27D4EB4Full)
          ^ (static_cast<uint64_t>(static_cast<uint32_t>(layer_index)) * 0x165667B19E3779F9ull);
      uint32_t index = static_cast<uint32_t>(hash) & mask;
      for (;;) {
        const ResolveSlot& slot = scratch->slots[index];
        if (slot.position < 0) return index;
        if (slot.name_index == name_index && slot.name_number == name_number
            && slot.layer_index == layer_index) {
          return index;
        }
        index = (index + 1u) & mask;
      }
    };

    int32_t position = 0;
    int32_t source_index = 0;
    const std::size_t value_size = static_cast<std::size_t>(VALUE_SIZES[type]);
    for (int32_t i = 0; i < dest_table.count; ++i) {
      const uint8_t* const info =
          dest_table.infos + static_cast<std::size_t>(i) * INFO_SIZE;
      if (ReadAt<uint8_t>(info, 8) != GLOBAL_ASSOCIATION) continue;
      const int32_t name_index = ReadAt<int32_t>(info, 0);
      const int32_t name_number = ReadAt<int32_t>(info, 4);
      const int32_t layer_index = ReadAt<int32_t>(info, 0xC);
      const uint64_t hash =
          ReadAt<uint64_t>(dest_table.hashes, static_cast<std::size_t>(i) * 8u);
      while (source_index < source_table.count) {
        const uint8_t* const source_info =
            source_table.infos + static_cast<std::size_t>(source_index) * INFO_SIZE;
        const uint64_t source_hash =
            ReadAt<uint64_t>(source_table.hashes, static_cast<std::size_t>(source_index) * 8u);
        const uint8_t source_association = ReadAt<uint8_t>(source_info, 8);
        const int32_t source_layer = ReadAt<int32_t>(source_info, 0xC);
        const bool source_is_smaller =
            source_hash < hash
            || (source_hash == hash
                && (source_association < GLOBAL_ASSOCIATION
                    || (source_association == GLOBAL_ASSOCIATION
                        && source_layer < layer_index)));
        if (!source_is_smaller) break;
        ++source_index;
      }
      const uint8_t* base_value = nullptr;
      if (source_index < source_table.count) {
        const uint8_t* const source_info =
            source_table.infos + static_cast<std::size_t>(source_index) * INFO_SIZE;
        const uint64_t source_hash =
            ReadAt<uint64_t>(source_table.hashes, static_cast<std::size_t>(source_index) * 8u);
        if (source_hash == hash && ReadAt<uint8_t>(source_info, 8) == GLOBAL_ASSOCIATION
            && ReadAt<int32_t>(source_info, 0xC) == layer_index) {
          base_value = source_table.values
                       + static_cast<std::size_t>(source_index) * value_size;
        }
      }
      const uint32_t slot_index = probe(name_index, name_number, layer_index);
      ResolveSlot& slot = scratch->slots[slot_index];
      if (slot.position >= 0) return CopyFallbackReason::DUPLICATE_KEY;
      slot.name_index = name_index;
      slot.name_number = name_number;
      slot.layer_index = layer_index;
      slot.position = position;

      const std::size_t output_position = static_cast<std::size_t>(position);
      resolved.entries[output_position].info = info;
      resolved.entries[output_position].value = nullptr;
      scratch->base_values[output_position] = base_value;
      ++position;
    }

    int32_t remaining = position;
    for (int32_t i = 0; i < source_chain.count && remaining > 0; ++i) {
      const uint8_t* const instance =
          static_cast<const uint8_t*>(source_chain.instances[static_cast<std::size_t>(i)]);
      const std::size_t array_offset = ARRAY_OFFSETS[type];
      const uint8_t* const entries = ReadAt<const uint8_t*>(instance, array_offset);
      const int32_t entry_count =
          ReadAt<int32_t>(instance, array_offset + ARRAY_COUNT_OFFSET);
      if (entry_count <= 0) continue;
      if (entries == nullptr) return CopyFallbackReason::BASE_TABLE_COUNTS;
      const std::size_t entry_size = static_cast<std::size_t>(ENTRY_SIZES[type]);
      for (int32_t entry_index = 0; entry_index < entry_count; ++entry_index) {
        const uint8_t* const entry =
            entries + static_cast<std::size_t>(entry_index) * entry_size;
        if (ReadAt<uint8_t>(entry, 8) != GLOBAL_ASSOCIATION) continue;
        const int32_t name_index = ReadAt<int32_t>(entry, 0);
        const int32_t name_number = ReadAt<int32_t>(entry, 4);
        const int32_t layer_index = ReadAt<int32_t>(entry, 0xC);
        const uint32_t slot_index = probe(name_index, name_number, layer_index);
        const ResolveSlot& slot = scratch->slots[slot_index];
        if (slot.position < 0) continue;
        ResolvedEntry& resolved_entry =
            resolved.entries[static_cast<std::size_t>(slot.position)];
        if (resolved_entry.value != nullptr) continue;
        resolved_entry.value = entry + INFO_VALUE_OFFSET;
        if (--remaining == 0) break;
      }
    }
    for (std::size_t i = 0u; i < resolved.entries.size(); ++i) {
      if (resolved.entries[i].value == nullptr) {
        resolved.entries[i].value = scratch->base_values[i];
      }
    }
    std::size_t write = 0u;
    for (std::size_t i = 0u; i < resolved.entries.size(); ++i) {
      if (resolved.entries[i].value == nullptr) continue;
      resolved.entries[write] = resolved.entries[i];
      ++write;
    }
    resolved.entries.resize(write);
  }

  return CopyFallbackReason::NONE;
}

#ifdef FATE_EXTRA_TRACY
inline std::atomic<uint64_t> material_copies = 0u;
inline std::atomic<uint64_t> material_copies_fast = 0u;
inline std::atomic<uint64_t> material_copy_mismatches = 0u;
#endif

inline void __fastcall HookCopyMaterialValues(void* dest, void* source) {
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Copy material values");
#endif
  if (dest == nullptr || source == nullptr || source == dest) {
    state.copy_material_values(dest, source);
    return;
  }
#ifdef FATE_EXTRA_TRACY
  material_copies.fetch_add(1u, std::memory_order_relaxed);
#endif
  if (options::fast_material_copies == 0.f) {
    state.copy_material_values(dest, source);
    return;
  }

  const CopyFallbackReason reason = ResolveCopy(dest, source, &resolve_scratch);
  if (reason != CopyFallbackReason::NONE) {
#ifdef FATE_EXTRA_TRACY
    static std::atomic<bool> logged[static_cast<std::size_t>(CopyFallbackReason::COUNT)] = {};
    const std::size_t reason_index = static_cast<std::size_t>(reason);
    bool expected = false;
    if (logged[reason_index].compare_exchange_strong(expected, true, std::memory_order_relaxed)) {
      const char* reason_text = "";
      switch (reason) {
        case CopyFallbackReason::DEST_VTABLE:
          reason_text = "destination is not a material instance";
          break;
        case CopyFallbackReason::CHAIN_VTABLE:
          reason_text = "material instance chain has an unknown vtable";
          break;
        case CopyFallbackReason::CHAIN_NULL_PARENT:
          reason_text = "material instance chain has a null parent";
          break;
        case CopyFallbackReason::CHAIN_TOO_DEEP:
          reason_text = "material instance chain exceeds 16 levels";
          break;
        case CopyFallbackReason::DEST_IN_SOURCE_CHAIN:
          reason_text = "destination is in the source chain";
          break;
        case CopyFallbackReason::DEST_LAYER_TABLE:
          reason_text = "destination layer table is not empty";
          break;
        case CopyFallbackReason::SOURCE_LAYER_TABLE:
          reason_text = "source chain layer table is not empty";
          break;
        case CopyFallbackReason::BASE_SPECIAL_TABLES:
          reason_text = "base material has font or runtime virtual texture entries";
          break;
        case CopyFallbackReason::BASE_TABLE_COUNTS:
          reason_text = "base material table counts or data pointers are invalid";
          break;
        case CopyFallbackReason::UNSORTED_TABLE:
          reason_text = "base material parameter table is not sorted";
          break;
        case CopyFallbackReason::DUPLICATE_KEY:
          reason_text = "same parameter key appears twice";
          break;
        case CopyFallbackReason::NONE:
        case CopyFallbackReason::COUNT:
          break;
      }
      renodx::utils::log::w(
          "fate-extra material_copies: using original copy: ", reason_text);
    }
#endif
    state.copy_material_values(dest, source);
    return;
  }

  state.clear_material_values(dest, 1u);
  for (std::size_t type = 0u; type < 3u; ++type) {
    const auto& entries = resolve_scratch.types[type].entries;
    if (entries.empty()) continue;
    uint8_t* const array = static_cast<uint8_t*>(dest) + ARRAY_OFFSETS[type];
    const int32_t count = static_cast<int32_t>(entries.size());
    state.resize[type](array, count);
    uint8_t* const data = ReadAt<uint8_t*>(array, 0);
    const std::size_t entry_size = static_cast<std::size_t>(ENTRY_SIZES[type]);
    const std::size_t value_size = static_cast<std::size_t>(VALUE_SIZES[type]);
    for (std::size_t i = 0u; i < entries.size(); ++i) {
      uint8_t* const entry = data + i * entry_size;
      std::memcpy(entry, entries[i].info, ENTRY_INFO_SIZE);
      std::memcpy(entry + INFO_VALUE_OFFSET, entries[i].value, value_size);
      std::memset(entry + INFO_VALUE_OFFSET + value_size, 0, INFO_VALUE_SIZE);
    }
    std::memcpy(array + ARRAY_COUNT_OFFSET, &count, sizeof(count));
  }
  state.notify_material_values(dest);

#ifdef FATE_EXTRA_TRACY
  material_copies_fast.fetch_add(1u, std::memory_order_relaxed);
  static thread_local uint64_t check_counter = 0u;
  if ((++check_counter % 8u) == 0u) {
    ZoneScopedN("Check material copy");
    static thread_local std::array<std::vector<uint8_t>, 3> saved_entries;
    static thread_local std::array<int32_t, 3> saved_counts = {};
    for (std::size_t type = 0u; type < 3u; ++type) {
      const uint8_t* const array = static_cast<const uint8_t*>(dest) + ARRAY_OFFSETS[type];
      const int32_t count = ReadAt<int32_t>(array, ARRAY_COUNT_OFFSET);
      saved_counts[type] = count;
      saved_entries[type].clear();
      if (count <= 0) continue;
      const uint8_t* const data = ReadAt<const uint8_t*>(array, 0);
      const std::size_t byte_count =
          static_cast<std::size_t>(count) * static_cast<std::size_t>(ENTRY_SIZES[type]);
      saved_entries[type].resize(byte_count);
      if (data != nullptr) std::memcpy(saved_entries[type].data(), data, byte_count);
    }
    state.copy_material_values(dest, source);
    bool mismatch = false;
    int32_t mismatch_type = 0;
    int32_t mismatch_position = 0;
    int32_t mismatch_name_index = -1;
    for (std::size_t type = 0u; type < 3u && !mismatch; ++type) {
      const uint8_t* const array = static_cast<const uint8_t*>(dest) + ARRAY_OFFSETS[type];
      const int32_t count = ReadAt<int32_t>(array, ARRAY_COUNT_OFFSET);
      const uint8_t* const data = count > 0 ? ReadAt<const uint8_t*>(array, 0) : nullptr;
      if (count != saved_counts[type]) {
        mismatch = true;
        mismatch_type = static_cast<int32_t>(type);
        mismatch_position = std::min(saved_counts[type], count);
        if (mismatch_position < 0) mismatch_position = 0;
        if (mismatch_position < saved_counts[type] && !saved_entries[type].empty()) {
          mismatch_name_index = ReadAt<int32_t>(
              saved_entries[type].data()
                  + static_cast<std::size_t>(mismatch_position)
                        * static_cast<std::size_t>(ENTRY_SIZES[type]),
              0);
        } else if (data != nullptr && mismatch_position < count) {
          mismatch_name_index = ReadAt<int32_t>(
              data + static_cast<std::size_t>(mismatch_position)
                         * static_cast<std::size_t>(ENTRY_SIZES[type]),
              0);
        }
        break;
      }
      if (count <= 0) continue;
      if (data == nullptr) {
        mismatch = true;
        mismatch_type = static_cast<int32_t>(type);
        mismatch_name_index = ReadAt<int32_t>(saved_entries[type].data(), 0);
        break;
      }
      const std::size_t entry_size = static_cast<std::size_t>(ENTRY_SIZES[type]);
      for (int32_t i = 0; i < count; ++i) {
        const uint8_t* const expected =
            saved_entries[type].data() + static_cast<std::size_t>(i) * entry_size;
        const uint8_t* const actual =
            data + static_cast<std::size_t>(i) * entry_size;
        bool differs = false;
        for (std::size_t byte = 0u; byte < entry_size; ++byte) {
          if (byte >= 9u && byte <= 0xBu) continue;
          if (expected[byte] != actual[byte]) {
            differs = true;
            break;
          }
        }
        if (differs) {
          mismatch = true;
          mismatch_type = static_cast<int32_t>(type);
          mismatch_position = i;
          mismatch_name_index = ReadAt<int32_t>(expected, 0);
          break;
        }
      }
    }
    if (mismatch) {
      material_copy_mismatches.fetch_add(1u, std::memory_order_relaxed);
      static std::atomic<uint32_t> mismatch_log_count = 0u;
      if (mismatch_log_count.fetch_add(1u, std::memory_order_relaxed) < 10u) {
        renodx::utils::log::w(
            "fate-extra material_copies: check mismatch type ", mismatch_type,
            " position ", mismatch_position, " name index ", mismatch_name_index);
      }
    }
  }
#endif
}

inline constexpr std::array<int, 32> COPY_MATERIAL_VALUES_PATTERN = {
    0x48, 0x85, 0xD2, 0x0F, 0x84, 0x3F, 0x06, 0x00, 0x00, 0x48, 0x8B, 0xC4, 0x55, 0x41, 0x54, 0x41,
    0x56, 0x48, 0x8D, 0x68, 0xA1, 0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xE2, 0x4C,
};
inline constexpr std::array<int, 72> LANDSCAPE_INSTANCE_CONSTRUCTOR_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, -1, -1, -1, -1, 0x48, 0x8D,
    0x05, -1, -1, -1, -1, 0x48, 0x89, 0x03, 0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48,
    0x89, 0x43, 0x28, 0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x43, 0x30, 0x33, 0xC0,
    0x83, 0xA3, 0x30, 0x03, 0x00, 0x00, 0xFE, 0x48, 0x89, 0x83, 0x20, 0x03, 0x00, 0x00, 0x48, 0x89,
    0x83, 0x28, 0x03, 0x00, 0x00, 0x48, 0x8B, 0xC3,
};
inline constexpr std::array<int, 69> DYNAMIC_INSTANCE_CONSTRUCTOR_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, -1, -1, -1, -1, 0x48, 0x8D,
    0x05, -1, -1, -1, -1, 0x48, 0x89, 0x03, 0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48,
    0x89, 0x43, 0x28, 0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x43, 0x30, 0x33, 0xC0,
    0x48, 0x89, 0x83, 0x18, 0x03, 0x00, 0x00, 0x48, 0x89, 0x83, 0x20, 0x03, 0x00, 0x00, 0x48, 0x89,
    0x83, 0x38, 0x03, 0x00, 0x00,
};
inline constexpr std::array<int, 63> BASE_MATERIAL_CONSTRUCTOR_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48,
    0x8B, 0xF9, 0xE8, -1, -1, -1, -1, 0x33, 0xF6, 0x48, 0x8D, 0x05, -1, -1, -1, -1,
    0x48, 0x89, 0x07, 0x48, 0x8D, 0x9F, 0x88, 0x02, 0x00, 0x00, 0x48, 0x8D, 0x05, -1, -1, -1,
    -1, 0x48, 0x89, 0xB7, 0xE8, 0x00, 0x00, 0x00, 0x48, 0x89, 0x47, 0x28, 0x48, 0x8B, 0xCB,
};
inline constexpr std::size_t COPY_CLEAR_CALL_OFFSET = 0x41;
inline constexpr std::size_t COPY_NOTIFY_CALL_OFFSET = 0x5F3;
inline constexpr std::size_t CLEAR_SCALAR_RESIZE_CALL_OFFSET = 0x28;
inline constexpr std::size_t CLEAR_VECTOR_RESIZE_CALL_OFFSET = 0x3E;
inline constexpr std::size_t CLEAR_TEXTURE_RESIZE_CALL_OFFSET = 0x58;

inline constexpr std::array<pattern_scan::ByteCheck, 17> COPY_MATERIAL_VALUES_CHECKS = {{
    {0x1FE, "\x49\x63\xB6\xF0\x00\x00\x00"sv},
    {0x226, "\x49\x8B\x86\xE8\x00\x00\x00"sv},
    {0x278, "\x48\x83\xC3\x10"sv},
    {0x327, "\x49\x63\xB6\x00\x01\x00\x00"sv},
    {0x357, "\x49\x03\x8E\xF8\x00\x00\x00"sv},
    {0x44B, "\x49\x63\xB6\x10\x01\x00\x00"sv},
    {0x473, "\x49\x8B\x86\x08\x01\x00\x00"sv},
    {0x067, "\xFF\x90\x30\x03\x00\x00"sv},
    {0x0C7, "\xFF\x90\xE8\x03\x00\x00"sv},
    {0x19B, "\xFF\x90\x10\x03\x00\x00"sv},
    {0x1F4, "\xFF\x90\xA8\x03\x00\x00"sv},
    {0x2C3, "\xFF\x90\x18\x03\x00\x00"sv},
    {0x31D, "\xFF\x90\xB8\x03\x00\x00"sv},
    {0x3EB, "\xFF\x90\x20\x03\x00\x00"sv},
    {0x441, "\xFF\x90\xD8\x03\x00\x00"sv},
    {0x50E, "\xFF\x90\x28\x03\x00\x00"sv},
    {0x561, "\xFF\x90\xE0\x03\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 4> CLEAR_MATERIAL_VALUES_CHECKS = {{
    {0x00, "\x48\x89\x5C\x24\x18\x48\x89\x74\x24\x20\x57\x48\x83\xEC\x40\x33"sv},
    {0x14, "\x48\x81\xC1\xE8\x00\x00\x00"sv},
    {0x2D, "\x48\x8D\x8F\xF8\x00\x00\x00"sv},
    {0x47, "\x48\x8D\x8F\x08\x01\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 2> NOTIFY_MATERIAL_VALUES_CHECKS = {{
    {0x00, "\x48\x8B\xC4\x48\x83\xEC\x68\x48\x89\x58\x10\x48\x8B\x99\xD8\x00"sv},
    {0x0B, "\x48\x8B\x99\xD8\x00\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 3> SCALAR_RESIZE_CHECKS = {{
    {0x00, "\x48\x89\x5C\x24\x08\x57\x48\x83\xEC\x20\x48\x63\xDA\x48\x8B\xF9"sv},
    {0x5D, "\x48\x8D\x14\xC0"sv},
    {0x61, "\x48\xC1\xE2\x02"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 3> VECTOR_RESIZE_CHECKS = {{
    {0x00, "\x48\x89\x5C\x24\x08\x57\x48\x83\xEC\x20\x48\x63\xDA\x48\x8B\xF9"sv},
    {0x5D, "\x48\x8D\x14\x40"sv},
    {0x61, "\x48\xC1\xE2\x04"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 3> TEXTURE_RESIZE_CHECKS = {{
    {0x00, "\x48\x89\x5C\x24\x08\x57\x48\x83\xEC\x20\x48\x63\xDA\x48\x8B\xF9"sv},
    {0x5D, "\x48\x8D\x14\x80"sv},
    {0x61, "\x48\xC1\xE2\x03"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 2> LANDSCAPE_INSTANCE_CONSTRUCTOR_CHECKS = {{
    {0x0E, "\x48\x8D\x05"sv},
    {0x15, "\x48\x89\x03"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 3> CONSTANT_INSTANCE_CONSTRUCTOR_CHECKS = {{
    {0x0E, "\x48\x8D\x05"sv},
    {0x15, "\x48\xC7\x83\x18\x03\x00\x00\x00\x00\x00\x00"sv},
    {0x20, "\x48\x89\x03"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 3> INSTANCE_CONSTRUCTOR_CHECKS = {{
    {0xBA, "\x48\x8D\x05"sv},
    {0xC1, "\x48\x89\x03"sv},
    {0xC4, "\x48\x8D\x8B\x90\x01\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 2> DYNAMIC_INSTANCE_CONSTRUCTOR_CHECKS = {{
    {0x0E, "\x48\x8D\x05"sv},
    {0x15, "\x48\x89\x03"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 3> BASE_MATERIAL_CONSTRUCTOR_CHECKS = {{
    {0x19, "\x48\x8D\x05"sv},
    {0x20, "\x48\x89\x07"sv},
    {0x23, "\x48\x8D\x9F\x88\x02\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 9> INSTANCE_SCALAR_GETTER_CHECKS = {{
    {0x14, "\x48\x63\x81\xF0\x00\x00\x00"sv},
    {0x32, "\x4C\x8B\x8F\xE8\x00\x00\x00"sv},
    {0x40, "\x41\x39\x49\x04"sv},
    {0x50, "\x41\x39\x41\x0C"sv},
    {0x5A, "\x41\x38\x41\x08"sv},
    {0x63, "\x49\x83\xC1\x24"sv},
    {0x77, "\x48\x8D\x8F\x90\x01\x00\x00"sv},
    {0xA0, "\x41\x8B\x41\x10"sv},
    {0xAB, "\x48\x8B\x8F\xD8\x00\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 4> INSTANCE_VECTOR_GETTER_CHECKS = {{
    {0x14, "\x48\x63\x81\x00\x01\x00\x00"sv},
    {0x32, "\x4C\x8B\x8F\xF8\x00\x00\x00"sv},
    {0x63, "\x49\x83\xC1\x30"sv},
    {0xA8, "\x41\x0F\x10\x41\x10"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 4> INSTANCE_TEXTURE_GETTER_CHECKS = {{
    {0x14, "\x48\x63\x81\x10\x01\x00\x00"sv},
    {0x32, "\x4C\x8B\x86\x08\x01\x00\x00"sv},
    {0x63, "\x49\x83\xC0\x28"sv},
    {0xA5, "\x49\x8B\x40\x10"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 2> BASE_SCALAR_GETTER_CHECKS = {{
    {0x18, "\x48\x81\xC1\x88\x02\x00\x00"sv},
    {0x2E, "\x48\x8B\x83\x78\x03\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 2> BASE_VECTOR_GETTER_CHECKS = {{
    {0x1F, "\xBA\x01\x00\x00\x00"sv},
    {0x31, "\x48\x8B\x83\x88\x03\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 2> BASE_TEXTURE_GETTER_CHECKS = {{
    {0x1F, "\xBA\x02\x00\x00\x00"sv},
    {0x2E, "\x48\x8B\x8F\x98\x03\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 1> BASE_TYPE3_GETTER_CHECKS = {{
    {0x0F, "\xBA\x03\x00\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 1> BASE_TYPE4_GETTER_CHECKS = {{
    {0x0F, "\xBA\x04\x00\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 1> INSTANCE_SLOT280_FUNCTION_CHECKS = {{
    {0x3B, "\xFF\x90\x80\x02\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 5> PARAMETER_TABLE_SEARCH_CHECKS = {{
    {0x15, "\x48\x8D\x1C\x40"sv},
    {0x24, "\x48\xC1\xE3\x04"sv},
    {0x4C, "\x44\x3B\x4B\x08"sv},
    {0x52, "\x48\x8B\x13"sv},
    {0x63, "\x48\x8B\x53\x10"sv},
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
          "fate-extra material_copies: main module .text section is unavailable; "
          "Fast Material Copies unavailable.");
      return;
    }
    const uint8_t* const copy_target =
        pattern_scan::FindUniquePattern(text.begin, text.size, COPY_MATERIAL_VALUES_PATTERN);
    const uint8_t* const landscape_constructor = pattern_scan::FindUniquePattern(
        text.begin, text.size, LANDSCAPE_INSTANCE_CONSTRUCTOR_PATTERN);
    const uint8_t* const dynamic_constructor = pattern_scan::FindUniquePattern(
        text.begin, text.size, DYNAMIC_INSTANCE_CONSTRUCTOR_PATTERN);
    const uint8_t* const base_constructor = pattern_scan::FindUniquePattern(
        text.begin, text.size, BASE_MATERIAL_CONSTRUCTOR_PATTERN);
    if (copy_target == nullptr || landscape_constructor == nullptr
        || dynamic_constructor == nullptr || base_constructor == nullptr) {
      renodx::utils::log::w(
          "fate-extra material_copies: copy material values or constructor patterns not found; "
          "Fast Material Copies unavailable.");
      return;
    }
    const HMODULE module = GetModuleHandleW(nullptr);
    if (module == nullptr) {
      renodx::utils::log::w(
          "fate-extra material_copies: main module is unavailable; "
          "Fast Material Copies unavailable.");
      return;
    }
    const auto* const module_base = reinterpret_cast<const uint8_t*>(module);
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
      renodx::utils::log::w(
          "fate-extra material_copies: main module headers are invalid; "
          "Fast Material Copies unavailable.");
      return;
    }
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE
        || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
      renodx::utils::log::w(
          "fate-extra material_copies: main module headers are invalid; "
          "Fast Material Copies unavailable.");
      return;
    }
    const uintptr_t image_begin = reinterpret_cast<uintptr_t>(module_base);
    const std::size_t image_size = nt->OptionalHeader.SizeOfImage;

    const uint8_t* const clear_target =
        pattern_scan::ResolveCall(text, copy_target + COPY_CLEAR_CALL_OFFSET);
    const uint8_t* const notify_target =
        pattern_scan::ResolveCall(text, copy_target + COPY_NOTIFY_CALL_OFFSET);
    const uint8_t* const scalar_resize_target =
        clear_target != nullptr
            ? pattern_scan::ResolveCall(text, clear_target + CLEAR_SCALAR_RESIZE_CALL_OFFSET)
            : nullptr;
    const uint8_t* const vector_resize_target =
        clear_target != nullptr
            ? pattern_scan::ResolveCall(text, clear_target + CLEAR_VECTOR_RESIZE_CALL_OFFSET)
            : nullptr;
    const uint8_t* const texture_resize_target =
        clear_target != nullptr
            ? pattern_scan::ResolveCall(text, clear_target + CLEAR_TEXTURE_RESIZE_CALL_OFFSET)
            : nullptr;
    const uint8_t* const constant_constructor =
        pattern_scan::ResolveCall(text, landscape_constructor + 0x9);
    const uint8_t* const instance_constructor =
        constant_constructor != nullptr
            ? pattern_scan::ResolveCall(text, constant_constructor + 0x9)
            : nullptr;
    const uint8_t* const dynamic_instance_constructor =
        pattern_scan::ResolveCall(text, dynamic_constructor + 0x9);

    const uint8_t* const landscape_vtable =
        pattern_scan::ResolveRelative(landscape_constructor + 0xE + 3);
    const uint8_t* const constant_vtable =
        constant_constructor != nullptr
            ? pattern_scan::ResolveRelative(constant_constructor + 0xE + 3)
            : nullptr;
    const uint8_t* const instance_vtable =
        instance_constructor != nullptr
            ? pattern_scan::ResolveRelative(instance_constructor + 0xBA + 3)
            : nullptr;
    const uint8_t* const dynamic_vtable =
        pattern_scan::ResolveRelative(dynamic_constructor + 0xE + 3);
    const uint8_t* const base_vtable =
        pattern_scan::ResolveRelative(base_constructor + 0x19 + 3);

    bool valid =
        pattern_scan::MatchesAll(text, copy_target, COPY_MATERIAL_VALUES_CHECKS)
        && pattern_scan::MatchesAll(text, clear_target, CLEAR_MATERIAL_VALUES_CHECKS)
        && pattern_scan::MatchesAll(text, notify_target, NOTIFY_MATERIAL_VALUES_CHECKS)
        && pattern_scan::MatchesAll(text, scalar_resize_target, SCALAR_RESIZE_CHECKS)
        && pattern_scan::MatchesAll(text, vector_resize_target, VECTOR_RESIZE_CHECKS)
        && pattern_scan::MatchesAll(text, texture_resize_target, TEXTURE_RESIZE_CHECKS)
        && pattern_scan::MatchesAll(
            text, landscape_constructor, LANDSCAPE_INSTANCE_CONSTRUCTOR_CHECKS)
        && pattern_scan::MatchesAll(
            text, constant_constructor, CONSTANT_INSTANCE_CONSTRUCTOR_CHECKS)
        && pattern_scan::MatchesAll(text, instance_constructor, INSTANCE_CONSTRUCTOR_CHECKS)
        && pattern_scan::MatchesAll(
            text, dynamic_constructor, DYNAMIC_INSTANCE_CONSTRUCTOR_CHECKS)
        && pattern_scan::MatchesAll(
            text, base_constructor, BASE_MATERIAL_CONSTRUCTOR_CHECKS)
        && dynamic_instance_constructor != nullptr
        && dynamic_instance_constructor == instance_constructor
        && landscape_vtable != nullptr && constant_vtable != nullptr
        && instance_vtable != nullptr && dynamic_vtable != nullptr && base_vtable != nullptr;

    const auto in_image = [&](const void* pointer, std::size_t size) {
      const uintptr_t address = reinterpret_cast<uintptr_t>(pointer);
      return pointer != nullptr && address >= image_begin && image_size >= size
             && address - image_begin <= image_size - size;
    };
    const std::array<const void*, 4> instance_vtables = {
        landscape_vtable, instance_vtable, dynamic_vtable, constant_vtable};
    if (valid) {
      for (const void* vtable : instance_vtables) {
        if (!in_image(vtable, 0x3E8u + sizeof(void*))) {
          valid = false;
          break;
        }
      }
      if (valid && !in_image(base_vtable, 0x3E8u + sizeof(void*))) {
        valid = false;
      }
    }
    if (valid) {
      for (const std::size_t slot : VTABLE_CHECK_SLOTS) {
        const uint8_t* const reference =
            ReadAt<const uint8_t*>(instance_vtables[0], slot);
        if (!pattern_scan::MatchesAll(
                text, reference, std::span<const pattern_scan::ByteCheck>{})) {
          valid = false;
          break;
        }
        for (std::size_t i = 1u; i < instance_vtables.size(); ++i) {
          if (ReadAt<const void*>(instance_vtables[i], slot) !=
              static_cast<const void*>(reference)) {
            valid = false;
            break;
          }
        }
        if (!valid) break;
      }
    }
    if (valid) {
      const uint8_t* const instance_scalar_getter =
          ReadAt<const uint8_t*>(instance_vtables[0], GETTER_SLOTS[0]);
      const uint8_t* const instance_vector_getter =
          ReadAt<const uint8_t*>(instance_vtables[0], GETTER_SLOTS[1]);
      const uint8_t* const instance_texture_getter =
          ReadAt<const uint8_t*>(instance_vtables[0], GETTER_SLOTS[2]);
      const uint8_t* const base_scalar_getter =
          ReadAt<const uint8_t*>(base_vtable, GETTER_SLOTS[0]);
      const uint8_t* const base_vector_getter =
          ReadAt<const uint8_t*>(base_vtable, GETTER_SLOTS[1]);
      const uint8_t* const base_texture_getter =
          ReadAt<const uint8_t*>(base_vtable, GETTER_SLOTS[2]);
      valid =
          pattern_scan::MatchesAll(
              text, instance_scalar_getter, INSTANCE_SCALAR_GETTER_CHECKS)
          && pattern_scan::MatchesAll(
              text, instance_vector_getter, INSTANCE_VECTOR_GETTER_CHECKS)
          && pattern_scan::MatchesAll(
              text, instance_texture_getter, INSTANCE_TEXTURE_GETTER_CHECKS)
          && pattern_scan::MatchesAll(text, base_scalar_getter, BASE_SCALAR_GETTER_CHECKS)
          && pattern_scan::MatchesAll(text, base_vector_getter, BASE_VECTOR_GETTER_CHECKS)
          && pattern_scan::MatchesAll(text, base_texture_getter, BASE_TEXTURE_GETTER_CHECKS)
          && pattern_scan::MatchesAll(
              text, ReadAt<const uint8_t*>(base_vtable, 0x330), BASE_TYPE3_GETTER_CHECKS)
          && pattern_scan::MatchesAll(
              text, ReadAt<const uint8_t*>(base_vtable, 0x328), BASE_TYPE4_GETTER_CHECKS)
          && pattern_scan::MatchesAll(
              text, ReadAt<const uint8_t*>(instance_vtables[0], 0x280),
              INSTANCE_SLOT280_FUNCTION_CHECKS);
      if (valid) {
        const uint8_t* const parameter_search_instance =
            pattern_scan::ResolveCall(text, instance_scalar_getter + 0x83);
        const uint8_t* const parameter_search_base =
            pattern_scan::ResolveCall(text, base_scalar_getter + 0x21);
        valid = parameter_search_instance != nullptr
                && parameter_search_instance == parameter_search_base
                && pattern_scan::MatchesAll(
                    text, parameter_search_instance, PARAMETER_TABLE_SEARCH_CHECKS);
      }
    }
    if (!valid) {
      renodx::utils::log::w(
          "fate-extra material_copies: constructor, target, vtable or getter checks do not "
          "match; Fast Material Copies unavailable.");
      return;
    }

    state.copy_material_values =
        reinterpret_cast<CopyMaterialValues>(const_cast<uint8_t*>(copy_target));
    state.clear_material_values =
        reinterpret_cast<ClearMaterialValues>(const_cast<uint8_t*>(clear_target));
    state.notify_material_values =
        reinterpret_cast<NotifyMaterialValues>(const_cast<uint8_t*>(notify_target));
    state.resize = {
        reinterpret_cast<ResizeArray>(const_cast<uint8_t*>(scalar_resize_target)),
        reinterpret_cast<ResizeArray>(const_cast<uint8_t*>(vector_resize_target)),
        reinterpret_cast<ResizeArray>(const_cast<uint8_t*>(texture_resize_target)),
    };
    state.instance_vtables = instance_vtables;
    state.base_vtable = base_vtable;
  }

  if (state.copy_material_values == nullptr
      || state.clear_material_values == nullptr
      || state.notify_material_values == nullptr
      || state.resize[0] == nullptr || state.resize[1] == nullptr
      || state.resize[2] == nullptr || state.base_vtable == nullptr
      || state.instance_vtables[0] == nullptr) {
    return;
  }
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(
            &state.copy_material_values, &HookCopyMaterialValues),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.copy_material_values = nullptr;
    state.clear_material_values = nullptr;
    state.notify_material_values = nullptr;
    state.resize = {};
    state.instance_vtables = {};
    state.base_vtable = nullptr;
    state.device = nullptr;
    renodx::utils::log::e(
        "fate-extra material_copies: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.copy_material_values != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(
              &state.copy_material_values, &HookCopyMaterialValues),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e(
        "fate-extra material_copies: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::material_copies
