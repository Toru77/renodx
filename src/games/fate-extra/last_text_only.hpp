#pragma once

#include <Windows.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#ifdef FATE_EXTRA_TRACY
#include <format>
#include "./tracy_zones.hpp"
#endif

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./letter_reuse.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./visible_characters.hpp"

namespace fate_extra::last_text_only {

using namespace std::string_view_literals;

struct FString {
  wchar_t* data = nullptr;
  int32_t num = 0;
  int32_t max = 0;
};

using GenerateTextCall = void(__fastcall*)(uint8_t* context, uint8_t* stack, void* result);
using GenerateTextBody = void(__fastcall*)(uint8_t* widget, const FString* text);
using SetLastLineNextIconVisibility = void(__fastcall*)(uint8_t* widget, uint8_t visible);
using SlateTick = void(__fastcall*)(void* app, uint8_t tick_type);
using ApplyConfig = void(__fastcall*)(uint8_t* widget, const void* config);
using ForceLayoutPrepass = void(__fastcall*)(void* widget);

struct PendingText {
  uint8_t* widget = nullptr;
  std::vector<wchar_t> text;
  bool kept = false;
  int8_t icon = -1;
  int32_t dropped = 0;
  int32_t index = 0;
  int32_t serial = 0;
  bool waited = false;
  bool paused = false;
#ifdef FATE_EXTRA_TRACY
  const char* phase = "before layout";
#endif
};

struct TextBoxFunction {
  uint8_t* slot = nullptr;
  void* original = nullptr;
#ifdef FATE_EXTRA_TRACY
  std::string name;
#endif
  bool is_icon = false;
};

struct State {
  GenerateTextCall generate_text_exec = nullptr;
  GenerateTextBody generate_text_body = nullptr;
  SetLastLineNextIconVisibility set_last_line_next_icon_visibility = nullptr;
  SlateTick slate_tick = nullptr;
  ApplyConfig apply_config = nullptr;
  ForceLayoutPrepass force_layout_prepass = nullptr;
  reshade::api::device* device = nullptr;
  const uint8_t* return_site = nullptr;
  const uint8_t* image_begin = nullptr;
  std::size_t image_size = 0u;
  std::array<TextBoxFunction, 64> text_box_functions = {};
  std::size_t text_box_function_count = 0u;
  bool text_box_installed = false;
  std::vector<PendingText> pending;
  uint64_t subtitles_window_name = 0u;
  bool installed = false;
  bool in_slate_tick = false;
  bool split_available = false;
  bool views_available = false;
#ifdef FATE_EXTRA_TRACY
  uint64_t lines_split = 0u;
  uint64_t lines_held_at_cut = 0u;
  uint64_t lines_not_split = 0u;
  uint64_t lines_gone = 0u;
  uint64_t split_errors = 0u;
  bool split_error_warned = false;
  uint8_t slate_tick_type = 0u;
#endif
};
inline State state;

inline bool Installed() {
  return state.installed && state.slate_tick != nullptr;
}

inline constexpr std::array<int, 63> GENERATE_TEXT_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x81, 0x94, 0x04, 0x00, 0x00,
    0x48, 0x8B, 0xF9, 0x89, 0x81, 0x04, 0x05, 0x00, 0x00, 0xC7, 0x81, 0x00, 0x05, 0x00, 0x00, 0x00,
    0x00, 0x80, 0x3F, 0xE8, -1, -1, -1, -1, 0x44, 0x8B, 0x87, 0x88, 0x04, 0x00, 0x00, 0x41,
    0xB1, 0x01, 0x41, 0xFF, 0xC8, 0x33, 0xD2, 0x48, 0x8B, 0xCF, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 122> GENERATE_TEXT_CALL_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x33, 0xFF, 0x48,
    0x8B, 0xDA, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x48, 0x8B, 0xF1, 0x48, 0x89, 0x7C, 0x24, 0x28, 0xE8, -1, -1, -1,
    -1, 0x48, 0x8B, 0xCB, 0x48, 0x39, 0x7B, 0x20, 0x74, 0x10, 0x48, 0x8B, 0x53, 0x18, 0x4C, 0x8D, 0x44, 0x24,
    0x20, 0xE8, -1, -1, -1, -1, 0xEB, 0x1C, 0x4C, 0x8B, 0x83, 0x80, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x54, 0x24,
    0x20, 0x49, 0x8B, 0x40, 0x20, 0x48, 0x89, 0x83, 0x80, 0x00, 0x00, 0x00, 0xE8, -1, -1, -1, -1, 0x48, 0x8B,
    0x43, 0x20, 0x48, 0x8D, 0x54, 0x24, 0x20, 0x48, 0x85, 0xC0, 0x48, 0x8B, 0xCE, 0x40, 0x0F, 0x95, 0xC7, 0x48,
    0x03, 0xF8, 0x48, 0x89, 0x7B, 0x20, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 28> STRUCT_SERIALIZE_PATTERN = {
    0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x56, 0x48, 0x8D, 0xAC, 0x24, 0x30, 0xFF, 0xFF, 0xFF, 0x48,
    0x81, 0xEC, 0xD0, 0x01, 0x00, 0x00, 0x48, 0x8B, 0xDA, 0x48, 0x8B, 0xF1,
};

inline constexpr std::array<int, 147> SLATE_TICK_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83,
    0xEC, 0x30, 0x48, 0x8B, 0xF9, 0x0F, 0x29, 0x74, 0x24, 0x20, 0x48, 0x8D, 0x0D, -1, -1, -1, -1, 0x0F, 0xB6,
    0xF2, 0xE8, -1, -1, -1, -1, 0x48, 0x8D, 0x9F, 0x80, 0x05, 0x00, 0x00, 0x48, 0x8B, 0xCB, 0xFF, 0x15, -1, -1,
    -1, -1, 0x8B, 0x2D, -1, -1, -1, -1, 0x48, 0x8D, 0x0D, -1, -1, -1, -1, 0x8B, 0xD5, 0xE8, -1, -1, -1, -1, 0xF2,
    0x0F, 0x10, 0x87, 0x68, 0x03, 0x00, 0x00, 0xF2, 0x0F, 0x5C, 0x87, 0x70, 0x03, 0x00, 0x00, 0x66, 0x0F, 0x5A,
    0xF0, 0x40, 0xF6, 0xC6, 0x02, 0x74, 0x0B, 0x0F, 0x28, 0xCE, 0x48, 0x8B, 0xCF, 0xE8, -1, -1, -1, -1, 0x40,
    0xF6, 0xC6, 0x01, 0x74, 0x08, 0x48, 0x8B, 0xCF, 0xE8, -1, -1, -1, -1, 0x40, 0xF6, 0xC6, 0x04, 0x74, 0x0B,
    0x0F, 0x28, 0xCE, 0x48, 0x8B, 0xCF, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 116> SET_LAST_LINE_NEXT_ICON_VISIBILITY_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x0F, 0xB6, 0xFA, 0x48, 0x8B,
    0x89, 0x70, 0x02, 0x00, 0x00, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x8B, 0x70, 0x02, 0x00, 0x00, 0x8D, 0x50,
    0xFF, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0xD8, 0x48, 0x85, 0xC0, 0x74, 0x36, 0xE8, -1, -1, -1, -1, 0x48, 0x8B,
    0x4B, 0x10, 0x48, 0x83, 0xC0, 0x30, 0x48, 0x63, 0x50, 0x08, 0x3B, 0x51, 0x38, 0x7F, 0x0A, 0x48, 0x8B, 0x49,
    0x30, 0x48, 0x39, 0x04, 0xD1, 0x74, 0x02, 0x33, 0xDB, 0x48, 0x8B, 0x8B, 0x68, 0x02, 0x00, 0x00, 0x40, 0x0F,
    0xB6, 0xD7, 0x48, 0x8B, 0x01, 0xFF, 0x90, 0x80, 0x02, 0x00, 0x00, 0x48, 0x8B, 0x5C, 0x24, 0x30, 0x48, 0x83,
    0xC4, 0x20, 0x5F, 0xC3,
};

inline constexpr std::array<int, 79> APPLY_CONFIG_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57,
    0x48, 0x83, 0xEC, 0x30, 0x0F, 0x10, 0x02, 0x48, 0x8B, 0x59, 0x28, 0x33, 0xF6, 0x48, 0x8B, 0xFA,
    0x48, 0x8B, 0xE9, 0x0F, 0x29, 0x44, 0x24, 0x20, 0x48, 0x85, 0xDB, 0x74, 0x24, 0xE8, -1, -1,
    -1, -1, 0x4C, 0x8B, 0x43, 0x10, 0x4C, 0x8D, 0x48, 0x30, 0x48, 0x63, 0x40, 0x38, 0x41, 0x3B,
    0x40, 0x38, 0x7F, 0x0D, 0x48, 0x8B, 0xC8, 0x49, 0x8B, 0x40, 0x30, 0x4C, 0x39, 0x0C, 0xC8,
};

inline constexpr std::array<int, 97> FORCE_LAYOUT_PREPASS_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8D, 0x54, 0x24, 0x20, 0xE8, -1, -1, -1, -1,
    0x48, 0x8B, 0x5C, 0x24, 0x20, 0x48, 0x85, 0xDB, 0x74, 0x15, 0x48, 0x8B, 0xCB, 0xE8, -1, -1,
    -1, -1, 0x48, 0x8B, 0xCB, 0xF3, 0x0F, 0x10, 0x48, 0x08, 0xE8, -1, -1, -1, -1, 0x48,
    0x8B, 0x5C, 0x24, 0x28, 0x48, 0x85, 0xDB, 0x74, 0x28, 0x83, 0x6B, 0x08, 0x01, 0x75, 0x22, 0x48,
    0x8B, 0x03, 0x48, 0x8B, 0xCB, 0xFF, 0x10, 0x83, 0x6B, 0x0C, 0x01, 0x75, 0x14, 0x48, 0x8B, 0x03,
    0xBA, 0x01, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xCB, 0x48, 0x83, 0xC4, 0x30, 0x5B, 0x48, 0xFF, 0x60,
    0x08,
};

inline constexpr std::array<int, 34> CURRENT_VIEW_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA, 0x48, 0x8D, 0x91, 0xF0, 0x1D, 0x00, 0x00, 0x48,
    0x8B, 0xCB, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0xC3, 0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3, 0xCC,
};

inline constexpr std::array<int, 34> LAST_VIEW_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA, 0x48, 0x8D, 0x91, 0xB0, 0x24, 0x00, 0x00, 0x48,
    0x8B, 0xCB, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0xC3, 0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3, 0xCC,
};

inline constexpr std::array<int, 72> TEXT_BOX_TICK_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x0F, 0x29, 0x74, 0x24, 0x30, 0x48, 0x8B, 0xD9, 0x0F, 0x29, 0x7C, 0x24,
    0x20, 0x0F, 0x28, 0xFA, 0xE8, -1, -1, -1, -1, 0x80, 0xBB, 0xEC, 0x04, 0x00, 0x00, 0x00, 0x75, 0x6A,
    0x80, 0xBB, 0xE1, 0x04, 0x00, 0x00, 0x00, 0x75, 0x61, 0xF3, 0x0F, 0x10, 0x8B, 0x04, 0x05, 0x00, 0x00, 0x0F,
    0x28, 0xC7, 0xF3, 0x0F, 0x58, 0x83, 0xE8, 0x04, 0x00, 0x00, 0xF3, 0x0F, 0x5E, 0x8B, 0x00, 0x05, 0x00, 0x00,
};

// UStruct: super struct, first child field and UField next field.
inline constexpr std::array<pattern_scan::ByteCheck, 3> STRUCT_SERIALIZE_CHECKS = {{
    {.offset = 0x5Fu, .bytes = "\x4C\x8B\x76\x40"sv},
    {.offset = 0x168u, .bytes = "\x48\x8B\x7E\x48"sv},
    {.offset = 0x1AFu, .bytes = "\x48\x8B\x7F\x28"sv},
}};

// URecTextMultiLine tick: typing done, auto advance, wait time and scroll position.
inline constexpr std::array<pattern_scan::ByteCheck, 4> TEXT_BOX_TICK_CHECKS = {{
    {.offset = 0x8Eu, .bytes = "\x80\xBB\xEC\x04\x00\x00\x01"sv},
    {.offset = 0x97u, .bytes = "\x80\xBB\x28\x04\x00\x00\x01"sv},
    {.offset = 0xA0u, .bytes = "\xF3\x0F\x10\x83\x08\x05\x00\x00"sv},
    {.offset = 0xD0u, .bytes = "\xF3\x0F\x10\xB3\x0C\x05\x00\x00"sv},
}};

// URecTextMultiLine row count.
inline constexpr std::array<pattern_scan::ByteCheck, 1> ROW_COUNT_CHECKS = {{
    {.offset = 0x316u, .bytes = "\x48\x63\xB7\x50\x04\x00\x00"sv},
}};

// FMinimalViewInfo position and rotation floats.
inline constexpr std::array<pattern_scan::ByteCheck, 4> VIEW_COPY_CHECKS = {{
    {.offset = 0xAu, .bytes = "\xF2\x0F\x10\x02"sv},
    {.offset = 0x18u, .bytes = "\x8B\x42\x08"sv},
    {.offset = 0x1Eu, .bytes = "\xF2\x0F\x10\x42\x0C"sv},
    {.offset = 0x28u, .bytes = "\x8B\x42\x14"sv},
}};

// APlayerCameraManager next view target.
inline constexpr std::array<pattern_scan::ByteCheck, 1> VIEW_TARGET_CHECKS = {{
    {.offset = 0xAu, .bytes = "\x48\x83\xB9\xE0\x16\x00\x00\x00"sv},
}};

// URecTextMultiLine stored text and count.
inline constexpr std::array<pattern_scan::ByteCheck, 2> APPLY_CONFIG_CHECKS = {{
    {.offset = 0xB0u, .bytes = "\x48\x8D\x95\x30\x05\x00\x00"sv},
    {.offset = 0xBEu, .bytes = "\x8B\x42\x08"sv},
}};

inline bool IsSubtitleWindow(uint8_t* widget) {
  if (state.subtitles_window_name == 0u) {
    state.subtitles_window_name = game_objects::MakeName(L"WBP_HXCutScene_SubtitlesWindow_C");
  }
  if (state.subtitles_window_name == 0u || widget == nullptr) return false;
  uint8_t* current = widget;
  for (int i = 0; i < 4 && current != nullptr; ++i) {
    const uint8_t* object_class = nullptr;
    std::memcpy(&object_class, current + 0x10, sizeof(object_class));
    if (object_class != nullptr) {
      uint64_t name = 0u;
      std::memcpy(&name, object_class + 0x18, sizeof(name));
      if (name == state.subtitles_window_name) return true;
    }
    uint8_t* outer = nullptr;
    std::memcpy(&outer, current + 0x20, sizeof(outer));
    current = outer;
  }
  return false;
}

#ifdef FATE_EXTRA_TRACY
inline void RecordSplitError(const PendingText& entry, const char* what) {
  ++state.split_errors;
  TracyPlot("Subtitle split errors", static_cast<int64_t>(state.split_errors));
  if (state.split_error_warned) return;
  state.split_error_warned = true;
  renodx::utils::log::w(
      "fate-extra last_text_only: subtitle split error for widget ",
      renodx::utils::log::AsPtr(entry.widget), ": ", what, ".");
}
#endif

inline PendingText* FindPending(uint8_t* widget) {
  for (std::size_t i = 0u; i < state.pending.size(); ++i) {
    PendingText& entry = state.pending[i];
    if (entry.widget != widget) continue;
    if (!game_objects::IsAlive(entry.widget, entry.index, entry.serial)) {
#ifdef FATE_EXTRA_TRACY
      ++state.lines_gone;
      TracyPlot("Subtitle lines gone", static_cast<int64_t>(state.lines_gone));
#endif
      state.pending.erase(state.pending.begin() + static_cast<std::ptrdiff_t>(i));
      return nullptr;
    }
    return &entry;
  }
  return nullptr;
}

inline void FlushEntry(PendingText entry) {
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Text build");
  if (TracyIsConnected) {
    const int text_chars = static_cast<int>(entry.text.size()) - 1;
    const int preview_chars = (text_chars < 40 ? text_chars : 40);
    std::array<char, 40 * 4> preview = {};
    int preview_size = 0;
    if (preview_chars > 0) {
      preview_size = WideCharToMultiByte(
          CP_UTF8, 0, entry.text.data(), preview_chars, preview.data(),
          static_cast<int>(preview.size()), nullptr, nullptr);
    }
    for (int i = 0; i < preview_size; ++i) {
      if (preview[i] == '\r' || preview[i] == '\n') {
        preview[i] = ' ';
      }
    }
    const std::string text = std::format(
        "{} dropped {} chars {} text={}", entry.phase, entry.dropped, entry.text.size(),
        std::string(preview.data(), static_cast<std::size_t>(preview_size)));
    ZoneText(text.data(), text.size());
  }
#endif
  if (!game_objects::IsAlive(entry.widget, entry.index, entry.serial)) {
#ifdef FATE_EXTRA_TRACY
    ++state.lines_gone;
    TracyPlot("Subtitle lines gone", static_cast<int64_t>(state.lines_gone));
#endif
    return;
  }
#ifdef FATE_EXTRA_TRACY
  const bool built_before_layout = std::strcmp(entry.phase, "before layout") == 0;
  if (built_before_layout) {
    if (IsSubtitleWindow(entry.widget)) {
      ++state.lines_not_split;
      TracyPlot("Subtitle lines not split", static_cast<int64_t>(state.lines_not_split));
      int32_t rows = 0;
      uint8_t typing = 0u;
      uint8_t advance = 0u;
      float wait = 0.f;
      std::memcpy(&rows, entry.widget + 0x450, sizeof(rows));
      std::memcpy(&typing, entry.widget + 0x4EC, sizeof(typing));
      std::memcpy(&advance, entry.widget + 0x428, sizeof(advance));
      std::memcpy(&wait, entry.widget + 0x508, sizeof(wait));
      const std::string message = std::format(
          "Subtitle line not split | rows {} | typing {} | advance {} | wait {:.3f} | input tick {}",
          rows, static_cast<int>(typing), static_cast<int>(advance), wait,
          (state.slate_tick_type & 2u) != 0u ? 1 : 0);
      TracyMessage(message.data(), message.size());
    }
  } else {
    ++state.lines_split;
    TracyPlot("Subtitle lines split", static_cast<int64_t>(state.lines_split));
  }
#endif
  if (entry.kept) game_objects::Release(entry.widget);
  if (entry.paused) {
    entry.widget[0x4E1] = 0u;
    entry.paused = false;
  }
  FString fstring = {};
  fstring.data = entry.text.data();
  fstring.num = static_cast<int32_t>(entry.text.size());
  fstring.max = fstring.num;
  state.generate_text_body(entry.widget, &fstring);
  letter_reuse::Settle();
  if (entry.icon >= 0) {
    state.set_last_line_next_icon_visibility(entry.widget, static_cast<uint8_t>(entry.icon));
  }
#ifdef FATE_EXTRA_TRACY
  if (game_objects::IsAlive(entry.widget, entry.index, entry.serial) && !built_before_layout) {
    FString stored = {};
    std::memcpy(&stored, entry.widget + 0x530, sizeof(stored));
    const bool same_text = stored.data != nullptr && stored.num == fstring.num
                           && std::memcmp(stored.data, entry.text.data(),
                                          entry.text.size() * sizeof(wchar_t)) == 0;
    if (!same_text) {
      RecordSplitError(entry, "stored text differs from the pending text");
    }
    bool has_visible = false;
    for (wchar_t character : entry.text) {
      if (character != L'\0' && character != L' ' && character != L'\t'
          && character != L'\r' && character != L'\n') {
        has_visible = true;
        break;
      }
    }
    int32_t rows = 0;
    std::memcpy(&rows, entry.widget + 0x450, sizeof(rows));
    if (has_visible && rows == 0) {
      RecordSplitError(entry, "row count is 0 after the build");
    }
  }
#endif
}

inline void FlushWidget(uint8_t* widget) {
  for (std::size_t i = 0u; i < state.pending.size(); ++i) {
    if (state.pending[i].widget != widget) continue;
    PendingText entry = std::move(state.pending[i]);
    state.pending.erase(state.pending.begin() + static_cast<std::ptrdiff_t>(i));
    FlushEntry(std::move(entry));
    return;
  }
}

inline void FlushAll() {
  std::vector<PendingText> entries;
  entries.swap(state.pending);
  for (PendingText& entry : entries) {
    FlushEntry(std::move(entry));
  }
}

inline void AddPending(uint8_t* widget, std::vector<wchar_t> text) {
  int32_t index = 0;
  int32_t serial = 0;
  if (widget != nullptr) {
    std::memcpy(&index, widget + 0x0C, sizeof(index));
    if (uint8_t* const item = game_objects::GetItemByIndex(index); item != nullptr) {
      std::memcpy(&serial, item + 0x10, sizeof(serial));
    }
  }
  state.pending.push_back(PendingText{
      .widget = widget,
      .text = std::move(text),
      .kept = game_objects::Keep(widget),
      .icon = -1,
      .dropped = 0,
      .index = index,
      .serial = serial,
  });
}

inline bool CanHold(const PendingText& entry) {
  if (options::split_subtitle_work == 0.f || !state.split_available
      || !game_objects::IsAlive(entry.widget, entry.index, entry.serial)) {
    return false;
  }
  int32_t rows = 0;
  std::memcpy(&rows, entry.widget + 0x450, sizeof(rows));
  if (rows != 0) return false;
  uint8_t typing = 0u;
  uint8_t auto_advance = 0u;
  float threshold = 0.f;
  std::memcpy(&typing, entry.widget + 0x4EC, sizeof(typing));
  std::memcpy(&auto_advance, entry.widget + 0x428, sizeof(auto_advance));
  std::memcpy(&threshold, entry.widget + 0x508, sizeof(threshold));
  if (typing == 1u && auto_advance == 1u && threshold > 0.f) return false;
  return IsSubtitleWindow(entry.widget);
}

inline bool IsCameraCut(uint8_t* widget) {
  if (!state.views_available || visible_characters::state.camera_manager == nullptr) {
    return false;
  }
  uint8_t* const manager = visible_characters::state.camera_manager(widget, 0);
  if (manager == nullptr) return false;
  uint8_t* blend_target = nullptr;
  std::memcpy(&blend_target, manager + 0x16E0, sizeof(blend_target));
  if (blend_target != nullptr) return false;
  float current[6] = {};
  float last[6] = {};
  std::memcpy(current, manager + 0x1DF0, sizeof(current));
  std::memcpy(last, manager + 0x24B0, sizeof(last));
  for (float value : current) {
    if (!std::isfinite(value)) return false;
  }
  for (float value : last) {
    if (!std::isfinite(value)) return false;
  }
  const float dx = current[0] - last[0];
  const float dy = current[1] - last[1];
  const float dz = current[2] - last[2];
  if (dx * dx + dy * dy + dz * dz > 200.f * 200.f) return true;
  for (int i = 3; i < 6; ++i) {
    if (std::fabs(std::remainder(current[i] - last[i], 360.f)) > 20.f) return true;
  }
  return false;
}

inline void CallTextBoxFunction(std::size_t index, uint8_t* context, uint8_t* stack, void* result) {
  const auto original = reinterpret_cast<GenerateTextCall>(state.text_box_functions[index].original);
  if (!game_objects::IsGameThread()) {
    original(context, stack, result);
    return;
  }
  if (!state.text_box_functions[index].is_icon) {
    FlushWidget(context);
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    ZoneScopedN("Text box call");
    const void* caller = nullptr;
    if (stack != nullptr) {
      std::memcpy(&caller, stack + 0x10, sizeof(caller));
    }
    const std::string zone_text = std::format(
        "{} widget={:x} caller={}", state.text_box_functions[index].name,
        reinterpret_cast<uintptr_t>(context), game_objects::ObjectName(caller));
    ZoneText(zone_text.data(), zone_text.size());
    original(context, stack, result);
    return;
  }
#endif
  original(context, stack, result);
}

template <std::size_t Index>
inline void __fastcall TextBoxCall(uint8_t* context, uint8_t* stack, void* result) {
  CallTextBoxFunction(Index, context, stack, result);
}

template <std::size_t... Index>
inline constexpr std::array<GenerateTextCall, sizeof...(Index)> MakeTextBoxCalls(
    std::index_sequence<Index...>) {
  return {&TextBoxCall<Index>...};
}
inline constexpr auto TEXT_BOX_CALLS = MakeTextBoxCalls(std::make_index_sequence<64>{});

inline void InstallFuncSlots(uint8_t* context) {
  if (state.text_box_installed) return;
  state.text_box_installed = true;

  const uint8_t* generate_text_function = nullptr;
  const uint8_t* owner_class = nullptr;
  const uint8_t* search_class = nullptr;
  if (context != nullptr && game_objects::IsUsable(context)) {
    std::memcpy(&search_class, context + 0x10, sizeof(search_class));
  }
  while (search_class != nullptr && game_objects::IsUsable(search_class)) {
    const uint8_t* child = nullptr;
    std::memcpy(&child, search_class + 0x48, sizeof(child));
    while (child != nullptr && game_objects::IsUsable(child)) {
      if (game_objects::NameText(child + 0x18) == "GenerateText") {
        generate_text_function = child;
        owner_class = search_class;
        break;
      }
      const uint8_t* next = nullptr;
      std::memcpy(&next, child + 0x28, sizeof(next));
      child = next;
    }
    if (generate_text_function != nullptr) break;
    if (child != nullptr) break;
    const uint8_t* super = nullptr;
    std::memcpy(&super, search_class + 0x40, sizeof(super));
    search_class = super;
  }

  std::size_t func_offset = 0u;
  if (generate_text_function != nullptr && owner_class != nullptr && state.generate_text_exec != nullptr) {
    for (std::size_t offset = 0xB0u; offset < 0x100u; offset += 8u) {
      void* value = nullptr;
      std::memcpy(&value, generate_text_function + offset, sizeof(value));
      if (value == reinterpret_cast<void*>(state.generate_text_exec)) {
        func_offset = offset;
        break;
      }
    }
  }
  const uint8_t* function_class = nullptr;
  if (func_offset != 0u) {
    std::memcpy(&function_class, generate_text_function + 0x10, sizeof(function_class));
    if (function_class == nullptr || !game_objects::IsUsable(function_class)) {
      func_offset = 0u;
    }
  }
  if (func_offset == 0u || state.image_begin == nullptr || state.image_size == 0u) {
    renodx::utils::log::e(
        "fate-extra last_text_only: text box GenerateText function or Func slot was not found; text box functions are not flushed by slot calls.");
    return;
  }
  const uintptr_t image_begin = reinterpret_cast<uintptr_t>(state.image_begin);
  const uintptr_t image_end = image_begin + state.image_size;
  const uint8_t* child = nullptr;
  std::memcpy(&child, owner_class + 0x48, sizeof(child));
  while (child != nullptr && game_objects::IsUsable(child)) {
    const uint8_t* next = nullptr;
    std::memcpy(&next, child + 0x28, sizeof(next));
    if (child != generate_text_function) {
      const uint8_t* child_class = nullptr;
      std::memcpy(&child_class, child + 0x10, sizeof(child_class));
      if (child_class == nullptr || !game_objects::IsUsable(child_class)) break;
      if (child_class == function_class) {
        void* original = nullptr;
        std::memcpy(&original, child + func_offset, sizeof(original));
        const uintptr_t address = reinterpret_cast<uintptr_t>(original);
        if (address >= image_begin && address < image_end) {
          if (state.text_box_function_count >= state.text_box_functions.size()) {
            renodx::utils::log::e(
                "fate-extra last_text_only: text box has more than 64 functions; remaining text box functions are not flushed by slot calls.");
            break;
          }
          TextBoxFunction& entry = state.text_box_functions[state.text_box_function_count];
          entry.slot = const_cast<uint8_t*>(child) + func_offset;
          entry.original = original;
          const std::string name = game_objects::NameText(child + 0x18);
          entry.is_icon = name == "SetLastLineNextIconVisibility";
#ifdef FATE_EXTRA_TRACY
          entry.name = name;
#endif
          void* const trampoline =
              reinterpret_cast<void*>(TEXT_BOX_CALLS[state.text_box_function_count]);
          std::memcpy(entry.slot, &trampoline, sizeof(trampoline));
          ++state.text_box_function_count;
        }
      }
    }
    child = next;
  }
}

inline void __fastcall HookGenerateTextBody(uint8_t* widget, const FString* text) {
  if (!game_objects::IsGameThread()) {
    state.generate_text_body(widget, text);
    return;
  }
  if (options::build_only_last_text != 0.f
      && !state.in_slate_tick
      && reinterpret_cast<const uint8_t*>(_ReturnAddress()) == state.return_site
      && text != nullptr && text->data != nullptr && text->num > 0 && text->num <= 65536
      && text->data[text->num - 1] == L'\0') {
    InstallFuncSlots(widget);
    std::vector<wchar_t> copy(text->data, text->data + text->num);
    if (PendingText* entry = FindPending(widget); entry != nullptr) {
      entry->text = std::move(copy);
      entry->icon = -1;
      ++entry->dropped;
    } else {
      AddPending(widget, std::move(copy));
    }
    return;
  }
  FlushWidget(widget);
  state.generate_text_body(widget, text);
  letter_reuse::Settle();
}

inline void __fastcall HookSetLastLineNextIconVisibility(uint8_t* widget, uint8_t visible) {
  if (game_objects::IsGameThread()) {
    if (PendingText* entry = FindPending(widget); entry != nullptr) {
      entry->icon = static_cast<int8_t>(visible);
      return;
    }
  }
  state.set_last_line_next_icon_visibility(widget, visible);
}

inline void __fastcall HookApplyConfig(uint8_t* widget, const void* config) {
  if (!game_objects::IsGameThread()) {
    state.apply_config(widget, config);
    return;
  }
  FString stored = {};
  if (widget != nullptr) {
    std::memcpy(&stored, widget + 0x530, sizeof(stored));
  }
  if (options::build_only_last_text == 0.f || state.in_slate_tick
      || stored.data == nullptr || stored.num < 2 || stored.num > 65536
      || stored.data[stored.num - 1] != L'\0') {
    FlushWidget(widget);
    state.apply_config(widget, config);
    letter_reuse::Settle();
    return;
  }
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Text rebuild deferred");
  if (TracyIsConnected) {
    const std::string zone_text = std::format("chars {}", stored.num);
    ZoneText(zone_text.data(), zone_text.size());
  }
#endif
  InstallFuncSlots(widget);
  if (PendingText* entry = FindPending(widget); entry != nullptr) {
    entry->icon = -1;
  } else {
    AddPending(widget, std::vector<wchar_t>(stored.data, stored.data + stored.num));
  }
  std::memset(widget + 0x538, 0, sizeof(int32_t));
  {
    struct RestoreNumGuard {
      uint8_t* widget = nullptr;
      int32_t num = 0;
      ~RestoreNumGuard() {
        std::memcpy(widget + 0x538, &num, sizeof(num));
      }
    } restore{.widget = widget, .num = stored.num};
    state.apply_config(widget, config);
  }
  letter_reuse::Settle();
}

inline void __fastcall HookForceLayoutPrepass(void* widget) {
  if (game_objects::IsGameThread() && !state.pending.empty()) {
    FlushAll();
  }
  state.force_layout_prepass(widget);
}

inline void __fastcall HookSlateTick(void* app, uint8_t tick_type) {
  if (!game_objects::IsGameThread()) {
    state.slate_tick(app, tick_type);
    return;
  }
  const bool layout_tick = (tick_type & 4u) != 0u;
  const bool nested = state.in_slate_tick;
#ifdef FATE_EXTRA_TRACY
  state.slate_tick_type = tick_type;
#endif
  std::vector<PendingText> entries;
  entries.swap(state.pending);
  for (PendingText& entry : entries) {
    // The input tick runs between the game tick and the layout tick, so a line has to survive both.
    if (!nested && (CanHold(entry) || (!layout_tick && entry.waited))) {
      state.pending.push_back(std::move(entry));
    } else {
#ifdef FATE_EXTRA_TRACY
      entry.phase = "before layout";
#endif
      FlushEntry(std::move(entry));
    }
  }
  if (layout_tick) {
    for (PendingText& entry : state.pending) {
      // The game would type into the empty box and report the end of the text.
      uint8_t& paused = entry.widget[0x4E1];
      if (paused == 0u) {
        paused = 1u;
        entry.paused = true;
      }
      std::memset(entry.widget + 0x50C, 0, sizeof(float));
    }
  }
  letter_reuse::Settle();
  {
    struct SlateTickGuard {
      bool previous = false;
#ifdef FATE_EXTRA_TRACY
      uint8_t previous_tick_type = 0u;
#endif
      ~SlateTickGuard() {
        state.in_slate_tick = previous;
#ifdef FATE_EXTRA_TRACY
        state.slate_tick_type = previous_tick_type;
#endif
      }
    };
#ifdef FATE_EXTRA_TRACY
    const SlateTickGuard guard{.previous = state.in_slate_tick, .previous_tick_type = state.slate_tick_type};
#else
    const SlateTickGuard guard{.previous = state.in_slate_tick};
#endif
    state.in_slate_tick = true;
    state.slate_tick(app, tick_type);
  }
  if (!layout_tick || nested) return;
#ifdef FATE_EXTRA_TRACY
  for (PendingText& entry : state.pending) {
    if (!game_objects::IsAlive(entry.widget, entry.index, entry.serial)) continue;
    int32_t rows = 0;
    std::memcpy(&rows, entry.widget + 0x450, sizeof(rows));
    if (rows != 0) {
      RecordSplitError(entry, "row count is not 0 after the layout tick while pending");
    }
  }
#endif
  entries.clear();
  entries.swap(state.pending);
  for (PendingText& entry : entries) {
    if (!entry.waited && game_objects::IsAlive(entry.widget, entry.index, entry.serial)
        && IsCameraCut(entry.widget)) {
      if (entry.paused) {
        entry.widget[0x4E1] = 0u;
      }
      entry.paused = false;
      // A rooted widget would stop the game from unloading the map before the next tick.
      if (entry.kept) game_objects::Release(entry.widget);
      entry.kept = false;
      entry.waited = true;
      state.pending.push_back(std::move(entry));
#ifdef FATE_EXTRA_TRACY
      ++state.lines_held_at_cut;
      TracyPlot("Subtitle lines held at cut", static_cast<int64_t>(state.lines_held_at_cut));
#endif
    } else {
#ifdef FATE_EXTRA_TRACY
      entry.phase = entry.waited ? "after cut" : "after layout";
#endif
      FlushEntry(std::move(entry));
    }
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    if (!game_objects::Initialize()) {
      renodx::utils::log::e(
          "fate-extra last_text_only: game objects unavailable; Build Only Last Text unavailable.");
      return;
    }
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::e(
          "fate-extra last_text_only: main module .text section is unavailable; Build Only Last Text unavailable.");
      return;
    }
    const HMODULE module = GetModuleHandleW(nullptr);
    if (module == nullptr) {
      renodx::utils::log::e(
          "fate-extra last_text_only: main module is unavailable; Build Only Last Text unavailable.");
      return;
    }
    const auto* const module_base = reinterpret_cast<const uint8_t*>(module);
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
      renodx::utils::log::e(
          "fate-extra last_text_only: main module headers are invalid; Build Only Last Text unavailable.");
      return;
    }
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
      renodx::utils::log::e(
          "fate-extra last_text_only: main module headers are invalid; Build Only Last Text unavailable.");
      return;
    }
    const uint8_t* const generate_text_body =
        pattern_scan::FindUniquePattern(text.begin, text.size, GENERATE_TEXT_PATTERN);
    if (generate_text_body == nullptr) {
      renodx::utils::log::e(
          "fate-extra last_text_only: GenerateText body pattern not found; Build Only Last Text unavailable.");
      return;
    }
    const uint8_t* const generate_text_call = pattern_scan::FindUniquePattern(
        text.begin, text.size, GENERATE_TEXT_CALL_PATTERN, [&](const uint8_t* match) {
          return pattern_scan::ResolveCall(text, match + 0x75) == generate_text_body;
        });
    if (generate_text_call == nullptr) {
      renodx::utils::log::e(
          "fate-extra last_text_only: GenerateText exec thunk pattern not found; Build Only Last Text unavailable.");
      return;
    }
    const uint8_t* const struct_serialize =
        pattern_scan::FindUniquePattern(text.begin, text.size, STRUCT_SERIALIZE_PATTERN);
    if (struct_serialize == nullptr) {
      renodx::utils::log::e(
          "fate-extra last_text_only: UStruct serialize pattern not found; Build Only Last Text unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, struct_serialize, STRUCT_SERIALIZE_CHECKS)) {
      renodx::utils::log::e(
          "fate-extra last_text_only: UStruct fields do not match; Build Only Last Text unavailable.");
      return;
    }
    const uint8_t* const slate_tick =
        pattern_scan::FindUniquePattern(text.begin, text.size, SLATE_TICK_PATTERN);
    if (slate_tick == nullptr) {
      renodx::utils::log::e(
          "fate-extra last_text_only: FSlateApplication tick pattern not found; Build Only Last Text unavailable.");
      return;
    }
    const uint8_t* const set_icon =
        pattern_scan::FindUniquePattern(
            text.begin, text.size, SET_LAST_LINE_NEXT_ICON_VISIBILITY_PATTERN);
    if (set_icon == nullptr) {
      renodx::utils::log::e(
          "fate-extra last_text_only: icon visibility pattern not found; Build Only Last Text unavailable.");
      return;
    }
    const uint8_t* const body_create = pattern_scan::ResolveCall(text, generate_text_body + 0x3A);
    const uint8_t* const text_box_tick =
        pattern_scan::FindUniquePattern(text.begin, text.size, TEXT_BOX_TICK_PATTERN);
    if (text_box_tick == nullptr) {
      state.split_available = false;
      renodx::utils::log::w(
          "fate-extra last_text_only: text box tick pattern not found; "
          "Split Subtitle Work will not split lines.");
    } else if (!pattern_scan::MatchesAll(text, text_box_tick, TEXT_BOX_TICK_CHECKS)
               || body_create == nullptr
               || !pattern_scan::MatchesAll(text, body_create, ROW_COUNT_CHECKS)) {
      state.split_available = false;
      renodx::utils::log::w(
          "fate-extra last_text_only: text box tick or row fields do not match; "
          "Split Subtitle Work will not split lines.");
    } else {
      state.split_available = true;
    }
    const uint8_t* const current_view =
        pattern_scan::FindUniquePattern(text.begin, text.size, CURRENT_VIEW_PATTERN);
    const uint8_t* const last_view =
        pattern_scan::FindUniquePattern(text.begin, text.size, LAST_VIEW_PATTERN);
    if (current_view == nullptr || last_view == nullptr) {
      state.views_available = false;
      renodx::utils::log::w(
          "fate-extra last_text_only: camera view patterns not found; "
          "subtitle lines will not wait for camera cuts.");
    } else {
      const uint8_t* const cutscene_tick = pattern_scan::FindUniquePattern(
          text.begin, text.size, visible_characters::CUTSCENE_TICK_PATTERN);
      const uint8_t* const view_target =
          cutscene_tick != nullptr ? pattern_scan::ResolveCall(text, cutscene_tick + 0x8D) : nullptr;
      const uint8_t* const view_copy = pattern_scan::ResolveCall(text, current_view + 0x13);
      state.views_available =
          view_target != nullptr && pattern_scan::MatchesAll(text, view_target, VIEW_TARGET_CHECKS)
          && view_copy != nullptr && pattern_scan::MatchesAll(text, view_copy, VIEW_COPY_CHECKS)
          && pattern_scan::ResolveCall(text, last_view + 0x13) == view_copy;
      if (!state.views_available) {
        renodx::utils::log::w(
            "fate-extra last_text_only: camera view fields do not match; "
            "subtitle lines will not wait for camera cuts.");
      }
    }
    state.generate_text_exec =
        reinterpret_cast<GenerateTextCall>(const_cast<uint8_t*>(generate_text_call));
    state.generate_text_body =
        reinterpret_cast<GenerateTextBody>(const_cast<uint8_t*>(generate_text_body));
    state.set_last_line_next_icon_visibility = reinterpret_cast<SetLastLineNextIconVisibility>(
        const_cast<uint8_t*>(set_icon));
    state.slate_tick = reinterpret_cast<SlateTick>(const_cast<uint8_t*>(slate_tick));
    state.return_site = generate_text_call + 0x7A;
    state.image_begin = module_base;
    state.image_size = nt->OptionalHeader.SizeOfImage;
    const uint8_t* const apply_config =
        pattern_scan::FindUniquePattern(text.begin, text.size, APPLY_CONFIG_PATTERN);
    const uint8_t* const force_layout_prepass =
        pattern_scan::FindUniquePattern(text.begin, text.size, FORCE_LAYOUT_PREPASS_PATTERN);
    bool rebuild_deferral_available = apply_config != nullptr && force_layout_prepass != nullptr;
    if (rebuild_deferral_available) {
      const uint8_t* const body_parse = pattern_scan::ResolveCall(text, generate_text_body + 0x23);
      const uint8_t* const config_parse = pattern_scan::ResolveCall(text, apply_config + 0xE4);
      const uint8_t* const config_create = pattern_scan::ResolveCall(text, apply_config + 0xFB);
      if (!pattern_scan::MatchesAll(text, apply_config, APPLY_CONFIG_CHECKS)
          || body_parse == nullptr || body_create == nullptr || config_parse == nullptr
          || config_create == nullptr || body_parse != config_parse || body_create != config_create) {
        rebuild_deferral_available = false;
      }
    }
    if (rebuild_deferral_available) {
      state.apply_config = reinterpret_cast<ApplyConfig>(const_cast<uint8_t*>(apply_config));
      state.force_layout_prepass =
          reinterpret_cast<ForceLayoutPrepass>(const_cast<uint8_t*>(force_layout_prepass));
    } else {
      renodx::utils::log::e(
          "fate-extra last_text_only: ApplyConfig fields or calls do not match; "
          "text rebuild deferral hooks are not installed.");
    }
  }

  if (state.generate_text_body == nullptr || state.set_last_line_next_icon_visibility == nullptr
      || state.slate_tick == nullptr) {
    return;
  }
  state.device = device;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    hooks.emplace_back(&state.generate_text_body, &HookGenerateTextBody);
    hooks.emplace_back(
        &state.set_last_line_next_icon_visibility, &HookSetLastLineNextIconVisibility);
    hooks.emplace_back(&state.slate_tick, &HookSlateTick);
    if (state.apply_config != nullptr && state.force_layout_prepass != nullptr) {
      hooks.emplace_back(&state.apply_config, &HookApplyConfig);
      hooks.emplace_back(&state.force_layout_prepass, &HookForceLayoutPrepass);
    }
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.generate_text_body = nullptr;
    state.set_last_line_next_icon_visibility = nullptr;
    state.slate_tick = nullptr;
    state.apply_config = nullptr;
    state.force_layout_prepass = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra last_text_only: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  for (PendingText& entry : state.pending) {
    if (!game_objects::IsAlive(entry.widget, entry.index, entry.serial)) continue;
    if (entry.paused) {
      entry.widget[0x4E1] = 0u;
      entry.paused = false;
    }
    if (entry.kept) game_objects::Release(entry.widget);
  }
  state.pending.clear();
  try {
    if (state.generate_text_body != nullptr) {
      std::vector<renodx::utils::detour::Function> hooks;
      hooks.emplace_back(&state.generate_text_body, &HookGenerateTextBody);
      hooks.emplace_back(
          &state.set_last_line_next_icon_visibility, &HookSetLastLineNextIconVisibility);
      hooks.emplace_back(&state.slate_tick, &HookSlateTick);
      if (state.apply_config != nullptr && state.force_layout_prepass != nullptr) {
        hooks.emplace_back(&state.apply_config, &HookApplyConfig);
        hooks.emplace_back(&state.force_layout_prepass, &HookForceLayoutPrepass);
      }
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra last_text_only: hook removal failed: ", error.what());
    return;
  }
  for (std::size_t i = 0u; i < state.text_box_function_count; ++i) {
    TextBoxFunction& entry = state.text_box_functions[i];
    if (entry.slot == nullptr) continue;
    void* current = nullptr;
    std::memcpy(&current, entry.slot, sizeof(current));
    if (current == reinterpret_cast<void*>(TEXT_BOX_CALLS[i])) {
      std::memcpy(entry.slot, &entry.original, sizeof(entry.original));
    }
  }
  for (TextBoxFunction& entry : state.text_box_functions) {
    entry = {};
  }
  state.text_box_function_count = 0u;
  state.text_box_installed = false;
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::last_text_only
