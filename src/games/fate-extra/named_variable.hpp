#pragma once

#include <Windows.h>

#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "./pattern_scan.hpp"

namespace fate_extra::named_variable {

enum class Kind : uint8_t {
  FLOAT,
  INTEGER,
};

struct Request {
  const char* name = nullptr;
  Kind kind = Kind::FLOAT;
};

struct Value {
  uint32_t* address = nullptr;
  bool applied = false;
  uint32_t written = 0;
  uint32_t original = 0;
};

struct Result {
  std::array<Value, 2> values = {};
  uint8_t count = 0;
  const char* reason = nullptr;
};

inline constexpr std::array<int, 18> CALL_AT_LEA_PLUS_7_PATTERN = {
    0xC7, 0x44, 0x24, 0x20, -1, -1, -1, -1, 0x48, 0x8D, 0x15, -1, -1, -1, -1, 0xFF, 0x50, -1,
};

inline constexpr std::array<int, 18> CALL_AT_LEA_PLUS_15_PATTERN = {
    0x48, 0x8D, 0x15, -1, -1, -1, -1, 0xC7, 0x44, 0x24, 0x20, -1, -1, -1, -1, 0xFF, 0x50, -1,
};

namespace internal {

inline const uint8_t* GetMainModuleEnd() {
  const HMODULE module = GetModuleHandleW(nullptr);
  if (module == nullptr) return nullptr;
  const auto* const base = reinterpret_cast<const uint8_t*>(module);
  const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return nullptr;
  const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    return nullptr;
  }
  if (nt->OptionalHeader.SizeOfImage == 0u) return nullptr;
  return base + nt->OptionalHeader.SizeOfImage;
}

}  // namespace internal

// Returns true when the zero-terminated UTF-16 name at name equals expected including the zero,
// reading only within the main module image ending at image_end.
inline bool MatchesName(const uint8_t* name, const char* expected, const uint8_t* image_end) {
  if (name == nullptr || expected == nullptr || image_end == nullptr) return false;
  const uintptr_t name_address = reinterpret_cast<uintptr_t>(name);
  const uintptr_t image_end_address = reinterpret_cast<uintptr_t>(image_end);
  if (name_address >= image_end_address) return false;
  const auto* const name_units = reinterpret_cast<const wchar_t*>(name);
  for (std::size_t unit_index = 0u;; ++unit_index) {
    const uintptr_t unit_address = name_address + unit_index * sizeof(wchar_t);
    if (unit_address > image_end_address
        || image_end_address - unit_address < sizeof(wchar_t)) {
      return false;
    }
    const wchar_t unit = name_units[unit_index];
    const wchar_t wanted =
        static_cast<wchar_t>(static_cast<unsigned char>(expected[unit_index]));
    if (unit != wanted) return false;
    if (unit == L'\0') return true;
  }
}

// Writes each name's unique registration instruction address L into lea_addresses, or nullptr when the
// name is missing or has more than one registration. Only the registration instructions and name strings
// are read; run-time pointer globals are not read. Returns nullptr on success or a short reason.
inline const char* FindRegistrations(
    std::span<const Request> requests, std::span<const uint8_t*> lea_addresses) {
  if (requests.size() != lea_addresses.size()) return "request and output counts differ";
  for (const uint8_t*& address : lea_addresses) address = nullptr;
  const auto text = pattern_scan::GetMainModuleText();
  if (text.status != pattern_scan::MainModuleTextStatus::OK) {
    return "main module .text section is unavailable";
  }
  const uint8_t* const image_end = internal::GetMainModuleEnd();
  if (image_end == nullptr) return "main module is unavailable";
  std::vector<uint8_t> match_counts(requests.size(), 0u);
  const auto collect = [&](const uint8_t* const lea) {
    const uint8_t* const name = pattern_scan::ResolveRelative(lea + 3);
    for (std::size_t request_index = 0u; request_index < requests.size(); ++request_index) {
      if (!MatchesName(name, requests[request_index].name, image_end)) continue;
      ++match_counts[request_index];
      lea_addresses[request_index] = (match_counts[request_index] == 1u ? lea : nullptr);
    }
  };
  pattern_scan::FindUniquePattern(
      text.begin, text.size, CALL_AT_LEA_PLUS_7_PATTERN, [&](const uint8_t* const match) {
        collect(match + 8);
        return false;
      });
  pattern_scan::FindUniquePattern(
      text.begin, text.size, CALL_AT_LEA_PLUS_15_PATTERN, [&](const uint8_t* const match) {
        collect(match);
        return false;
      });
  return nullptr;
}

// Applies wanted to value. Returns true when the shared value was written; previous (when not null)
// then receives the value it held before the write.
inline bool Apply(Value& value, uint32_t wanted, uint32_t* previous) {
  if (value.address == nullptr) return false;
  std::atomic_ref<uint32_t> current(*value.address);
  const uint32_t loaded = current.load(std::memory_order_relaxed);
  if (value.applied && loaded == value.written) {
    if (value.written == wanted) return false;
    current.store(wanted, std::memory_order_relaxed);
    if (previous != nullptr) *previous = loaded;
    value.written = wanted;
    return true;
  }
  if (loaded == wanted) {
    value.applied = false;
    return false;
  }
  value.original = loaded;
  current.store(wanted, std::memory_order_relaxed);
  if (previous != nullptr) *previous = loaded;
  value.written = wanted;
  value.applied = true;
  return true;
}

// Restores the original value when the slot still holds written. Returns true when it stored it.
inline bool Restore(Value& value) {
  if (!value.applied || value.address == nullptr) return false;
  std::atomic_ref<uint32_t> current(*value.address);
  uint32_t expected = value.written;
  const bool restored =
      current.compare_exchange_strong(expected, value.original, std::memory_order_relaxed);
  value.applied = false;
  return restored;
}

// Finds and proves each requested variable. Every check runs before any result is accepted.
inline void Scan(std::span<const Request> requests, std::span<Result> results) {
  if (requests.size() != results.size()) return;
  std::vector<const uint8_t*> lea_addresses(requests.size(), nullptr);
  const char* const scan_reason = FindRegistrations(requests, lea_addresses);
  const auto text = pattern_scan::GetMainModuleText();
  const uint8_t* const image_end = internal::GetMainModuleEnd();
  for (std::size_t request_index = 0u; request_index < requests.size(); ++request_index) {
    if (scan_reason != nullptr) {
      results[request_index] = Result{.reason = scan_reason};
      continue;
    }
    if (text.status != pattern_scan::MainModuleTextStatus::OK || image_end == nullptr) {
      results[request_index] = Result{.reason = "main module .text section is unavailable"};
      continue;
    }
    const uint8_t* const lea = lea_addresses[request_index];
    if (lea == nullptr) {
      results[request_index] = Result{.reason = "registration not found or not unique"};
      continue;
    }
    const uintptr_t text_begin = reinterpret_cast<uintptr_t>(text.begin);
    const uintptr_t text_end = text_begin + text.size;
    const uintptr_t lea_address = reinterpret_cast<uintptr_t>(lea);
    if (lea_address < text_begin || lea_address >= text_end) {
      results[request_index] = Result{.reason = "registration is outside the main module .text section"};
      continue;
    }
    const std::size_t remaining = text_end - lea_address;
    uint8_t slot = 0u;
    std::size_t call_offset = 0u;
    if (remaining >= 10u && lea[7] == 0xFFu && lea[8] == 0x50u) {
      slot = lea[9];
      call_offset = 7u;
    } else if (remaining >= 18u && lea[7] == 0xC7u && lea[8] == 0x44u && lea[9] == 0x24u
               && lea[10] == 0x20u && lea[15] == 0xFFu && lea[16] == 0x50u) {
      slot = lea[17];
      call_offset = 15u;
    } else {
      results[request_index] = Result{.reason = "registration shape is not recognized"};
      continue;
    }
    const bool float_slot = slot == 0x10u || slot == 0x30u;
    const bool int_slot = slot == 0x18u || slot == 0x38u;
    if (!float_slot && !int_slot) {
      results[request_index] = Result{.reason = "registration slot is not a known kind"};
      continue;
    }
    const bool wanted_float = requests[request_index].kind == Kind::FLOAT;
    if (float_slot != wanted_float) {
      results[request_index] = Result{.reason = "kind does not match"};
      continue;
    }
    const bool is_variable = slot == 0x10u || slot == 0x18u;
    const uintptr_t call = lea_address + call_offset;
    const uintptr_t image_end_value = reinterpret_cast<uintptr_t>(image_end);
    uint32_t* values[2] = {nullptr, nullptr};
    uint8_t count = 0u;
    const char* reason = nullptr;
    if (is_variable) {
      if (text_end - call < 47u) {
        reason = "variable pointer stores do not fit";
      }
      const uint8_t* const object_store = reinterpret_cast<const uint8_t*>(call + 10u);
      const uint8_t* const data_store = reinterpret_cast<const uint8_t*>(call + 40u);
      if (reason == nullptr
          && (object_store[0] != 0x48u || object_store[1] != 0x89u || object_store[2] != 0x05u
              || data_store[0] != 0x48u || data_store[1] != 0x89u || data_store[2] != 0x05u)) {
        reason = "variable pointer stores not found";
      }
      const uint8_t* object_global = nullptr;
      const uint8_t* data_global = nullptr;
      if (reason == nullptr) {
        object_global = pattern_scan::ResolveRelative(object_store + 3);
        data_global = pattern_scan::ResolveRelative(data_store + 3);
        if (object_global == nullptr || data_global == nullptr) {
          reason = "pointer global is outside the main module";
        }
      }
      if (reason == nullptr && (image_end_value - reinterpret_cast<uintptr_t>(object_global) < sizeof(void*)
                                || image_end_value - reinterpret_cast<uintptr_t>(data_global) < sizeof(void*))) {
        reason = "pointer global does not fit in the main module";
      }
      if (reason == nullptr
          && reinterpret_cast<uintptr_t>(data_global)
                 != reinterpret_cast<uintptr_t>(object_global) + sizeof(void*)) {
        reason = "data global does not follow object global";
      }
      void* object_pointer = nullptr;
      void* data_pointer = nullptr;
      if (reason == nullptr) {
        std::memcpy(&object_pointer, object_global, sizeof(object_pointer));
        std::memcpy(&data_pointer, data_global, sizeof(data_pointer));
        if (object_pointer == nullptr || data_pointer == nullptr) {
          reason = "object or data pointer is null";
        }
      }
      if (reason == nullptr
          && reinterpret_cast<uintptr_t>(data_pointer)
                 != reinterpret_cast<uintptr_t>(object_pointer) + 0x48u) {
        reason = "object layout does not match";
      }
      if (reason == nullptr) {
        values[0] = reinterpret_cast<uint32_t*>(data_pointer);
        values[1] = values[0] + 1;
        count = 2u;
      }
    } else {
      if (call_offset != 7u) {
        reason = "reference registration shape is not recognized";
      } else if (lea_address - text_begin < 15u) {
        reason = "reference value instruction does not fit";
      } else {
        const uint8_t* const value_instruction = reinterpret_cast<const uint8_t*>(lea_address - 15u);
        if (value_instruction[0] != 0x4Cu || value_instruction[1] != 0x8Du
            || value_instruction[2] != 0x05u) {
          reason = "reference value instruction not found";
        } else {
          const uint8_t* const value = pattern_scan::ResolveRelative(value_instruction + 3);
          if (value == nullptr) {
            reason = "reference value is outside the main module";
          } else if (reinterpret_cast<uintptr_t>(value) % 4u != 0u) {
            reason = "reference value is not 4-byte aligned";
          } else if (image_end_value - reinterpret_cast<uintptr_t>(value) < sizeof(uint32_t)) {
            reason = "reference value is outside the main module";
          } else {
            values[0] = const_cast<uint32_t*>(reinterpret_cast<const uint32_t*>(value));
            count = 1u;
          }
        }
      }
    }
    if (reason == nullptr) {
      for (uint8_t value_index = 0u; value_index < count; ++value_index) {
        const uint32_t bits =
            std::atomic_ref<uint32_t>(*values[value_index]).load(std::memory_order_relaxed);
        if (wanted_float) {
          const float current = std::bit_cast<float>(bits);
          if (!std::isfinite(current)
              || (current != 0.0f && (std::fabs(current) < 1e-6f || std::fabs(current) > 1e6f))) {
            reason = "current value is not a plausible float";
            break;
          }
        } else {
          const int32_t current = std::bit_cast<int32_t>(bits);
          if (current < -1 || current > 200000000) {
            reason = "current value is not a plausible int";
            break;
          }
        }
      }
    }
    if (reason != nullptr) {
      results[request_index] = Result{.reason = reason};
      continue;
    }
    Result result = {};
    result.count = count;
    for (uint8_t value_index = 0u; value_index < count; ++value_index) {
      result.values[value_index].address = values[value_index];
    }
    results[request_index] = result;
  }
}

}  // namespace fate_extra::named_variable
