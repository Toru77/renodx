#pragma once

#ifdef FATE_EXTRA_TRACY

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
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./pattern_scan.hpp"
#include "./profiling.hpp"

namespace fate_extra::material_stats {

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

struct State {
  SetParameter set_scalar = nullptr;
  SetParameter set_vector = nullptr;
  Invalidate invalidate = nullptr;
  FillUniformBuffer fill_uniform_buffer = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline thread_local bool inside_setter = false;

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
  uint32_t logged_wrong_skips = 0u;
};
inline Records records;

// Caller holds records.mutex.
inline void TrimRecords() {
  if (records.proxies.size() > 8192u || records.caches.size() > 8192u) {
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
  {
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
  {
    const std::unique_lock lock(profiling::frame_stats.mutex);
    profiling::frame_stats.values.material_parameter_sets += 1u;
  }
}

inline void __fastcall HookSetScalar(const SetCommand* command, void* command_list) {
  RecordParameterSet(command, false);
  inside_setter = true;
  state.set_scalar(command, command_list);
  inside_setter = false;
}

inline void __fastcall HookSetVector(const SetCommand* command, void* command_list) {
  RecordParameterSet(command, true);
  inside_setter = true;
  state.set_vector(command, command_list);
  inside_setter = false;
}

inline void __fastcall HookInvalidate(void* proxy, bool recreate) {
  if (!inside_setter) {
    const std::unique_lock lock(records.mutex);
    auto& proxy_state = records.proxies[proxy];
    proxy_state.last_change = ++records.tick;
    proxy_state.other = true;
    TrimRecords();
  }
  state.invalidate(proxy, recreate);
}

inline void __fastcall HookFillUniformBuffer(
    const void* expression_set, const void* context, const void* cache,
    uint8_t* buffer, int32_t size) {
  if (size > 0 && buffer != nullptr) {
    std::memset(buffer, 0, static_cast<std::size_t>(size));
  }
  const auto start = std::chrono::steady_clock::now();
  state.fill_uniform_buffer(expression_set, context, cache, buffer, size);
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();

  bool first = false;
  bool other = false;
  bool used = false;
  bool unused = false;
  bool unchanged = false;
  bool wrong_skip = false;
  bool parent_changed = false;
  uint64_t absent_parameters = 0u;
  std::string wrong_skip_message;
  if (cache != nullptr && context != nullptr) {
    const std::size_t byte_count = size > 0 ? static_cast<std::size_t>(size) : 0u;
    const void* const uniform_buffer = ReadAt<const void*>(cache, 0x0);
    const void* const shader_map = ReadAt<const void*>(cache, 0x50);
    void* const proxy = ReadAt<void*>(context, 0x0);

    const std::unique_lock lock(records.mutex);
    const auto cache_it = records.caches.find(cache);
    const bool has_record = cache_it != records.caches.end();
    first = !has_record
            || uniform_buffer == nullptr
            || cache_it->second.uniform_buffer != uniform_buffer
            || cache_it->second.expression_set != expression_set
            || cache_it->second.shader_map != shader_map
            || cache_it->second.bytes.size() != byte_count;

    ProxyState* proxy_state = nullptr;
    if (proxy != nullptr) {
      const auto proxy_it = records.proxies.find(proxy);
      if (proxy_it != records.proxies.end()) {
        proxy_state = &proxy_it->second;
      }
    }

    bool any_present = false;
    if (!first && proxy_state != nullptr && !proxy_state->pending.empty()) {
      const uint8_t* scalar_table = nullptr;
      int32_t scalar_count = 0;
      const uint8_t* vector_table = nullptr;
      int32_t vector_count = 0;
      if (expression_set != nullptr) {
        scalar_table = DecodeExpressionPointer(expression_set, 0x20);
        scalar_count = ReadAt<int32_t>(expression_set, 0x28);
        vector_table = DecodeExpressionPointer(expression_set, 0x30);
        vector_count = ReadAt<int32_t>(expression_set, 0x38);
      }
      for (const auto& parameter : proxy_state->pending) {
        bool found = false;
        if (parameter.is_vector) {
          if (vector_table != nullptr) {
            for (int32_t i = 0; i < vector_count; ++i) {
              const ParameterInfo entry = ReadAt<ParameterInfo>(
                  vector_table, static_cast<std::size_t>(i) * 0x24u);
              if (entry == parameter.info) {
                found = true;
                break;
              }
            }
          }
        } else if (scalar_table != nullptr) {
          for (int32_t i = 0; i < scalar_count; ++i) {
            const ParameterInfo entry = ReadAt<ParameterInfo>(
                scalar_table, static_cast<std::size_t>(i) * 0x18u);
            if (entry == parameter.info) {
              found = true;
              break;
            }
          }
        }
        if (found) {
          any_present = true;
        } else {
          absent_parameters += 1u;
        }
      }
    }

    if (!first) {
      const bool has_virtual_textures =
          expression_set != nullptr && ReadAt<int32_t>(expression_set, 0xC8) > 0;
      if (proxy_state == nullptr || proxy_state->other || proxy_state->pending.empty()
          || has_virtual_textures) {
        other = true;
      } else if (any_present) {
        used = true;
      } else {
        unused = true;
      }
      unchanged = byte_count == cache_it->second.bytes.size()
                  && (byte_count == 0u
                      || (buffer != nullptr
                          && std::memcmp(buffer, cache_it->second.bytes.data(), byte_count) == 0));
    }

    if (unused && !unchanged) {
      wrong_skip = true;
      const uint64_t last_fill_tick = cache_it->second.last_fill_tick;
      const uintptr_t module_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
      const uintptr_t material_instance_vtable =
          module_base != 0u ? module_base + 0x5222C40u : 0u;
      void* current_proxy = proxy;
      for (int step = 0; step < 16 && current_proxy != nullptr; ++step) {
        const void* const vtable = ReadAt<const void*>(current_proxy, 0x0);
        if (material_instance_vtable == 0u
            || reinterpret_cast<uintptr_t>(vtable) != material_instance_vtable) {
          break;
        }
        void* const parent = ReadAt<void*>(current_proxy, 0x90);
        if (parent == nullptr) break;
        const auto parent_it = records.proxies.find(parent);
        if (parent_it != records.proxies.end()
            && parent_it->second.last_change > last_fill_tick) {
          parent_changed = true;
        }
        current_proxy = parent;
      }
      if (records.logged_wrong_skips < 40u) {
        ++records.logged_wrong_skips;
        std::size_t diff_offset = 0u;
        while (diff_offset < byte_count
               && buffer[diff_offset] == cache_it->second.bytes[diff_offset]) {
          ++diff_offset;
        }
        uint32_t old_value = 0u;
        uint32_t new_value = 0u;
        const std::size_t copy_size = std::min<std::size_t>(4u, byte_count - diff_offset);
        std::memcpy(&old_value, cache_it->second.bytes.data() + diff_offset, copy_size);
        std::memcpy(&new_value, buffer + diff_offset, copy_size);
        wrong_skip_message = renodx::utils::log::BuildString(
            "fate-extra material_stats: wrong skip proxy=", renodx::utils::log::AsPtr(proxy),
            " size=", size,
            " offset=", diff_offset,
            " old=", renodx::utils::log::AsHex(old_value),
            " new=", renodx::utils::log::AsHex(new_value),
            " pending=", proxy_state->pending.size(),
            " name_index=", proxy_state->pending.front().info.name_index,
            " parent_changed=", (parent_changed ? "yes" : "no"));
      }
    }

    auto& updated_record = records.caches[cache];
    updated_record.expression_set = expression_set;
    updated_record.shader_map = shader_map;
    updated_record.uniform_buffer = uniform_buffer;
    updated_record.bytes.resize(byte_count);
    if (byte_count > 0u && buffer != nullptr) {
      std::memcpy(updated_record.bytes.data(), buffer, byte_count);
    }
    updated_record.last_fill_tick = records.tick;
    if (proxy_state != nullptr) {
      proxy_state->pending.clear();
      proxy_state->other = false;
    }
    TrimRecords();
  }

  if (!wrong_skip_message.empty()) {
    renodx::utils::log::w(wrong_skip_message);
  }
  {
    const std::unique_lock lock(profiling::frame_stats.mutex);
    auto& values = profiling::frame_stats.values;
    values.material_updates += 1u;
    values.material_update_ms += elapsed_ms;
    if (first) {
      values.material_updates_first += 1u;
    }
    if (unchanged) {
      values.material_updates_unchanged += 1u;
    }
    if (other) {
      values.material_updates_other += 1u;
      if (unchanged) {
        values.material_updates_other_unchanged += 1u;
      }
    }
    if (used) {
      values.material_updates_used += 1u;
      if (unchanged) {
        values.material_updates_used_unchanged += 1u;
      }
    }
    if (unused) {
      values.material_updates_unused += 1u;
      values.material_update_unused_ms += elapsed_ms;
    }
    if (wrong_skip) {
      values.material_updates_wrong_skip += 1u;
      if (parent_changed) {
        values.material_updates_wrong_skip_parent += 1u;
      }
    }
    values.material_parameter_sets_unused += absent_parameters;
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

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra material_stats: main module .text section is unavailable; material statistics unavailable.");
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
    if (set_scalar_match == nullptr || set_vector_match == nullptr
        || invalidate_match == nullptr || fill_match == nullptr) {
      renodx::utils::log::w("fate-extra material_stats: material update patterns not found; material statistics unavailable.");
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
  }

  if (state.set_scalar == nullptr || state.set_vector == nullptr
      || state.invalidate == nullptr || state.fill_uniform_buffer == nullptr) {
    return;
  }
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.set_scalar, &HookSetScalar),
        renodx::utils::detour::Function(&state.set_vector, &HookSetVector),
        renodx::utils::detour::Function(&state.invalidate, &HookInvalidate),
        renodx::utils::detour::Function(&state.fill_uniform_buffer, &HookFillUniformBuffer),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.set_scalar = nullptr;
    state.set_vector = nullptr;
    state.invalidate = nullptr;
    state.fill_uniform_buffer = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra material_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.set_scalar != nullptr && state.set_vector != nullptr
        && state.invalidate != nullptr && state.fill_uniform_buffer != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.set_scalar, &HookSetScalar),
          renodx::utils::detour::Function(&state.set_vector, &HookSetVector),
          renodx::utils::detour::Function(&state.invalidate, &HookInvalidate),
          renodx::utils::detour::Function(&state.fill_uniform_buffer, &HookFillUniformBuffer),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra material_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::material_stats

#endif
