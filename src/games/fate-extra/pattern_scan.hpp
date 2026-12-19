#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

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

template <std::size_t Size>
inline const uint8_t* FindUniquePattern(
    const uint8_t* begin, std::size_t size, const std::array<int, Size>& pattern) {
  if (begin == nullptr || size < Size) return nullptr;
  const uint8_t* found = nullptr;
  const std::size_t last = size - Size;
  for (std::size_t offset = 0u; offset <= last; ++offset) {
    if (pattern[0] >= 0 && begin[offset] != static_cast<uint8_t>(pattern[0])) continue;
    std::size_t index = 1u;
    while (index < Size) {
      if (pattern[index] >= 0 && begin[offset + index] != static_cast<uint8_t>(pattern[index])) break;
      ++index;
    }
    if (index != Size) continue;
    if (found != nullptr) return nullptr;
    found = begin + offset;
  }
  return found;
}

}  // namespace fate_extra::pattern_scan
