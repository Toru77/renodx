#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <span>
#include <string_view>

namespace fate_extra::pattern_scan {

enum class MainModuleTextStatus : uint8_t {
  OK,
  MODULE_UNAVAILABLE,
  INVALID_HEADERS,
  TEXT_UNAVAILABLE,
};

struct MainModuleText {
  const uint8_t* begin = nullptr;
  std::size_t size = 0u;
  MainModuleTextStatus status = MainModuleTextStatus::OK;
};

inline MainModuleText GetMainModuleText() {
  const HMODULE module = GetModuleHandleW(nullptr);
  if (module == nullptr) {
    return {.status = MainModuleTextStatus::MODULE_UNAVAILABLE};
  }
  const auto* const base = reinterpret_cast<const uint8_t*>(module);
  const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
    return {.status = MainModuleTextStatus::INVALID_HEADERS};
  }
  const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    return {.status = MainModuleTextStatus::INVALID_HEADERS};
  }
  const IMAGE_SECTION_HEADER* text = nullptr;
  const auto* const sections = IMAGE_FIRST_SECTION(nt);
  for (WORD i = 0u; i < nt->FileHeader.NumberOfSections; ++i) {
    if (std::memcmp(sections[i].Name, ".text", 5) == 0) {
      text = &sections[i];
      break;
    }
  }
  const std::size_t image_size = nt->OptionalHeader.SizeOfImage;
  if (text == nullptr || text->VirtualAddress >= image_size) {
    return {.status = MainModuleTextStatus::TEXT_UNAVAILABLE};
  }
  return {
      .begin = base + text->VirtualAddress,
      .size = std::min<std::size_t>(text->Misc.VirtualSize, image_size - text->VirtualAddress),
      .status = MainModuleTextStatus::OK,
  };
}

template <std::size_t Size, typename Accept>
inline const uint8_t* FindUniquePattern(
    const uint8_t* begin, std::size_t size, const std::array<int, Size>& pattern, Accept&& accept) {
  if (begin == nullptr || Size == 0u || size < Size) return nullptr;
  const auto is_common = [](int value) {
    switch (value) {
      case 0x00:
      case 0x0F:
      case 0x24:
      case 0x40:
      case 0x41:
      case 0x44:
      case 0x48:
      case 0x4C:
      case 0x83:
      case 0x89:
      case 0x8B:
      case 0x8D:
      case 0xC0:
      case 0xCC:
      case 0xE8:
      case 0xFF:
        return true;
      default:
        return false;
    }
  };
  const auto matches_at = [&](std::size_t offset) {
    for (std::size_t index = 0u; index < Size; ++index) {
      if (pattern[index] >= 0 && begin[offset + index] != static_cast<uint8_t>(pattern[index])) {
        return false;
      }
    }
    return true;
  };
  std::size_t first_index = Size;
  std::size_t second_index = Size;
  for (std::size_t index = 0u; index < Size; ++index) {
    const int value = pattern[index];
    if (value < 0 || is_common(value)) continue;
    if (first_index == Size) {
      first_index = index;
    } else {
      second_index = index;
      break;
    }
  }
  const std::size_t last = size - Size;
  const uint8_t* found = nullptr;
  if (second_index == Size) {
    for (std::size_t offset = 0u; offset <= last; ++offset) {
      if (!matches_at(offset)) continue;
      const uint8_t* const match = begin + offset;
      if (!accept(match)) continue;
      if (found != nullptr) return nullptr;
      found = match;
    }
    return found;
  }
  const __m128i first_vector =
      _mm_set1_epi8(static_cast<char>(static_cast<uint8_t>(pattern[first_index])));
  const __m128i second_vector =
      _mm_set1_epi8(static_cast<char>(static_cast<uint8_t>(pattern[second_index])));
  std::size_t block_start = 0u;
  while (block_start + 16u <= last + 1u) {
    const __m128i first_bytes =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(begin + block_start + first_index));
    const __m128i second_bytes =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(begin + block_start + second_index));
    unsigned int mask = static_cast<unsigned int>(_mm_movemask_epi8(
        _mm_and_si128(
            _mm_cmpeq_epi8(first_bytes, first_vector),
            _mm_cmpeq_epi8(second_bytes, second_vector))));
    while (mask != 0u) {
      const unsigned int bit = static_cast<unsigned int>(std::countr_zero(mask));
      mask &= mask - 1u;
      const std::size_t offset = block_start + bit;
      if (!matches_at(offset)) continue;
      const uint8_t* const match = begin + offset;
      if (!accept(match)) continue;
      if (found != nullptr) return nullptr;
      found = match;
    }
    block_start += 16u;
  }
  for (std::size_t offset = block_start; offset <= last; ++offset) {
    if (!matches_at(offset)) continue;
    const uint8_t* const match = begin + offset;
    if (!accept(match)) continue;
    if (found != nullptr) return nullptr;
    found = match;
  }
  return found;
}

template <std::size_t Size>
inline const uint8_t* FindUniquePattern(
    const uint8_t* begin, std::size_t size, const std::array<int, Size>& pattern) {
  return FindUniquePattern(begin, size, pattern, [](const uint8_t*) {
    return true;
  });
}

struct ByteCheck {
  std::size_t offset = 0u;
  std::string_view bytes;
};

inline bool MatchesAll(
    const MainModuleText& text, const uint8_t* function, std::span<const ByteCheck> checks) {
  if (text.status != MainModuleTextStatus::OK || text.begin == nullptr || function == nullptr) return false;
  const uintptr_t text_begin = reinterpret_cast<uintptr_t>(text.begin);
  const uintptr_t text_end = text_begin + text.size;
  const uintptr_t function_address = reinterpret_cast<uintptr_t>(function);
  if (function_address < text_begin || function_address >= text_end) return false;
  for (const ByteCheck& check : checks) {
    if (check.offset > text_end - function_address) return false;
    const uintptr_t address = function_address + check.offset;
    if (check.bytes.size() > text_end - address) return false;
    if (!check.bytes.empty() && std::memcmp(reinterpret_cast<const void*>(address), check.bytes.data(), check.bytes.size()) != 0) {
      return false;
    }
  }
  return true;
}

inline const uint8_t* ResolveRelative(const uint8_t* displacement, std::size_t trailing_bytes = 0u) {
  if (displacement == nullptr) return nullptr;
  const HMODULE module = GetModuleHandleW(nullptr);
  if (module == nullptr) return nullptr;
  const auto* const module_base = reinterpret_cast<const uint8_t*>(module);
  const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return nullptr;
  const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return nullptr;
  const std::size_t image_size = nt->OptionalHeader.SizeOfImage;
  const uintptr_t image_begin = reinterpret_cast<uintptr_t>(module_base);
  const uintptr_t image_end = image_begin + image_size;
  const uintptr_t displacement_address = reinterpret_cast<uintptr_t>(displacement);
  if (displacement_address < image_begin || displacement_address > image_end
      || image_end - displacement_address < sizeof(int32_t)) {
    return nullptr;
  }
  if (trailing_bytes > image_end - displacement_address - sizeof(int32_t)) return nullptr;
  int32_t value = 0;
  std::memcpy(&value, displacement, sizeof(value));
  const uintptr_t next_instruction = displacement_address + sizeof(int32_t) + trailing_bytes;
  const intptr_t target = static_cast<intptr_t>(next_instruction) + static_cast<intptr_t>(value);
  if (target < static_cast<intptr_t>(image_begin) || target >= static_cast<intptr_t>(image_end)) return nullptr;
  return reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(target));
}

inline const uint8_t* ResolveCall(const MainModuleText& text, const uint8_t* instruction) {
  if (text.status != MainModuleTextStatus::OK || text.begin == nullptr || instruction == nullptr) return nullptr;
  const uintptr_t text_begin = reinterpret_cast<uintptr_t>(text.begin);
  const uintptr_t text_end = text_begin + text.size;
  const uintptr_t instruction_address = reinterpret_cast<uintptr_t>(instruction);
  if (instruction_address < text_begin || instruction_address > text_end
      || text_end - instruction_address < 5u) {
    return nullptr;
  }
  if (instruction[0] != 0xE8 && instruction[0] != 0xE9) return nullptr;
  const uint8_t* const target = ResolveRelative(instruction + 1);
  const uintptr_t target_address = reinterpret_cast<uintptr_t>(target);
  if (target == nullptr || target_address < text_begin || target_address >= text_end) return nullptr;
  return target;
}

inline constexpr uint32_t KNOWN_TIMESTAMP = 0x6B063F09u;
inline constexpr uint32_t KNOWN_IMAGE_SIZE = 0x06B8A000u;

inline bool IsKnownBuild() {
  const HMODULE module = GetModuleHandleW(nullptr);
  if (module == nullptr) return false;
  const auto* const base = reinterpret_cast<const uint8_t*>(module);
  const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return false;
  const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
  return nt->FileHeader.TimeDateStamp == KNOWN_TIMESTAMP
         && nt->OptionalHeader.SizeOfImage == KNOWN_IMAGE_SIZE;
}

}  // namespace fate_extra::pattern_scan
