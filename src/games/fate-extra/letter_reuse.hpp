#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>
#include <vector>
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#endif

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::last_text_only {
inline bool Installed();
}

namespace fate_extra::letter_reuse {

using namespace std::string_view_literals;

using CharacterReset = void(__fastcall*)(uint8_t* character);
using CharacterTake = uint8_t*(__fastcall*)(uint8_t* context);

inline constexpr std::size_t MAX_ENTRIES = 1024u;
inline constexpr std::size_t WEAK_POINTER_BYTES = 32u;
inline constexpr std::size_t WEAK_POINTER_OFFSET = 0xD8u;
inline constexpr std::array<std::size_t, 6> INNER_WIDGET_OFFSETS = {
    0x260u, 0x268u, 0x270u, 0x278u, 0x280u, 0x288u};
inline constexpr std::array<std::size_t, 3> TEXT_BLOCK_OFFSETS = {
    0x268u, 0x270u, 0x278u};

enum class LetterState : uint8_t {
  RETURNING,
  POOLED,
  IN_USE,
};

struct Entry {
  uint8_t* character = nullptr;
  uint8_t* object = nullptr;
  void* controller = nullptr;
  int32_t index = 0;
  int32_t serial = 0;
  std::array<uint8_t, WEAK_POINTER_BYTES> saved = {};
  LetterState state = LetterState::RETURNING;
  bool constructed = true;
};

struct State {
  CharacterReset reset_character = nullptr;
  CharacterTake take_character = nullptr;
  reshade::api::device* device = nullptr;
  std::vector<Entry> entries;
  bool installed = false;
  bool settling = false;
#ifdef FATE_EXTRA_TRACY
  uint64_t letter_differences = 0u;
  bool difference_warned = false;
#endif
};
inline State state;

struct SettleGuard {
  bool& flag = state.settling;
  bool previous = state.settling;
  explicit SettleGuard() : flag(state.settling), previous(state.settling) {
    flag = true;
  }
  ~SettleGuard() {
    flag = previous;
  }
};

inline constexpr std::array<int, 25> CHARACTER_RESET_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9,
    0x0F, 0x29, 0x74, 0x24, 0x20, 0x48, 0x8B, 0x89, 0x68, 0x02, 0x00, 0x00,
};

inline constexpr std::array<int, 25> CHARACTER_TAKE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83,
    0xEC, 0x20, 0x44, 0x8B, 0x81, 0x90, 0x01, 0x00, 0x00, 0x48, 0x8B, 0xF1,
};

inline constexpr std::array<int, 31> LETTER_FONT_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x7C, 0x24, 0x10, 0x55, 0x48, 0x8B, 0xEC, 0x48, 0x81,
    0xEC, 0x80, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x02, 0x48, 0x8B, 0xDA, 0x0F, 0x10, 0x42, 0x10,
};

inline constexpr std::array<int, 31> TAKE_WIDGET_PATTERN = {
    0x48, 0x8B, 0xC4, 0x57, 0x41, 0x54, 0x48, 0x83, 0xEC, 0x58, 0x48, 0x89, 0x58, 0x10, 0x33, 0xFF,
    0x48, 0x89, 0x68, 0x18, 0x4C, 0x8B, 0xE2, 0x48, 0x89, 0x70, 0x20, 0x4C, 0x89, 0x68, 0xE8,
};

inline constexpr std::array<int, 41> RESET_WIDGET_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9, 0xE8, -1, -1, -1, -1, 0x84, 0xC0, 0x0F,
    0x84, -1, -1, -1, -1, 0x48, 0x8B, 0x83, 0x50, 0x03, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x0F, 0x84,
    -1, -1, -1, -1, 0x8B, 0x40, 0x0C,
};

// URecTextBlock inner widget pointers.
inline constexpr std::array<pattern_scan::ByteCheck, 5> CHARACTER_RESET_CHECKS = {{
    {.offset = 0x24u, .bytes = "\x48\x8B\x83\x68\x02\x00\x00"sv},
    {.offset = 0x4Au, .bytes = "\x48\x8B\x83\x78\x02\x00\x00"sv},
    {.offset = 0x6Bu, .bytes = "\x48\x8B\x8B\x60\x02\x00\x00"sv},
    {.offset = 0x7Du, .bytes = "\x48\x8B\x8B\x88\x02\x00\x00"sv},
    {.offset = 0xA9u, .bytes = "\x48\x8B\x8B\x80\x02\x00\x00"sv},
}};

// URecTextBlock letter in use flag.
inline constexpr std::array<pattern_scan::ByteCheck, 1> CHARACTER_TAKE_CHECKS = {{
    {.offset = 0x45u, .bytes = "\x80\xB8\x11\x03\x00\x00\x00"sv},
}};

// URecTextBlock inner widget 0x270.
inline constexpr std::array<pattern_scan::ByteCheck, 1> LETTER_FONT_CHECKS = {{
    {.offset = 0xBCu, .bytes = "\x48\x8B\x8F\x70\x02\x00\x00"sv},
}};

// UWidget Slate widget references, weak reference count and virtual slots.
inline constexpr std::array<pattern_scan::ByteCheck, 7> TAKE_WIDGET_CHECKS = {{
    {.offset = 0x56u, .bytes = "\x49\x8B\xB6\xD8\x00\x00\x00"sv},
    {.offset = 0xD3u, .bytes = "\x49\x8B\x8E\xE0\x00\x00\x00"sv},
    {.offset = 0xF3u, .bytes = "\x83\x69\x0C\x01"sv},
    {.offset = 0x13Eu, .bytes = "\x49\x8B\x9E\xF0\x00\x00\x00"sv},
    {.offset = 0x156u, .bytes = "\x49\x8B\xB6\xE8\x00\x00\x00"sv},
    {.offset = 0x38Cu, .bytes = "\xFF\x90\xA8\x02\x00\x00"sv},
    {.offset = 0x398u, .bytes = "\xFF\x90\xC0\x02\x00\x00"sv},
}};

// UUserWidget native destruct slot.
inline constexpr std::array<pattern_scan::ByteCheck, 1> RESET_WIDGET_CHECKS = {{
    {.offset = 0xA3u, .bytes = "\xFF\x90\x28\x03\x00\x00"sv},
}};

inline bool IsZero(const uint8_t* data, std::size_t size) {
  for (std::size_t i = 0u; i < size; ++i) {
    if (data[i] != 0u) return false;
  }
  return true;
}

inline void* ReadPointer(const uint8_t* base, std::size_t offset) {
  void* value = nullptr;
  std::memcpy(&value, base + offset, sizeof(value));
  return value;
}

inline int32_t ReadSharedCount(const void* controller) {
  int32_t value = 0;
  std::memcpy(&value, static_cast<const uint8_t*>(controller) + 8, sizeof(value));
  return value;
}

inline void CallVirtual(uint8_t* object, std::size_t offset) {
  void* const* vtable = nullptr;
  std::memcpy(&vtable, object, sizeof(vtable));
  const auto call = reinterpret_cast<void(__fastcall*)(uint8_t*)>(vtable[offset / sizeof(void*)]);
  call(object);
}

inline void DropReference(void* controller) {
  if (controller == nullptr) return;
  auto* const bytes = static_cast<uint8_t*>(controller);
  int32_t shared = 0;
  std::memcpy(&shared, bytes + 8, sizeof(shared));
  if (shared <= 0) return;
  --shared;
  std::memcpy(bytes + 8, &shared, sizeof(shared));
  if (shared != 0) return;

  void* const* vtable = nullptr;
  std::memcpy(&vtable, bytes, sizeof(vtable));
  reinterpret_cast<void(__fastcall*)(void*)>(vtable[0])(controller);
  int32_t weak = 0;
  std::memcpy(&weak, bytes + 0xC, sizeof(weak));
  --weak;
  std::memcpy(bytes + 0xC, &weak, sizeof(weak));
  if (weak != 0) return;
  void* const* current_vtable = nullptr;
  std::memcpy(&current_vtable, bytes, sizeof(current_vtable));
  reinterpret_cast<void(__fastcall*)(void*, int32_t)>(current_vtable[1])(controller, 1);
}

inline void ReleaseSavedWeakReferences(const Entry& entry) {
  for (std::size_t offset = 0u; offset < WEAK_POINTER_BYTES; offset += 16u) {
    void* const controller = ReadPointer(entry.saved.data(), offset + 8u);
    if (controller == nullptr) continue;
    auto* const bytes = static_cast<uint8_t*>(controller);
    int32_t weak = 0;
    std::memcpy(&weak, bytes + 0xC, sizeof(weak));
    --weak;
    std::memcpy(bytes + 0xC, &weak, sizeof(weak));
    if (weak != 0) continue;
    void* const* vtable = nullptr;
    std::memcpy(&vtable, bytes, sizeof(vtable));
    reinterpret_cast<void(__fastcall*)(void*, int32_t)>(vtable[1])(controller, 1);
  }
}

inline void DropEntryReference(Entry& entry) {
  DropReference(entry.controller);
  if (entry.state == LetterState::POOLED) {
    ReleaseSavedWeakReferences(entry);
  }
}

inline Entry* FindEntry(uint8_t* character) {
  for (Entry& entry : state.entries) {
    if (entry.character == character) return &entry;
  }
  return nullptr;
}

inline uint8_t* ValidateEntry(const Entry& entry) {
  uint8_t* const item = game_objects::GetItemByIndex(entry.index);
  if (item == nullptr) return nullptr;
  void* object = nullptr;
  int32_t serial = 0;
  std::memcpy(&object, item, sizeof(object));
  std::memcpy(&serial, item + 0x10, sizeof(serial));
  if (object != entry.character || serial != entry.serial) return nullptr;
  const int32_t flags = std::atomic_ref<int32_t>(*reinterpret_cast<int32_t*>(item + 8))
                            .load(std::memory_order_acquire);
  if ((static_cast<uint32_t>(flags) & 0x30000000u) != 0u) return nullptr;
  return item;
}

inline bool WeakPointersFit(const Entry& entry) {
  if (std::memcmp(entry.character + WEAK_POINTER_OFFSET, entry.saved.data(), WEAK_POINTER_BYTES) != 0) {
    return false;
  }
  return ReadPointer(entry.character, 0xE8) == entry.object
         && ReadPointer(entry.character, 0xF0) == entry.controller;
}

inline void __fastcall HookCharacterReset(uint8_t* character) {
  if (state.reset_character == nullptr) return;
  state.reset_character(character);
  if (!game_objects::IsGameThread() || character == nullptr) return;
  if (options::reuse_subtitle_letters == 0.f) return;

  uint8_t in_use = 0u;
  std::memcpy(&in_use, character + 0x311, sizeof(in_use));
  if (in_use != 0u) return;

  int32_t index = 0;
  std::memcpy(&index, character + 0x0C, sizeof(index));
  uint8_t* const item = game_objects::GetItemByIndex(index);
  if (item == nullptr) return;
  void* item_object = nullptr;
  int32_t serial = 0;
  std::memcpy(&item_object, item, sizeof(item_object));
  std::memcpy(&serial, item + 0x10, sizeof(serial));
  if (item_object != character) return;

  auto* const object = static_cast<uint8_t*>(ReadPointer(character, 0xE8));
  void* const controller = ReadPointer(character, 0xF0);
  if (object == nullptr || controller == nullptr) return;
  int32_t shared = ReadSharedCount(controller);
  if (shared <= 0) return;

  if (Entry* const existing = FindEntry(character); existing != nullptr) {
    if (ValidateEntry(*existing) != nullptr) {
      if (!WeakPointersFit(*existing)) return;
      if (existing->state == LetterState::IN_USE) {
        existing->state = LetterState::RETURNING;
      }
      return;
    }
    Entry entry = *existing;
    state.entries.erase(state.entries.begin() + (existing - state.entries.data()));
    {
      const SettleGuard guard;
      DropEntryReference(entry);
    }
    if (FindEntry(character) != nullptr) return;
    if (ReadPointer(character, 0xE8) != object || ReadPointer(character, 0xF0) != controller) return;
    shared = ReadSharedCount(controller);
    if (shared <= 0) return;
    int32_t current_index = 0;
    std::memcpy(&current_index, character + 0x0C, sizeof(current_index));
    uint8_t* const current_item = game_objects::GetItemByIndex(current_index);
    if (current_item == nullptr) return;
    void* current_item_object = nullptr;
    int32_t current_serial = 0;
    std::memcpy(&current_item_object, current_item, sizeof(current_item_object));
    std::memcpy(&current_serial, current_item + 0x10, sizeof(current_serial));
    if (current_item_object != character) return;
    index = current_index;
    serial = current_serial;
  }

  if (state.entries.size() >= MAX_ENTRIES) return;
  const int32_t pinned = shared + 1;
  std::memcpy(static_cast<uint8_t*>(controller) + 8, &pinned, sizeof(pinned));

  Entry entry = {};
  entry.character = character;
  entry.object = object;
  entry.controller = controller;
  entry.index = index;
  entry.serial = serial;
  std::memcpy(entry.saved.data(), character + WEAK_POINTER_OFFSET, WEAK_POINTER_BYTES);
  entry.state = LetterState::RETURNING;
  entry.constructed = true;
  state.entries.push_back(std::move(entry));
}

inline uint8_t* __fastcall HookCharacterTake(uint8_t* context) {
  if (state.take_character == nullptr) return nullptr;
  uint8_t* const character = state.take_character(context);
  if (!game_objects::IsGameThread() || character == nullptr) return character;
  if (options::reuse_subtitle_letters == 0.f) return character;
  const SettleGuard guard;

  Entry* const found = FindEntry(character);
  if (found == nullptr) return character;
  Entry entry = *found;
  state.entries.erase(state.entries.begin() + (found - state.entries.data()));

  if (ValidateEntry(entry) == nullptr) {
    DropEntryReference(entry);
    return character;
  }

  if (entry.state == LetterState::IN_USE) {
    state.entries.push_back(entry);
    return character;
  }

  if (entry.state == LetterState::POOLED) {
    if (!IsZero(character + WEAK_POINTER_OFFSET, WEAK_POINTER_BYTES)) {
      DropEntryReference(entry);
      return character;
    }
    std::memcpy(character + WEAK_POINTER_OFFSET, entry.saved.data(), WEAK_POINTER_BYTES);
    entry.state = LetterState::IN_USE;
    state.entries.push_back(entry);
    return character;
  }

  if (ReadSharedCount(entry.controller) > 1) {
    DropEntryReference(entry);
    return character;
  }
  if (!WeakPointersFit(entry)) {
    DropEntryReference(entry);
    return character;
  }
  if (entry.constructed) {
    CallVirtual(character, 0x328);
    entry.constructed = false;
  }
  if (ValidateEntry(entry) == nullptr || FindEntry(character) != nullptr) {
    DropEntryReference(entry);
    return character;
  }
  std::memcpy(entry.saved.data(), character + WEAK_POINTER_OFFSET, WEAK_POINTER_BYTES);
  entry.state = LetterState::IN_USE;
  state.entries.push_back(entry);
  return character;
}

inline void Settle() {
  if (!game_objects::IsGameThread()) return;
  if (state.settling) return;
  const SettleGuard settle_guard;
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Settle letters");
#endif

  const bool reuse = options::reuse_subtitle_letters != 0.f;
  std::size_t reused = 0u;
  std::size_t rebuilt = 0u;
  std::size_t remaining = state.entries.size();

  while (remaining > 0u && !state.entries.empty()) {
    --remaining;
    Entry entry = state.entries.front();
    state.entries.erase(state.entries.begin());

    if (ValidateEntry(entry) == nullptr) {
      DropEntryReference(entry);
      ++rebuilt;
      continue;
    }

    if (entry.state == LetterState::RETURNING) {
      if (ReadSharedCount(entry.controller) > 1) {
        if (reuse) {
          state.entries.push_back(entry);
        } else {
          DropEntryReference(entry);
        }
        continue;
      }
      if (!WeakPointersFit(entry)) {
        DropEntryReference(entry);
        ++rebuilt;
        continue;
      }
      if (!reuse) {
        DropEntryReference(entry);
        continue;
      }
      if (entry.constructed) {
        CallVirtual(entry.character, 0x328);
        entry.constructed = false;
        if (ValidateEntry(entry) == nullptr) {
          DropEntryReference(entry);
          ++rebuilt;
          continue;
        }
      }
      std::memcpy(entry.saved.data(), entry.character + WEAK_POINTER_OFFSET, WEAK_POINTER_BYTES);
      std::memset(entry.character + WEAK_POINTER_OFFSET, 0, WEAK_POINTER_BYTES);
      entry.state = LetterState::POOLED;
      if (FindEntry(entry.character) != nullptr) {
        DropEntryReference(entry);
        ++rebuilt;
        continue;
      }
      state.entries.push_back(entry);
      continue;
    }

    if (entry.state == LetterState::POOLED) {
      if (!IsZero(entry.character + WEAK_POINTER_OFFSET, WEAK_POINTER_BYTES)) {
        DropEntryReference(entry);
        ++rebuilt;
        continue;
      }
      if (reuse) {
        state.entries.push_back(entry);
      } else {
        std::memcpy(entry.character + WEAK_POINTER_OFFSET, entry.saved.data(), WEAK_POINTER_BYTES);
        DropReference(entry.controller);
      }
      continue;
    }

    if (!WeakPointersFit(entry)) {
      DropEntryReference(entry);
      ++rebuilt;
      continue;
    }
    if (ReadSharedCount(entry.controller) <= 1) {
      if (reuse) {
        state.entries.push_back(entry);
      } else {
        DropEntryReference(entry);
      }
      continue;
    }
#ifdef FATE_EXTRA_TRACY
    const auto note_difference = [&](const char* field) {
      if (!state.difference_warned) {
        state.difference_warned = true;
        renodx::utils::log::w(
            "fate-extra letter_reuse: reused letter ", renodx::utils::log::AsPtr(entry.character),
            " differs in ", field, ".");
      }
      return true;
    };
    const auto compare_field = [&](const char* field, const void* left, const void* right, std::size_t size) {
      if (std::memcmp(left, right, size) == 0) return false;
      return note_difference(field);
    };
    bool difference = false;
    constexpr std::array<uint8_t, 5> VISIBILITY_MAP = {0x19u, 0x02u, 0x04u, 0x01u, 0x11u};
    uint8_t visibility = 0u;
    std::memcpy(&visibility, entry.character + 0xC3, sizeof(visibility));
    uint8_t slate_visibility = 0u;
    std::memcpy(&slate_visibility, entry.object + 0x1B8, sizeof(slate_visibility));
    if (visibility >= VISIBILITY_MAP.size() || slate_visibility != VISIBILITY_MAP[visibility]) {
      difference = note_difference("visibility") || difference;
    }
    difference = compare_field(
                     "render opacity", entry.character + 0xC4, entry.object + 0x1D0, sizeof(float))
                 || difference;

    constexpr float DEFAULT_SCALE = 1.f;
    float scale_x = 0.f;
    float scale_y = 0.f;
    float shear_x = 0.f;
    float shear_y = 0.f;
    float angle = 0.f;
    std::memcpy(&scale_x, entry.character + 0x98, sizeof(scale_x));
    std::memcpy(&scale_y, entry.character + 0x9C, sizeof(scale_y));
    std::memcpy(&shear_x, entry.character + 0xA0, sizeof(shear_x));
    std::memcpy(&shear_y, entry.character + 0xA4, sizeof(shear_y));
    std::memcpy(&angle, entry.character + 0xA8, sizeof(angle));
    if (scale_x == DEFAULT_SCALE && scale_y == DEFAULT_SCALE && shear_x == 0.f && shear_y == 0.f
        && angle == 0.f) {
      difference = compare_field(
                       "render transform", entry.character + 0x90, entry.object + 0x1E8, sizeof(float) * 2)
                   || difference;
    }

    for (const std::size_t offset : TEXT_BLOCK_OFFSETS) {
      const auto* const block = static_cast<const uint8_t*>(ReadPointer(entry.character, offset));
      if (block == nullptr) continue;
      const auto* const slate_block = static_cast<const uint8_t*>(ReadPointer(block, 0x298));
      if (slate_block == nullptr) continue;
      difference = compare_field("text", block + 0x150, slate_block + 0x590, 16u) || difference;
      difference = compare_field("font size", block + 0x1D0, slate_block + 0x548, sizeof(float)) || difference;
      difference = compare_field("font object", block + 0x188, slate_block + 0x500, sizeof(void*)) || difference;
    }
    if (difference) ++state.letter_differences;
    TracyPlot("Letter differences", static_cast<int64_t>(state.letter_differences));
#endif
    for (const std::size_t offset : INNER_WIDGET_OFFSETS) {
      auto* const widget = static_cast<uint8_t*>(ReadPointer(entry.character, offset));
      if (widget == nullptr) continue;
      CallVirtual(widget, 0x2A8);
    }
    CallVirtual(entry.character, 0x2A8);
    CallVirtual(entry.character, 0x2C0);
    DropReference(entry.controller);
    ++reused;
  }

#ifdef FATE_EXTRA_TRACY
  const std::size_t kept = state.entries.size();
  const std::string text = std::format("kept {} reused {} rebuilt {}", kept, reused, rebuilt);
  ZoneText(text.data(), text.size());
  TracyPlot("Letters kept", static_cast<int64_t>(kept));
#endif
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;
  if (!last_text_only::Installed()) {
    static bool warned = false;
    if (!warned) {
      warned = true;
      renodx::utils::log::w(
          "fate-extra letter_reuse: last_text_only is not installed; Reuse Subtitle Letters stays off.");
    }
    return;
  }
  state.entries.reserve(MAX_ENTRIES);

  static bool scanned = false;
  if (state.reset_character == nullptr || state.take_character == nullptr) {
    if (scanned) return;
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: main module .text section is unavailable; Reuse Subtitle Letters unavailable.");
      return;
    }
    const uint8_t* const reset =
        pattern_scan::FindUniquePattern(text.begin, text.size, CHARACTER_RESET_PATTERN);
    if (reset == nullptr) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: character reset pattern not found; Reuse Subtitle Letters unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, reset, CHARACTER_RESET_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: character reset fields do not match; Reuse Subtitle Letters unavailable.");
      return;
    }
    const uint8_t* const take =
        pattern_scan::FindUniquePattern(text.begin, text.size, CHARACTER_TAKE_PATTERN);
    if (take == nullptr) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: character take pattern not found; Reuse Subtitle Letters unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, take, CHARACTER_TAKE_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: character take fields do not match; Reuse Subtitle Letters unavailable.");
      return;
    }
    const uint8_t* const letter_font =
        pattern_scan::FindUniquePattern(text.begin, text.size, LETTER_FONT_PATTERN);
    if (letter_font == nullptr) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: letter font pattern not found; Reuse Subtitle Letters unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, letter_font, LETTER_FONT_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: letter font fields do not match; Reuse Subtitle Letters unavailable.");
      return;
    }
    const uint8_t* const take_widget =
        pattern_scan::FindUniquePattern(text.begin, text.size, TAKE_WIDGET_PATTERN);
    if (take_widget == nullptr) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: take widget pattern not found; Reuse Subtitle Letters unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, take_widget, TAKE_WIDGET_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: take widget fields do not match; Reuse Subtitle Letters unavailable.");
      return;
    }
    const uint8_t* const reset_widget =
        pattern_scan::FindUniquePattern(text.begin, text.size, RESET_WIDGET_PATTERN);
    if (reset_widget == nullptr) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: reset widget pattern not found; Reuse Subtitle Letters unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, reset_widget, RESET_WIDGET_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra letter_reuse: reset widget fields do not match; Reuse Subtitle Letters unavailable.");
      return;
    }
    state.reset_character = reinterpret_cast<CharacterReset>(const_cast<uint8_t*>(reset));
    state.take_character = reinterpret_cast<CharacterTake>(const_cast<uint8_t*>(take));
  }

  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.reset_character, &HookCharacterReset),
        renodx::utils::detour::Function(&state.take_character, &HookCharacterTake),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.reset_character = nullptr;
    state.take_character = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra letter_reuse: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  if (state.installed) {
    try {
      std::vector<renodx::utils::detour::Function> hooks;
      if (state.reset_character != nullptr) {
        hooks.emplace_back(&state.reset_character, &HookCharacterReset);
      }
      if (state.take_character != nullptr) {
        hooks.emplace_back(&state.take_character, &HookCharacterTake);
      }
      if (!hooks.empty()) renodx::utils::detour::Uninstall(hooks);
    } catch (const std::exception& error) {
      renodx::utils::log::e("fate-extra letter_reuse: hook removal failed: ", error.what());
      return;
    }
    state.installed = false;
  }
  for (Entry& entry : state.entries) {
    if (ValidateEntry(entry) == nullptr) continue;
    if (entry.state != LetterState::POOLED) continue;
    if (!IsZero(entry.character + WEAK_POINTER_OFFSET, WEAK_POINTER_BYTES)) continue;
    std::memcpy(entry.character + WEAK_POINTER_OFFSET, entry.saved.data(), WEAK_POINTER_BYTES);
    entry.state = LetterState::RETURNING;
    entry.constructed = false;
  }
  // Keep the strong references and the entries: the game still owns these Slate widgets.
  state.device = nullptr;
}

}  // namespace fate_extra::letter_reuse
