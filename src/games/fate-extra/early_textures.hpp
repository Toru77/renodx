#pragma once

#include <Windows.h>
#include <d3d12.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "../../utils/path.hpp"
#include "./lighting_updates.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./render_texture_pool.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::early_textures {

using namespace std::string_view_literals;

using FindTarget = void*(__fastcall*)(
    uint8_t* pool, uint8_t** out, void* command_list, const uint8_t* desc, const wchar_t* name,
    bool defer_allocation, bool acquire_transient);
using TickPool = void(__fastcall*)(uint8_t* pool);
using ElementVirtual = uint32_t(__fastcall*)(uint8_t* element);

using Desc = std::array<uint8_t, 0x38>;
using Key = std::array<uint8_t, 0x38>;

inline constexpr wchar_t EARLY_TEXTURE_NAME[] = L"EarlyTexture";

struct Entry {
  Desc desc = {};
  Key key = {};
  uint32_t size_kb = 0u;
  uint32_t wanted = 0u;
  uint32_t missed = 0u;
};

struct Held {
  uint8_t* element = nullptr;
  Key key = {};
  uint32_t size_kb = 0u;
};

struct Demand {
  Desc desc = {};
  Key key = {};
  uint32_t size_kb = 0u;
  uint64_t tick = 0u;
};

struct State {
  FindTarget find_target = nullptr;
  TickPool tick_pool = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  DWORD thread_id = 0u;
  uint8_t* pool = nullptr;
  uint64_t tick = 0u;
  uint64_t last_piece_tick = 0u;
  uint32_t last_battle_starts = 0u;
  bool window_open = false;
  uint64_t window_open_tick = 0u;
  uint64_t window_end_tick = 0u;
  std::chrono::steady_clock::time_point last_tick_time = {};
  std::chrono::steady_clock::time_point last_battle_start_time = {};
  bool has_battle_start = false;
  double average_interval_ms = 0.0;
#ifdef FATE_EXTRA_TRACY
  uint32_t ready_count = 0u;
  uint32_t late_count = 0u;
  uint32_t log_count = 0u;
#endif
  bool list_changed = false;
#ifdef FATE_EXTRA_TRACY
  bool fill_logged = false;
#endif
  bool write_warned = false;
  bool disabled = false;
  uint32_t pe_timestamp = 0u;
  uint32_t pe_image_size = 0u;
  std::vector<Entry> entries;
  std::vector<Held> held;
  std::vector<Demand> demands;
};
inline State state;

inline constexpr std::array<int, 56> FIND_TARGET_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x8D, 0x6C, 0x24, 0xE0, 0x48, 0x81, 0xEC, 0x20, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x05, -1,
    -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x45, 0x10, 0x41, 0x0F, 0x10, 0x01, 0x48, 0x8B, 0x85,
    0x80, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xF9,
};

inline constexpr std::array<int, 43> TICK_POOL_PATTERN = {
    0x40, 0x53, 0x57, 0x41, 0x55, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x59, 0x30,
    0x45, 0x33, 0xF6, 0x48, 0x63, 0x41, 0x38, 0x48, 0x8B, 0xF9, 0x48, 0x89, 0x6C, 0x24, 0x50,
    0x48, 0x89, 0x74, 0x24, 0x58, 0x4C, 0x89, 0x64, 0x24, 0x60, 0x45, 0x8B, 0xE6,
};

inline constexpr std::array<int, 15> FIND_TARGET_CALL_SITE_PATTERN = {
    0x88, 0x54, 0x24, 0x76, 0x48, 0x8B, 0xCF, 0x48, 0x8B, 0xD3, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 53> SEARCH_LOOP_PATTERN = {
    0x48, 0x8B, 0x47, 0x10, 0x4C, 0x63, 0xE3, 0x4E, 0x39, 0x3C, 0xE0, 0x75, 0x38, 0x48, 0x8B,
    0x47, 0x20, 0x4E, 0x8B, 0x24, 0xE0, 0x41, 0x80, 0xBC, 0x24, 0x8C, 0x00, 0x00, 0x00, 0x00,
    0x75, 0x25, 0x41, 0x83, 0xBC, 0x24, 0x80, 0x00, 0x00, 0x00, 0x01, 0x75, 0x1A, 0x41, 0x83,
    0x7D, 0x1C, 0x00, 0x7D, 0x5C, 0x45, 0x85, 0xF6,
};

inline constexpr std::array<int, 45> RELEASE_PATTERN = {
    0x40, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x80, 0xB9, 0x8C, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B,
    0xF9, 0x0F, 0x85, -1, -1, -1, -1, 0x83, 0xA9, 0x80, 0x00, 0x00, 0x00, 0x01, 0x48, 0x89,
    0x5C, 0x24, 0x30, 0x48, 0x89, 0x74, 0x24, 0x38, 0x8B, 0xB1, 0x80, 0x00, 0x00, 0x00,
};

// FindTarget: description copies, key rules, and description fields.
inline constexpr std::array<pattern_scan::ByteCheck, 18> FIND_TARGET_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x38u, .bytes = "\x41\x0F\x10\x51\x10"sv},
    pattern_scan::ByteCheck{.offset = 0x44u, .bytes = "\xF2\x41\x0F\x10\x49\x30"sv},
    pattern_scan::ByteCheck{.offset = 0x52u, .bytes = "\x41\x0F\x10\x41\x20"sv},
    pattern_scan::ByteCheck{.offset = 0x71u, .bytes = "\x0F\xBA\xF0\x14"sv},
    pattern_scan::ByteCheck{.offset = 0x92u, .bytes = "\x83\xEA\x01"sv},
    pattern_scan::ByteCheck{.offset = 0x97u, .bytes = "\x83\xFA\x01"sv},
    pattern_scan::ByteCheck{.offset = 0x9Cu, .bytes = "\xF3\x0F\x10\x45\xDC"sv},
    pattern_scan::ByteCheck{.offset = 0xA1u, .bytes = "\x8B\x45\xE0"sv},
    pattern_scan::ByteCheck{.offset = 0xB5u, .bytes = "\xBA\x10\x00\x00\x00\x48\x8D\x4D\xB4"sv},
    pattern_scan::ByteCheck{.offset = 0xCAu, .bytes = "\xBA\x1B\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x23Au, .bytes = "\x45\x8B\x75\x28"sv},
    pattern_scan::ByteCheck{.offset = 0x253u, .bytes = "\x45\x8B\x5D\x2C"sv},
    pattern_scan::ByteCheck{.offset = 0x264u, .bytes = "\x66\x41\x83\x7D\x30\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x27Du, .bytes = "\x45\x0F\xB6\x55\x24"sv},
    pattern_scan::ByteCheck{.offset = 0x290u, .bytes = "\x45\x0F\xB6\x45\x35"sv},
    pattern_scan::ByteCheck{.offset = 0x2A3u, .bytes = "\x45\x0F\xB6\x55\x34"sv},
    pattern_scan::ByteCheck{.offset = 0x49Bu, .bytes = "\x45\x0F\xB7\x45\x32"sv},
    pattern_scan::ByteCheck{.offset = 0x9F9u, .bytes = "\x49\x89\x44\x24\x48"sv},
};

// TickPoolElements: pool element fields and the ComputeMemorySize slot call.
inline constexpr std::array<pattern_scan::ByteCheck, 5> TICK_POOL_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x1A0u, .bytes = "\x48\x8B\x47\x20"sv},
    pattern_scan::ByteCheck{.offset = 0x1B0u, .bytes = "\x80\xB9\x8C\x00\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x1B9u, .bytes = "\x83\xB9\x80\x00\x00\x00\x01"sv},
    pattern_scan::ByteCheck{
        .offset = 0x1D3u, .bytes = "\x48\x8B\x01\xFF\x50\x20\x05\xFF\x03\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x1E5u, .bytes = "\x3B\x5F\x28"sv},
};

// Pool element constructor: description copy and the vtable lea at +0x1B.
inline constexpr std::array<pattern_scan::ByteCheck, 2> ELEMENT_CONSTRUCTOR_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x1Bu, .bytes = "\x48\x8D\x05"sv},
    pattern_scan::ByteCheck{.offset = 0x5Du, .bytes = "\x0F\x11\x43\x48"sv},
};

// Pool element vtable slot 0x38 (AddRef).
inline constexpr std::array<pattern_scan::ByteCheck, 1> ADD_REF_CHECKS = {
    pattern_scan::ByteCheck{
        .offset = 0x9u,
        .bytes = "\x8B\x81\x80\x00\x00\x00\xFF\xC0\x89\x81\x80\x00\x00\x00"sv},
};

inline Desc MakeStoredDesc(const uint8_t* desc) {
  Desc stored = {};
  std::memcpy(stored.data(), desc, stored.size());
  for (std::size_t i = 0u; i < 8u; ++i) {
    stored[i] = 0u;
  }
  stored[0x37u] = 0u;
  return stored;
}

inline Key MakeKey(const uint8_t* desc) {
  Key key = {};
  std::memcpy(key.data(), desc, key.size());
  for (std::size_t i = 0u; i < 8u; ++i) {
    key[i] = 0u;
  }
  key[0x37u] = 0u;
  int32_t clear_type = 0;
  std::memcpy(&clear_type, key.data() + 0x08u, sizeof(clear_type));
  if (clear_type == 0) {
    std::memset(key.data() + 0x0Cu, 0, 0x10u);
  } else if (clear_type == 2) {
    std::memset(key.data() + 0x14u, 0, 0x08u);
  }
  uint32_t flags = 0u;
  std::memcpy(&flags, key.data() + 0x1Cu, sizeof(flags));
  flags &= ~0x100000u;
  std::memcpy(key.data() + 0x1Cu, &flags, sizeof(flags));
  return key;
}

inline bool IsValidDesc(const Desc& desc) {
  int32_t clear_type = 0;
  std::memcpy(&clear_type, desc.data() + 0x08u, sizeof(clear_type));
  if (clear_type < 0 || clear_type > 2) return false;
  uint32_t flags = 0u;
  std::memcpy(&flags, desc.data() + 0x1Cu, sizeof(flags));
  if ((flags & 0x80000000u) != 0u) return false;
  uint32_t format = 0u;
  std::memcpy(&format, desc.data() + 0x24u, sizeof(format));
  if (format < 1u || format > 255u) return false;
  int32_t width = 0;
  std::memcpy(&width, desc.data() + 0x28u, sizeof(width));
  if (width < 1 || width > 4096) return false;
  int32_t height = 0;
  std::memcpy(&height, desc.data() + 0x2Cu, sizeof(height));
  if (height < 0 || height > 4096) return false;
  uint16_t depth = 0u;
  std::memcpy(&depth, desc.data() + 0x30u, sizeof(depth));
  if (depth > 512u) return false;
  uint16_t array_size = 0u;
  std::memcpy(&array_size, desc.data() + 0x32u, sizeof(array_size));
  if (array_size < 1u || array_size > 64u) return false;
  if (desc[0x34u] < 1u || desc[0x34u] > 15u) return false;
  if (desc[0x35u] < 1u || desc[0x35u] > 8u) return false;
  return true;
}

inline uint32_t HashFnv1a32(const std::string& text) {
  uint32_t hash = 2166136261u;
  for (const unsigned char c : text) {
    hash ^= c;
    hash *= 16777619u;
  }
  return hash;
}

inline void ReleaseElement(uint8_t* element) {
  if (element == nullptr) return;
  void* vtable = nullptr;
  std::memcpy(&vtable, element, sizeof(vtable));
  if (vtable == nullptr) return;
  void* function = nullptr;
  std::memcpy(&function, static_cast<const uint8_t*>(vtable) + 0x40u, sizeof(function));
  if (function == nullptr) return;
  reinterpret_cast<ElementVirtual>(function)(element);
}

inline bool CollectPoolFreeElements(
    const uint8_t* pool, const Key& key, std::vector<uint8_t*>* elements) {
  const uint8_t* entries = nullptr;
  std::memcpy(&entries, pool + 0x20u, sizeof(entries));
  int32_t count = 0;
  std::memcpy(&count, pool + 0x28u, sizeof(count));
  if (entries == nullptr || count <= 0) return false;
  bool found = false;
  for (int32_t i = 0; i < count; ++i) {
    uint8_t* element = nullptr;
    std::memcpy(&element, entries + static_cast<std::size_t>(i) * sizeof(void*), sizeof(element));
    if (element == nullptr) continue;
    uint8_t snapshot = 0u;
    std::memcpy(&snapshot, element + 0x8Cu, sizeof(snapshot));
    if (snapshot != 0u) continue;
    int32_t references = 0;
    std::memcpy(&references, element + 0x80u, sizeof(references));
    if (references != 1) continue;
    if (MakeKey(element + 0x48u) != key) continue;
    found = true;
    if (elements != nullptr) {
      elements->push_back(element);
    }
  }
  return found;
}

inline void* __fastcall HookFindTarget(
    uint8_t* pool, uint8_t** out, void* command_list, const uint8_t* desc, const wchar_t* name,
    bool defer_allocation, bool acquire_transient) {
  if (options::create_textures_early == 0.f
      || state.disabled
      || desc == nullptr
      || state.thread_id == 0u
      || GetCurrentThreadId() != state.thread_id
      || pool == nullptr
      || pool != state.pool) {
    return state.find_target(
        pool, out, command_list, desc, name, defer_allocation, acquire_transient);
  }
  int32_t flags = 0;
  std::memcpy(&flags, desc + 0x1Cu, sizeof(flags));
  if (flags < 0) {
    return state.find_target(
        pool, out, command_list, desc, name, defer_allocation, acquire_transient);
  }

  bool handed_over = false;
  uint32_t handed_size_kb = 0u;
  if (!state.held.empty()) {
    const Key key = MakeKey(desc);
    for (std::size_t i = 0u; i < state.held.size(); ++i) {
      if (state.held[i].key != key) continue;
      if (CollectPoolFreeElements(pool, key, nullptr)) break;
      handed_over = true;
      handed_size_kb = state.held[i].size_kb;
      uint8_t* const element = state.held[i].element;
      state.held.erase(state.held.begin() + static_cast<std::ptrdiff_t>(i));
      ReleaseElement(element);
#ifdef FATE_EXTRA_TRACY
      state.fill_logged = false;
      if (TracyIsConnected) {
        TracyMessage("Early texture used", sizeof("Early texture used") - 1);
      }
#endif
      break;
    }
  }

  int32_t count_before = 0;
  std::memcpy(&count_before, pool + 0x28u, sizeof(count_before));
  void* const result =
      state.find_target(pool, out, command_list, desc, name, defer_allocation, acquire_transient);
  int32_t count_after = 0;
  std::memcpy(&count_after, pool + 0x28u, sizeof(count_after));
  const bool created = count_after > count_before;

  if (created || handed_over) {
    uint32_t size_kb = handed_size_kb;
    if (created) {
      if (out == nullptr || *out == nullptr) return result;
      size_kb = render_texture_pool::GetElementSizeKb(*out);
    }
    if (size_kb <= 16384u) {
      Demand demand;
      demand.desc = MakeStoredDesc(desc);
      demand.key = MakeKey(desc);
      demand.size_kb = size_kb;
      demand.tick = state.tick;
      if (state.demands.size() >= 256u) {
        state.demands.erase(state.demands.begin());
      }
      state.demands.push_back(demand);
#ifdef FATE_EXTRA_TRACY
      if (handed_over) ++state.ready_count;
      if (created) ++state.late_count;
#endif
    }
  }
  return result;
}

inline void __fastcall HookTickPool(uint8_t* pool) {
  ID3D12Device* native_device = nullptr;
  if (state.device != nullptr) {
    native_device = reinterpret_cast<ID3D12Device*>(state.device->get_native());
  }
  render_texture_pool::BeforeTick(pool, native_device);
  state.tick_pool(pool);

  state.thread_id = GetCurrentThreadId();
  state.pool = pool;
  ++state.tick;
  const auto now = std::chrono::steady_clock::now();
  bool has_interval = false;
  double interval_ms = 0.0;
  if (state.last_tick_time != std::chrono::steady_clock::time_point{}) {
    has_interval = true;
    interval_ms =
        std::chrono::duration<double, std::milli>(now - state.last_tick_time).count();
    if (interval_ms <= 100.0) {
      if (state.average_interval_ms <= 0.0) {
        state.average_interval_ms = interval_ms;
      } else {
        state.average_interval_ms = state.average_interval_ms * 0.95 + interval_ms * 0.05;
      }
    }
  }
  state.last_tick_time = now;

  if (options::create_textures_early == 0.f || state.disabled) {
    for (const auto& held : state.held) {
      ReleaseElement(held.element);
    }
    state.held.clear();
    state.demands.clear();
    state.window_open = false;
    state.window_open_tick = 0u;
    state.window_end_tick = 0u;
#ifdef FATE_EXTRA_TRACY
    state.fill_logged = false;
#endif
    return;
  }

  const uint32_t battle_starts = lighting_updates::state.battle_starts.load();
  if (battle_starts != state.last_battle_starts) {
    state.last_battle_starts = battle_starts;
    if (!state.window_open) {
      state.window_open = true;
      state.window_open_tick = state.tick;
      state.window_end_tick = state.tick + 60u;
      state.last_battle_start_time = now;
      state.has_battle_start = true;
#ifdef FATE_EXTRA_TRACY
      state.ready_count = 0u;
      state.late_count = 0u;
#endif
    }
  }

  if (state.window_open) {
    if (state.tick >= state.window_end_tick) {
      struct Group {
        Desc desc = {};
        Key key = {};
        uint32_t size_kb = 0u;
        uint32_t count = 0u;
      };
      std::vector<Group> groups;
      for (const auto& demand : state.demands) {
        if (demand.tick + 10u < state.window_open_tick) continue;
        const auto it = std::find_if(
            groups.begin(), groups.end(),
            [&](const Group& group) { return group.key == demand.key; });
        if (it == groups.end()) {
          groups.push_back(Group{
              .desc = demand.desc, .key = demand.key, .size_kb = demand.size_kb, .count = 1u});
        } else {
          ++it->count;
        }
      }

      bool changed = false;
#ifdef FATE_EXTRA_TRACY
      uint32_t learned = 0u;
#endif
      for (std::size_t i = 0u; i < state.entries.size();) {
        Entry& entry = state.entries[i];
        const auto it = std::find_if(
            groups.begin(), groups.end(),
            [&](const Group& group) { return group.key == entry.key; });
        const uint32_t count = (it == groups.end() ? 0u : it->count);
        if (count > entry.wanted) {
          const uint32_t wanted = std::min(count, 8u);
          if (wanted != entry.wanted || entry.missed != 0u) {
            changed = true;
          }
          entry.wanted = wanted;
          entry.missed = 0u;
          ++i;
        } else if (count == entry.wanted) {
          if (entry.missed != 0u) {
            changed = true;
          }
          entry.missed = 0u;
          ++i;
        } else {
          ++entry.missed;
          changed = true;
          if (entry.missed >= 5u) {
            entry.wanted = count;
            entry.missed = 0u;
            if (entry.wanted == 0u) {
              state.entries.erase(state.entries.begin() + static_cast<std::ptrdiff_t>(i));
              continue;
            }
          }
          ++i;
        }
      }

      for (const auto& group : groups) {
        const bool known = std::any_of(
            state.entries.begin(), state.entries.end(),
            [&](const Entry& entry) { return entry.key == group.key; });
        if (known) continue;
        if (state.entries.size() >= 48u) continue;
        if (group.size_kb < 1u || group.size_kb > 16384u) continue;
        if (!IsValidDesc(group.desc)) continue;
        Entry entry;
        entry.desc = group.desc;
        entry.key = group.key;
        entry.size_kb = group.size_kb;
        entry.wanted = std::min(group.count, 8u);
        entry.missed = 0u;
        state.entries.push_back(entry);
        changed = true;
#ifdef FATE_EXTRA_TRACY
        ++learned;
#endif
      }

      for (std::size_t i = 0u; i < state.held.size();) {
        const Held& held = state.held[i];
        const auto it = std::find_if(
            state.entries.begin(), state.entries.end(),
            [&](const Entry& entry) { return entry.key == held.key; });
        bool keep = it != state.entries.end();
        if (keep) {
          uint32_t same_before = 0u;
          for (std::size_t j = 0u; j < i; ++j) {
            if (state.held[j].key == held.key) ++same_before;
          }
          keep = same_before < it->wanted;
        }
        if (keep) {
          ++i;
        } else {
          ReleaseElement(held.element);
          state.held.erase(state.held.begin() + static_cast<std::ptrdiff_t>(i));
          changed = true;
        }
      }

      if (changed) {
        state.list_changed = true;
#ifdef FATE_EXTRA_TRACY
        state.fill_logged = false;
#endif
      }
      state.demands.clear();
      state.window_open = false;
      state.window_open_tick = 0u;
      state.window_end_tick = 0u;
#ifdef FATE_EXTRA_TRACY
      if (state.log_count < 20u) {
        ++state.log_count;
        renodx::utils::log::i(std::format(
            "fate-extra early_textures: battle textures: {} ready in time, {} created late, {} learned",
            state.ready_count, state.late_count, learned));
      }
#endif
    }
  } else {
    state.demands.erase(
        std::remove_if(
            state.demands.begin(), state.demands.end(),
            [&](const Demand& demand) { return demand.tick + 10u < state.tick; }),
        state.demands.end());
  }

  if (!state.window_open
      && state.tick >= 300u
      && state.tick >= state.last_piece_tick + 10u
      && has_interval
      && state.average_interval_ms > 0.0
      && interval_ms <= 1.2 * state.average_interval_ms
      && (!state.has_battle_start
          || std::chrono::duration<double>(now - state.last_battle_start_time).count() >= 3.0)) {
    if (state.list_changed) {
      std::string content =
          std::format("v2 {:08x} {:08x}\n", state.pe_timestamp, state.pe_image_size);
      static constexpr char HEX_DIGITS[] = "0123456789abcdef";
      for (const auto& entry : state.entries) {
        std::string line = std::format("{} {} {} ", entry.wanted, entry.missed, entry.size_kb);
        for (std::size_t i = 0x08u; i <= 0x36u; ++i) {
          line.push_back(HEX_DIGITS[entry.desc[i] >> 4]);
          line.push_back(HEX_DIGITS[entry.desc[i] & 0x0Fu]);
        }
        content += std::format("{} {:08x}\n", line, HashFnv1a32(line));
      }
      const std::filesystem::path file_path =
          renodx::utils::path::GetExecutableBasePath() / L"renodx-fate-extra-textures.txt";
      std::ofstream file(file_path, std::ios::binary | std::ios::trunc);
      if (file) {
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        file.flush();
      }
      if (!file && !state.write_warned) {
        state.write_warned = true;
        renodx::utils::log::w(
            "fate-extra early_textures: failed to write renodx-fate-extra-textures.txt.");
      }
      state.list_changed = false;
      state.last_piece_tick = state.tick;
    } else {
      uint32_t total_held_kb = 0u;
      for (const auto& held : state.held) {
        total_held_kb += held.size_kb;
      }
#ifdef FATE_EXTRA_TRACY
      bool any_missing = false;
#endif
      const Entry* candidate = nullptr;
      for (const auto& entry : state.entries) {
        uint32_t held_count = 0u;
        for (const auto& held : state.held) {
          if (held.key == entry.key) ++held_count;
        }
        if (held_count >= entry.wanted) continue;
#ifdef FATE_EXTRA_TRACY
        any_missing = true;
#endif
        if (total_held_kb + entry.size_kb <= 65536u) {
          candidate = &entry;
          break;
        }
      }
      if (candidate != nullptr) {
        const Entry& entry = *candidate;
        state.last_piece_tick = state.tick;
#ifdef FATE_EXTRA_TRACY
        ZoneScopedN("Create texture early");
        if (TracyIsConnected) {
          int32_t width = 0;
          int32_t height = 0;
          uint16_t depth = 0u;
          uint32_t format = 0u;
          std::memcpy(&width, entry.desc.data() + 0x28u, sizeof(width));
          std::memcpy(&height, entry.desc.data() + 0x2Cu, sizeof(height));
          std::memcpy(&depth, entry.desc.data() + 0x30u, sizeof(depth));
          std::memcpy(&format, entry.desc.data() + 0x24u, sizeof(format));
          const std::string text = std::format(
              "{}x{}x{} format {}, {} KB", width, height, depth, format, entry.size_kb);
          ZoneText(text.data(), text.size());
        }
#endif
        std::vector<uint8_t*> temporary;
        CollectPoolFreeElements(pool, entry.key, &temporary);
        std::vector<uint8_t*> referenced;
        for (uint8_t* free_element : temporary) {
          void* vtable = nullptr;
          std::memcpy(&vtable, free_element, sizeof(vtable));
          if (vtable == nullptr) continue;
          void* function = nullptr;
          std::memcpy(
              &function, static_cast<const uint8_t*>(vtable) + 0x38u, sizeof(function));
          if (function == nullptr) continue;
          reinterpret_cast<ElementVirtual>(function)(free_element);
          referenced.push_back(free_element);
        }
        alignas(16) Desc create_desc = entry.desc;
        const wchar_t* const name_pointer = EARLY_TEXTURE_NAME;
        std::memcpy(create_desc.data(), &name_pointer, sizeof(name_pointer));
        uint8_t* element = nullptr;
        state.find_target(
            pool, &element, nullptr, create_desc.data(), EARLY_TEXTURE_NAME, false, false);
        for (uint8_t* temporary_element : referenced) {
          ReleaseElement(temporary_element);
        }
        bool valid = element != nullptr;
        if (valid) {
          int32_t references = 0;
          std::memcpy(&references, element + 0x80u, sizeof(references));
          uint8_t snapshot = 0u;
          std::memcpy(&snapshot, element + 0x8Cu, sizeof(snapshot));
          valid = references == 2 && snapshot == 0u && MakeKey(element + 0x48u) == entry.key;
        }
        if (valid) {
          state.held.push_back(Held{
              .element = element, .key = entry.key, .size_kb = entry.size_kb});
        } else {
          if (element != nullptr) {
            ReleaseElement(element);
          }
          for (const auto& held : state.held) {
            ReleaseElement(held.element);
          }
          state.held.clear();
#ifdef FATE_EXTRA_TRACY
          state.fill_logged = false;
#endif
          state.disabled = true;
          renodx::utils::log::w(
              "fate-extra early_textures: created texture check failed; Create Textures Early disabled.");
        }
      }
#ifdef FATE_EXTRA_TRACY
      else if (!any_missing) {
        if (!state.fill_logged) {
          state.fill_logged = true;
          if (state.log_count < 20u) {
            ++state.log_count;
            uint32_t pool_size_kb = 0u;
            std::memcpy(&pool_size_kb, pool + 0x50u, sizeof(pool_size_kb));
            renodx::utils::log::i(std::format(
                "fate-extra early_textures: {} textures ready, {:.1f} MB, texture pool {:.1f} MB",
                state.held.size(), static_cast<double>(total_held_kb) / 1024.0,
                static_cast<double>(pool_size_kb) / 1024.0));
          }
        }
      }
#endif
    }
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;
  if (!lighting_updates::state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra early_textures: main module .text section is unavailable; Create Textures Early unavailable.");
      return;
    }
    const auto* const module_base =
        reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
    const auto* const nt =
        reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
    const uintptr_t module_begin = reinterpret_cast<uintptr_t>(module_base);
    const uintptr_t module_end = module_begin + nt->OptionalHeader.SizeOfImage;
    const uint8_t* const find_target =
        pattern_scan::FindUniquePattern(text.begin, text.size, FIND_TARGET_PATTERN);
    const uint8_t* const tick_pool =
        pattern_scan::FindUniquePattern(text.begin, text.size, TICK_POOL_PATTERN);
    const uint8_t* const find_target_call_site =
        pattern_scan::FindUniquePattern(text.begin, text.size, FIND_TARGET_CALL_SITE_PATTERN);
    const uint8_t* const search_loop =
        pattern_scan::FindUniquePattern(text.begin, text.size, SEARCH_LOOP_PATTERN);
    const uint8_t* const release =
        pattern_scan::FindUniquePattern(text.begin, text.size, RELEASE_PATTERN);
    if (find_target == nullptr
        || tick_pool == nullptr
        || find_target_call_site == nullptr
        || search_loop == nullptr
        || release == nullptr) {
      renodx::utils::log::w(
          "fate-extra early_textures: one or more patterns were not found; Create Textures Early unavailable.");
      return;
    }

    const uint8_t* const element_constructor =
        pattern_scan::ResolveCall(text, find_target + 0x170u);
    const uint8_t* const add_ref_vtable =
        element_constructor != nullptr
            ? pattern_scan::ResolveRelative(element_constructor + 0x1Eu)
            : nullptr;
    const uint8_t* add_ref_function = nullptr;
    if (add_ref_vtable != nullptr) {
      const uintptr_t vtable_value = reinterpret_cast<uintptr_t>(add_ref_vtable);
      if (vtable_value >= module_begin && vtable_value < module_end
          && module_end - vtable_value >= 0x40u) {
        std::memcpy(&add_ref_function, add_ref_vtable + 0x38u, sizeof(add_ref_function));
      }
    }
    if (search_loop != find_target + 0x100u
        || pattern_scan::ResolveCall(text, find_target_call_site + 0x0Au) != find_target
        || !pattern_scan::MatchesAll(text, find_target, FIND_TARGET_CHECKS)
        || !pattern_scan::MatchesAll(text, tick_pool, TICK_POOL_CHECKS)
        || element_constructor == nullptr
        || !pattern_scan::MatchesAll(text, element_constructor, ELEMENT_CONSTRUCTOR_CHECKS)
        || !pattern_scan::MatchesAll(text, add_ref_function, ADD_REF_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra early_textures: pattern checks do not match; Create Textures Early unavailable.");
      return;
    }

    state.pe_timestamp = nt->FileHeader.TimeDateStamp;
    state.pe_image_size = nt->OptionalHeader.SizeOfImage;
    render_texture_pool::SetTarget(tick_pool);
    state.find_target = reinterpret_cast<FindTarget>(const_cast<uint8_t*>(find_target));
    state.tick_pool = reinterpret_cast<TickPool>(const_cast<uint8_t*>(tick_pool));

    const std::filesystem::path file_path =
        renodx::utils::path::GetExecutableBasePath() / L"renodx-fate-extra-textures.txt";
    std::ifstream file(file_path, std::ios::binary);
    if (file) {
      std::string content(
          (std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
      if (file.bad() || (file.fail() && !file.eof())) {
        content.clear();
      }
      if (!content.empty() && content.back() == '\n') {
        const auto parse_decimal = [](const std::string& text_value, uint32_t* value) {
          if (text_value.empty()) return false;
          uint64_t parsed = 0u;
          for (const char c : text_value) {
            if (c < '0' || c > '9') return false;
            parsed = parsed * 10u + static_cast<uint64_t>(c - '0');
            if (parsed > UINT32_MAX) return false;
          }
          *value = static_cast<uint32_t>(parsed);
          return true;
        };
        const auto parse_hex32 = [](const std::string& text_value, uint32_t* value) {
          if (text_value.empty() || text_value.size() > 8u) return false;
          uint32_t parsed = 0u;
          for (const char c : text_value) {
            uint32_t digit = 0u;
            if (c >= '0' && c <= '9') {
              digit = static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
              digit = static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
              digit = static_cast<uint32_t>(c - 'A' + 10);
            } else {
              return false;
            }
            parsed = (parsed << 4) | digit;
          }
          *value = parsed;
          return true;
        };
        std::istringstream file_stream(content);
        std::string line;
        if (std::getline(file_stream, line)) {
          if (!line.empty() && line.back() == '\r') line.pop_back();
          std::istringstream header_stream(line);
          std::string version;
          std::string timestamp_text;
          std::string image_size_text;
          std::string extra;
          uint32_t saved_timestamp = 0u;
          uint32_t saved_image_size = 0u;
          const bool has_v2_header =
              static_cast<bool>(header_stream >> version >> timestamp_text >> image_size_text)
              && !(header_stream >> extra)
              && parse_hex32(timestamp_text, &saved_timestamp)
              && parse_hex32(image_size_text, &saved_image_size);
          if (has_v2_header && version == "v2"
              && saved_timestamp == state.pe_timestamp
              && saved_image_size == state.pe_image_size) {
            while (std::getline(file_stream, line)) {
              if (!line.empty() && line.back() == '\r') line.pop_back();
              if (line.empty()) continue;
              std::istringstream stream(line);
              std::string wanted_text;
              std::string missed_text;
              std::string size_text;
              std::string desc_hex;
              std::string checksum_text;
              std::string extra_token;
              if (!(stream >> wanted_text >> missed_text >> size_text >> desc_hex >> checksum_text)
                  || (stream >> extra_token)) {
                continue;
              }
              uint32_t wanted = 0u;
              uint32_t missed = 0u;
              uint32_t size_kb = 0u;
              uint32_t checksum = 0u;
              if (!parse_decimal(wanted_text, &wanted)
                  || !parse_decimal(missed_text, &missed)
                  || !parse_decimal(size_text, &size_kb)
                  || !parse_hex32(checksum_text, &checksum)) {
                continue;
              }
              const std::size_t checksum_pos = line.rfind(' ');
              if (checksum_pos == std::string::npos) continue;
              if (HashFnv1a32(line.substr(0u, checksum_pos)) != checksum) continue;
              if (desc_hex.size() != 0x2Fu * 2u) continue;
              Desc desc = {};
              bool desc_valid = true;
              for (std::size_t i = 0u; i < 0x2Fu; ++i) {
                uint32_t byte = 0u;
                if (!parse_hex32(desc_hex.substr(i * 2u, 2u), &byte)) {
                  desc_valid = false;
                  break;
                }
                desc[0x08u + i] = static_cast<uint8_t>(byte);
              }
              if (!desc_valid) continue;
              if (wanted < 1u || wanted > 8u || missed > 4u || size_kb < 1u || size_kb > 16384u) {
                continue;
              }
              if (!IsValidDesc(desc)) continue;
              if (state.entries.size() >= 48u) continue;
              Entry entry;
              entry.desc = desc;
              entry.key = MakeKey(desc.data());
              entry.size_kb = size_kb;
              entry.wanted = wanted;
              entry.missed = missed;
              state.entries.push_back(entry);
            }
          } else if (line == "v1" || (has_v2_header && version == "v2")) {
            state.list_changed = true;
          }
        }
      }
    }
  }

  if (state.find_target == nullptr || state.tick_pool == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.find_target, &HookFindTarget),
        renodx::utils::detour::Function(&state.tick_pool, &HookTickPool),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.find_target = nullptr;
    state.tick_pool = nullptr;
    state.device = nullptr;
    state.thread_id = 0u;
    state.pool = nullptr;
    state.tick = 0u;
    state.last_piece_tick = 0u;
    state.last_battle_starts = 0u;
    state.window_open = false;
    state.window_open_tick = 0u;
    state.window_end_tick = 0u;
    state.last_tick_time = {};
    state.last_battle_start_time = {};
    state.has_battle_start = false;
    state.average_interval_ms = 0.0;
#ifdef FATE_EXTRA_TRACY
    state.ready_count = 0u;
    state.late_count = 0u;
#endif
    state.list_changed = false;
#ifdef FATE_EXTRA_TRACY
    state.fill_logged = false;
#endif
    state.write_warned = false;
    state.held.clear();
    state.demands.clear();
    renodx::utils::log::e("fate-extra early_textures: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.find_target != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.find_target, &HookFindTarget),
          renodx::utils::detour::Function(&state.tick_pool, &HookTickPool),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra early_textures: hook removal failed: ", error.what());
    return;
  }
  render_texture_pool::Reset();
  // The pattern scan runs once per process, so keep the targets for the next device.
  // The device is going away, so forget held pointers without releasing them.
  state.held.clear();
  state.demands.clear();
  state.thread_id = 0u;
  state.pool = nullptr;
  state.tick = 0u;
  state.last_piece_tick = 0u;
  state.last_battle_starts = lighting_updates::state.battle_starts.load();
  state.window_open = false;
  state.window_open_tick = 0u;
  state.window_end_tick = 0u;
  state.last_tick_time = {};
  state.last_battle_start_time = {};
  state.has_battle_start = false;
  state.average_interval_ms = 0.0;
#ifdef FATE_EXTRA_TRACY
  state.ready_count = 0u;
  state.late_count = 0u;
#endif
  state.list_changed = false;
#ifdef FATE_EXTRA_TRACY
  state.fill_logged = false;
#endif
  state.write_warned = false;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::early_textures
