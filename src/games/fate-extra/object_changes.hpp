#pragma once

#ifdef FATE_EXTRA_TRACY

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>

#include "./game_objects.hpp"

namespace fate_extra::object_changes {

struct Snapshot {
  std::array<uint8_t, 4096> bytes;
  std::size_t size = 0u;
};

inline void Take(const uint8_t* object, Snapshot* snapshot) {
  const uint8_t* type = nullptr;
  std::memcpy(&type, object + 0x10, sizeof(type));
  int32_t size = 0;
  std::memcpy(&size, type + 0x58, sizeof(size));
  snapshot->size = std::min(static_cast<std::size_t>(std::max(size, 0)), snapshot->bytes.size());
  std::memcpy(snapshot->bytes.data(), object, snapshot->size);
}

// Copies each reported range into the snapshot, so the last loop finds only bytes without a property.
inline std::string ChangedProperties(const uint8_t* object, Snapshot* before) {
  std::string text;
  if (std::memcmp(object, before->bytes.data(), before->size) == 0) return text;
  const uint8_t* type = nullptr;
  std::memcpy(&type, object + 0x10, sizeof(type));
  while (type != nullptr) {
    const uint8_t* property = nullptr;
    std::memcpy(&property, type + 0x50, sizeof(property));
    while (property != nullptr) {
      int32_t count = 0;
      int32_t element_size = 0;
      int32_t offset = 0;
      std::memcpy(&count, property + 0x38, sizeof(count));
      std::memcpy(&element_size, property + 0x3C, sizeof(element_size));
      std::memcpy(&offset, property + 0x4C, sizeof(offset));
      const std::size_t start = static_cast<std::size_t>(offset);
      const std::size_t size = static_cast<std::size_t>(count) * static_cast<std::size_t>(element_size);
      if (start + size <= before->size
          && std::memcmp(object + start, before->bytes.data() + start, size) != 0) {
        text += std::format("{}@0x{:x} ", game_objects::NameText(property + 0x28), start);
        std::memcpy(before->bytes.data() + start, object + start, size);
      }
      std::memcpy(&property, property + 0x20, sizeof(property));
    }
    std::memcpy(&type, type + 0x40, sizeof(type));
  }
  for (std::size_t i = 0u; i < before->size; ++i) {
    if (object[i] != before->bytes[i]) {
      text += std::format("native@0x{:x} ", i);
      break;
    }
  }
  return text;
}

}  // namespace fate_extra::object_changes

#endif
