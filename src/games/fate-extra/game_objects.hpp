#pragma once

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "../../utils/log.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::game_objects {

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
    // Another tool may hook the start of the name constructor, so resolve it from the call
    // inside find object; calling it still works.
    const std::size_t find_object_offset = static_cast<std::size_t>(find_object - text.begin);
    if (find_object_offset + 0x202u > text.size) {
      renodx::utils::log::w("fate-extra game_objects: make name call is truncated; game objects unavailable.");
      return false;
    }
    if (find_object[0x1FD] != 0xE8) {
      renodx::utils::log::w("fate-extra game_objects: make name call was not found; game objects unavailable.");
      return false;
    }
    int32_t make_name_disp = 0;
    std::memcpy(&make_name_disp, find_object + 0x1FE, sizeof(make_name_disp));
    const intptr_t make_name_offset = static_cast<intptr_t>(find_object_offset) + 0x202 + make_name_disp;
    if (make_name_offset < 0 || static_cast<std::size_t>(make_name_offset) >= text.size) {
      renodx::utils::log::w("fate-extra game_objects: make name target is outside .text; game objects unavailable.");
      return false;
    }
    const uint8_t* const make_name = text.begin + make_name_offset;
    const std::size_t object_table_offset = static_cast<std::size_t>(object_table - text.begin);
    if (object_table_offset + 0x37u > text.size) {
      renodx::utils::log::w("fate-extra game_objects: object table pattern is truncated; game objects unavailable.");
      return false;
    }
    int32_t count_disp = 0;
    int32_t chunk_table_disp = 0;
    std::memcpy(&count_disp, object_table + 0x11, sizeof(count_disp));
    std::memcpy(&chunk_table_disp, object_table + 0x33, sizeof(chunk_table_disp));
    const uint8_t* const count_address = object_table + 0x15 + count_disp;
    const uint8_t* const chunk_table_address = object_table + 0x37 + chunk_table_disp;

    const HMODULE module = GetModuleHandleW(nullptr);
    const auto* const module_base = reinterpret_cast<const uint8_t*>(module);
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
    const uintptr_t module_begin = reinterpret_cast<uintptr_t>(module_base);
    const uintptr_t module_end = module_begin + nt->OptionalHeader.SizeOfImage;
    const auto in_main_module = [module_begin, module_end](const void* address) {
      const uintptr_t value = reinterpret_cast<uintptr_t>(address);
      return value >= module_begin && value < module_end;
    };
    if (!in_main_module(count_address) || !in_main_module(chunk_table_address)) {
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
