#pragma once

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "../../utils/log.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::game_objects {

using namespace std::string_view_literals;

using GetNameEntry = const uint8_t*(__fastcall*)(const uint32_t* name_id);
using MakeNameFn = uint64_t*(__fastcall*)(uint64_t* out, const wchar_t* text, int32_t find_type);
using FindObject = void*(__fastcall*)(void* class_object, void* outer, const wchar_t* name, bool exact_class);

struct State {
  GetNameEntry get_name_entry = nullptr;
  MakeNameFn make_name = nullptr;
  FindObject find_object = nullptr;
  const uint8_t* count_address = nullptr;
  const uint8_t* chunk_table_address = nullptr;
  bool initialized = false;
  bool scanned = false;
};
inline State state;

inline std::atomic<DWORD> game_thread_id{0};

inline constexpr std::array<int, 20> GET_NAME_ENTRY_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x01, 0x8B, 0xD8, 0xC1, 0xEB, 0x10, 0x80, 0x3D,
    -1, -1, -1, -1, 0x00,
};

inline constexpr std::array<int, 32> FIND_OBJECT_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x18, 0x55, 0x57, 0x41, 0x54, 0x41, 0x56,
    0x41, 0x57, 0x48, 0x8B, 0xEC, 0x48, 0x83, 0xEC, 0x60, 0x80, 0x3D, -1, -1, -1, -1, 0x00,
};

inline constexpr std::array<int, 21> OBJECT_TABLE_PATTERN = {
    0x44, 0x8B, 0x41, 0x04, 0x45, 0x85, 0xC0, 0x74, 0x4E, 0x8B, 0x01,
    0x85, 0xC0, 0x78, 0x48, 0x3B, 0x05, -1, -1, -1, -1,
};

inline constexpr std::array<int, 24> RENAME_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x44, 0x89, 0x4C, 0x24, 0x20, 0x55, 0x56,
    0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8B, 0xEC,
};

inline constexpr std::array<int, 37> ROOT_FLAG_PATTERN = {
    0x40, 0x53, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x59, 0x30, 0x4C, 0x89, 0x6C,
    0x24, 0x70, 0x4C, 0x8B, 0xE9, 0x48, 0x8B, 0xCB, 0xFF, 0x15, -1, -1, -1, -1, 0x80, 0x3D, -1, -1,
    -1, -1, 0x00,
};

inline constexpr std::array<int, 29> NAME_ENTRY_TEXT_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57,
    0x48, 0x83, 0xEC, 0x30, 0x0F, 0xB7, 0x39, 0x48, 0x8D, 0x71, 0x02, 0x33, 0xED,
};

// Object table: global count, chunk table, item stride, serial, flags and object pointer.
inline constexpr std::array<pattern_scan::ByteCheck, 7> OBJECT_TABLE_CHECKS = {{
    {.offset = 0x2Cu, .bytes = "\x48\x8D\x14\x40"sv},
    {.offset = 0x30u, .bytes = "\x48\x8B\x05"sv},
    {.offset = 0x37u, .bytes = "\x48\x8B\x0C\xC8"sv},
    {.offset = 0x3Bu, .bytes = "\x48\x8D\x04\xD1"sv},
    {.offset = 0x44u, .bytes = "\x44\x39\x40\x10"sv},
    {.offset = 0x4Au, .bytes = "\xF7\x40\x08\x00\x00\x00\x30"sv},
    {.offset = 0x53u, .bytes = "\x48\x8B\x00"sv},
}};

// Root flag change: UObject index and FUObjectItem flag bit 30.
inline constexpr std::array<pattern_scan::ByteCheck, 4> ROOT_FLAG_CHECKS = {{
    {.offset = 0xCBu, .bytes = "\x44\x8B\x46\x0C"sv},
    {.offset = 0x122u, .bytes = "\x0F\xBA\xE9\x1E"sv},
    {.offset = 0x126u, .bytes = "\xF0\x0F\xB1\x4A\x08"sv},
    {.offset = 0x1C2u, .bytes = "\x0F\xBA\xF1\x1E"sv},
}};

// UObject::Rename: class, name and outer.
inline constexpr std::array<pattern_scan::ByteCheck, 3> RENAME_CHECKS = {{
    {.offset = 0x38u, .bytes = "\x48\x8B\x41\x10"sv},
    {.offset = 0x263u, .bytes = "\x48\x8B\x4E\x20"sv},
    {.offset = 0x26Cu, .bytes = "\x48\x8B\x5E\x18"sv},
}};

// FNameEntry: header, character start, length shift and wide bit.
inline constexpr std::array<pattern_scan::ByteCheck, 4> NAME_ENTRY_TEXT_CHECKS = {{
    {.offset = 0x14u, .bytes = "\x0F\xB7\x39"sv},
    {.offset = 0x17u, .bytes = "\x48\x8D\x71\x02"sv},
    {.offset = 0x20u, .bytes = "\xC1\xEF\x06"sv},
    {.offset = 0x2Du, .bytes = "\x66\x83\xE0\x01"sv},
}};

inline std::string NameText(const void* name_value) {
  if (name_value == nullptr || state.get_name_entry == nullptr) return {};
  const auto* const bytes = static_cast<const uint8_t*>(name_value);
  uint32_t name_id = 0u;
  int32_t number = 0;
  std::memcpy(&name_id, bytes, sizeof(name_id));
  std::memcpy(&number, bytes + 4, sizeof(number));
  const uint8_t* const entry = state.get_name_entry(&name_id);
  if (entry == nullptr) return {};
  uint16_t header = 0u;
  std::memcpy(&header, entry, sizeof(header));
  const bool wide = (header & 1u) != 0u;
  const std::size_t length = static_cast<std::size_t>(header >> 6);
  std::string name;
  if (wide) {
    const auto* const chars = reinterpret_cast<const wchar_t*>(entry + 2);
    const int char_count = static_cast<int>(length);
    const int size = WideCharToMultiByte(
        CP_UTF8, 0, chars, char_count, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    name.resize(static_cast<std::size_t>(size));
    WideCharToMultiByte(
        CP_UTF8, 0, chars, char_count, name.data(), size, nullptr, nullptr);
  } else {
    name.assign(reinterpret_cast<const char*>(entry + 2), length);
  }
  if (number != 0) {
    name.push_back('_');
    name += std::to_string(number - 1);
  }
  return name;
}

inline std::string ObjectName(const void* object) {
  if (object == nullptr) return {};
  return NameText(static_cast<const uint8_t*>(object) + 0x18);
}

inline std::wstring ToWide(const std::string& text) {
  if (text.empty()) return {};
  const int size = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (size <= 0) return {};
  std::wstring result(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
      result.data(), size);
  return result;
}

inline std::wstring ObjectPath(const void* object) {
  if (object == nullptr) return {};
  const auto* const bytes = static_cast<const uint8_t*>(object);
  void* outer = nullptr;
  std::memcpy(&outer, bytes + 0x20, sizeof(outer));
  if (outer == nullptr) return {};
  void* outer_outer = nullptr;
  std::memcpy(&outer_outer, static_cast<const uint8_t*>(outer) + 0x20, sizeof(outer_outer));
  if (outer_outer != nullptr) return {};
  const std::wstring package_name = ToWide(ObjectName(outer));
  const std::wstring object_name = ToWide(ObjectName(object));
  if (package_name.empty() || object_name.empty()) return {};
  return package_name + L"." + object_name;
}

inline uint64_t MakeName(const wchar_t* text) {
  if (state.make_name == nullptr || text == nullptr) return 0u;
  uint64_t result = 0u;
  state.make_name(&result, text, 1);
  return result;
}

inline constexpr int32_t MAX_PROPERTY_LOOKUP_DEPTH = 4096;

inline const uint8_t* FindProperty(const void* struct_object, uint64_t name_value) {
  if (struct_object == nullptr) return nullptr;
  const uint8_t* current_struct = static_cast<const uint8_t*>(struct_object);
  for (int32_t depth = 0; current_struct != nullptr && depth < MAX_PROPERTY_LOOKUP_DEPTH; ++depth) {
    const uint8_t* property = nullptr;
    std::memcpy(&property, current_struct + 0x50u, sizeof(property));
    for (int32_t i = 0; property != nullptr && i < MAX_PROPERTY_LOOKUP_DEPTH; ++i) {
      uint64_t property_name = 0u;
      std::memcpy(&property_name, property + 0x28u, sizeof(property_name));
      if (property_name == name_value) return property;
      const uint8_t* next = nullptr;
      std::memcpy(&next, property + 0x20u, sizeof(next));
      property = next;
    }
    const uint8_t* super = nullptr;
    std::memcpy(&super, current_struct + 0x40u, sizeof(super));
    if (super == current_struct) break;
    current_struct = super;
  }
  return nullptr;
}

inline const uint8_t* FindProperty(const void* struct_object, std::string_view name) {
  if (struct_object == nullptr) return nullptr;
  const uint8_t* current_struct = static_cast<const uint8_t*>(struct_object);
  for (int32_t depth = 0; current_struct != nullptr && depth < MAX_PROPERTY_LOOKUP_DEPTH; ++depth) {
    const uint8_t* property = nullptr;
    std::memcpy(&property, current_struct + 0x50u, sizeof(property));
    for (int32_t i = 0; property != nullptr && i < MAX_PROPERTY_LOOKUP_DEPTH; ++i) {
      if (std::string_view(NameText(property + 0x28u)) == name) return property;
      const uint8_t* next = nullptr;
      std::memcpy(&next, property + 0x20u, sizeof(next));
      property = next;
    }
    const uint8_t* super = nullptr;
    std::memcpy(&super, current_struct + 0x40u, sizeof(super));
    if (super == current_struct) break;
    current_struct = super;
  }
  return nullptr;
}

inline void* Find(const std::wstring& path) {
  if (state.find_object == nullptr) return nullptr;
  return state.find_object(nullptr, nullptr, path.c_str(), false);
}

inline uint8_t* GetItemByIndex(int32_t index) {
  if (index < 0 || state.count_address == nullptr || state.chunk_table_address == nullptr) {
    return nullptr;
  }
  int32_t count = 0;
  std::memcpy(&count, state.count_address, sizeof(count));
  if (index >= count) return nullptr;
  uint8_t** chunks = nullptr;
  std::memcpy(&chunks, state.chunk_table_address, sizeof(chunks));
  if (chunks == nullptr) return nullptr;
  uint8_t* chunk = nullptr;
  std::memcpy(&chunk, chunks + (index >> 16), sizeof(chunk));
  if (chunk == nullptr) return nullptr;
  return chunk + static_cast<std::size_t>(index & 0xFFFF) * 0x18;
}

inline uint8_t* GetItem(const void* object) {
  if (object == nullptr) return nullptr;
  int32_t index = 0;
  std::memcpy(&index, static_cast<const uint8_t*>(object) + 0x0C, sizeof(index));
  return GetItemByIndex(index);
}

inline bool IsAlive(const void* object, int32_t index, int32_t serial) {
  if (object == nullptr) return false;
  uint8_t* const item = GetItemByIndex(index);
  if (item == nullptr) return false;
  void* current = nullptr;
  std::memcpy(&current, item, sizeof(current));
  if (current != object) return false;
  const int32_t flags = std::atomic_ref<int32_t>(*reinterpret_cast<int32_t*>(item + 8))
                            .load(std::memory_order_acquire);
  if ((static_cast<uint32_t>(flags) & 0x30000000u) != 0u) return false;
  if (serial != 0) {
    int32_t stored_serial = 0;
    std::memcpy(&stored_serial, item + 0x10, sizeof(stored_serial));
    if (stored_serial != serial) return false;
  }
  return true;
}

inline bool IsUsable(const void* object) {
  uint8_t* const item = GetItem(object);
  if (item == nullptr) return false;
  const int32_t flags = std::atomic_ref<int32_t>(*reinterpret_cast<int32_t*>(item + 8))
                            .load(std::memory_order_acquire);
  return (static_cast<uint32_t>(flags) & 0x30000000u) == 0u;
}

inline bool Keep(void* object) {
  uint8_t* const item = GetItem(object);
  if (item == nullptr) return false;
  const int32_t previous = std::atomic_ref<int32_t>(*reinterpret_cast<int32_t*>(item + 8))
                               .fetch_or(0x40000000, std::memory_order_acq_rel);
  return (previous & 0x40000000) == 0;
}

inline void Release(void* object) {
  uint8_t* const item = GetItem(object);
  if (item == nullptr) return;
  std::atomic_ref<int32_t>(*reinterpret_cast<int32_t*>(item + 8))
      .fetch_and(~0x40000000, std::memory_order_acq_rel);
}

inline bool IsGameThread() {
  const DWORD id = game_thread_id.load(std::memory_order_acquire);
  return id != 0 && id == GetCurrentThreadId();
}

inline bool Initialize() {
  if (!state.scanned) {
    state.scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra game_objects: main module .text section is unavailable; game objects unavailable.");
      return false;
    }
    const uint8_t* const get_name_entry =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_NAME_ENTRY_PATTERN);
    if (get_name_entry == nullptr) {
      renodx::utils::log::w("fate-extra game_objects: name entry pattern was not found; game objects unavailable.");
      return false;
    }
    const uint8_t* const find_object =
        pattern_scan::FindUniquePattern(text.begin, text.size, FIND_OBJECT_PATTERN);
    if (find_object == nullptr) {
      renodx::utils::log::w("fate-extra game_objects: find object pattern was not found; game objects unavailable.");
      return false;
    }
    const uint8_t* const object_table =
        pattern_scan::FindUniquePattern(text.begin, text.size, OBJECT_TABLE_PATTERN);
    if (object_table == nullptr) {
      renodx::utils::log::w("fate-extra game_objects: object table pattern was not found; game objects unavailable.");
      return false;
    }
    const uint8_t* const rename =
        pattern_scan::FindUniquePattern(text.begin, text.size, RENAME_PATTERN);
    if (rename == nullptr) {
      renodx::utils::log::w("fate-extra game_objects: rename pattern was not found; game objects unavailable.");
      return false;
    }
    const uint8_t* const root_flag =
        pattern_scan::FindUniquePattern(text.begin, text.size, ROOT_FLAG_PATTERN);
    if (root_flag == nullptr) {
      renodx::utils::log::w("fate-extra game_objects: root flag pattern was not found; game objects unavailable.");
      return false;
    }
    const uint8_t* const name_entry_text =
        pattern_scan::FindUniquePattern(text.begin, text.size, NAME_ENTRY_TEXT_PATTERN);
    if (name_entry_text == nullptr) {
      renodx::utils::log::w("fate-extra game_objects: name entry pattern was not found; game objects unavailable.");
      return false;
    }
    // Another tool may hook the start of the name constructor, so resolve it from the calls
    // inside find object; calling it still works.
    const uint8_t* const make_name = pattern_scan::ResolveCall(text, find_object + 0x1FD);
    if (make_name == nullptr || pattern_scan::ResolveCall(text, find_object + 0x165) != make_name) {
      renodx::utils::log::w("fate-extra game_objects: make name calls do not match; game objects unavailable.");
      return false;
    }
    if (pattern_scan::ResolveCall(text, rename + 0x155) != find_object) {
      renodx::utils::log::w("fate-extra game_objects: rename find call does not match; game objects unavailable.");
      return false;
    }
    if (!pattern_scan::MatchesAll(text, object_table, OBJECT_TABLE_CHECKS)) {
      renodx::utils::log::w("fate-extra game_objects: object table fields do not match; game objects unavailable.");
      return false;
    }
    if (!pattern_scan::MatchesAll(text, root_flag, ROOT_FLAG_CHECKS)) {
      renodx::utils::log::w("fate-extra game_objects: root flag fields do not match; game objects unavailable.");
      return false;
    }
    if (!pattern_scan::MatchesAll(text, rename, RENAME_CHECKS)) {
      renodx::utils::log::w("fate-extra game_objects: rename fields do not match; game objects unavailable.");
      return false;
    }
    if (!pattern_scan::MatchesAll(text, name_entry_text, NAME_ENTRY_TEXT_CHECKS)) {
      renodx::utils::log::w("fate-extra game_objects: name entry fields do not match; game objects unavailable.");
      return false;
    }
    const uint8_t* const count_address = pattern_scan::ResolveRelative(object_table + 0x11);
    const uint8_t* const chunk_table_address = pattern_scan::ResolveRelative(object_table + 0x33);
    if (count_address == nullptr || chunk_table_address == nullptr) {
      renodx::utils::log::w("fate-extra game_objects: object table targets are outside the main module; game objects unavailable.");
      return false;
    }

    state.get_name_entry = reinterpret_cast<GetNameEntry>(const_cast<uint8_t*>(get_name_entry));
    state.make_name = reinterpret_cast<MakeNameFn>(const_cast<uint8_t*>(make_name));
    state.find_object = reinterpret_cast<FindObject>(const_cast<uint8_t*>(find_object));
    state.count_address = count_address;
    state.chunk_table_address = chunk_table_address;
    state.initialized = true;
  }
  return state.initialized;
}

}  // namespace fate_extra::game_objects
