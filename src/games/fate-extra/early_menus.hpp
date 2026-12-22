#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "../../utils/path.hpp"
#include "./game_objects.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::early_menus {

using namespace std::string_view_literals;

struct alignas(16) PlayerContext {
  uint8_t data[16] = {};
};

using CreateMenu = uint8_t*(__fastcall*)(
    void* outer, uint8_t* class_object, uint64_t name, void* local_player, void* controller);
using GetUserWidgetClass = uint8_t*(__fastcall*)();
using SetPlayer = void(__fastcall*)(uint8_t* widget, const PlayerContext* context);
using MakePlayer = PlayerContext*(__fastcall*)(
    PlayerContext* out, void* controller, void* local_player);
using IsPlayerValid = bool(__fastcall*)(const PlayerContext* context);
struct ForEachChildCallback {
  void(__fastcall* visit)(void* context, void** widget) = nullptr;
  void* context = nullptr;
};
using ForEachChild = void(__fastcall*)(void* root_widget, const ForEachChildCallback* callback);
using Rename = bool(__fastcall*)(void* object, const wchar_t* name, void* outer, uint32_t flags);

inline constexpr uint32_t OBJECT_CLASS_OFFSET = 0x10;
inline constexpr uint32_t OBJECT_OUTER_OFFSET = 0x20;
inline constexpr uint32_t CLASS_VTABLE_OFFSET = 0x30;
inline constexpr uint32_t CLASS_DEPTH_OFFSET = 0x38;
inline constexpr uint32_t WIDGET_TREE_OFFSET = 0x1D8;
inline constexpr uint32_t WIDGET_TREE_ROOT_OFFSET = 0x28;
inline constexpr uint32_t PLAYER_CONTEXT_OFFSET = 0x248;
inline constexpr uint32_t INITIALIZE_SLOT_OFFSET = 0x2D0;
inline constexpr uint32_t FIRST_EVENT_SLOT_OFFSET = 0x310;
inline constexpr uint32_t MAX_TARGET_PER_CLASS = 32u;
inline constexpr uint32_t MAX_TOTAL_TARGET = 160u;
inline constexpr uint32_t ABSENT_RETRY_TICKS = 30u;
inline constexpr double START_DELAY_SECONDS = 5.0;
inline constexpr double MAX_TICK_MS = 18.0;
inline constexpr double MIN_CLASS_AVERAGE_US = 100.0;
inline constexpr double MAX_CLASS_AVERAGE_US = 5000.0;
inline constexpr double MIN_TICK_SAVING_US = 1000.0;
inline constexpr double AVERAGE_WEIGHT = 0.125;
inline constexpr uint32_t RENAME_OUTER_FLAGS = 0x35u;

struct StoredWidget {
  uint8_t* widget = nullptr;
  bool kept = false;
  std::wstring class_path;
};

struct ClassEntry {
  double average_us = 0.0;
  uint32_t creations_this_tick = 0u;
  uint32_t wanted_count = 0u;
  uint32_t target = 0u;
  uint32_t stored_count = 0u;
  uint32_t absent_ticks = 0u;
  bool plain_checked = false;
  bool unpoolable = false;
};

struct State {
  CreateMenu create_menu = nullptr;
  uint8_t* initialize = nullptr;
  GetUserWidgetClass get_user_widget_class = nullptr;
  SetPlayer set_player = nullptr;
  MakePlayer make_player = nullptr;
  IsPlayerValid is_player_valid = nullptr;
  ForEachChild for_each_child = nullptr;
  Rename rename = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool started = false;
  bool write_warned = false;
  std::chrono::steady_clock::time_point start_time = {};
  std::vector<std::wstring> class_order;
  std::unordered_map<std::wstring, ClassEntry> classes;
  std::vector<StoredWidget> stored;
  size_t next_class = 0u;
};
inline State state;

// Game thread only.
inline thread_local uint32_t call_depth = 0u;

inline constexpr std::array<int, 20> CREATE_MENU_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41, 0x56,
    0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0x70, 0xFF, 0xFF, 0xFF,
};

inline constexpr std::array<int, 22> INITIALIZE_PATTERN = {
    0x40, 0x56, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x48, 0x8B,
    0xF1, 0x0F, 0xB6, 0x89, 0xE4, 0x01, 0x00, 0x00, 0xF6, 0xC1, 0x20,
};

inline constexpr std::array<int, 22> USER_WIDGET_CLASS_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x41,
    0x56, 0x48, 0x83, 0xEC, 0x30, 0x49, 0x8B, 0xD8, 0x48, 0x8B, 0xFA,
};

inline constexpr std::array<int, 23> SET_PLAYER_PATTERN = {
    0x40, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x0F, 0x10, 0x02, 0x48, 0x8B, 0xB9,
    0xD8, 0x01, 0x00, 0x00, 0x0F, 0x11, 0x81, 0x48, 0x02, 0x00, 0x00,
};

inline constexpr std::array<int, 22> MAKE_PLAYER_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48,
    0x8B, 0xDA, 0xC7, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0x48, 0x8B, 0xF9,
};

inline constexpr std::array<int, 26> IS_PLAYER_VALID_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9,
    0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0xF8, 0x48, 0x85, 0xC0, 0x74, 0x4D,
};

inline constexpr std::array<int, 23> FOR_EACH_CHILD_PATTERN = {
    0x48, 0x85, 0xC9, 0x0F, 0x84, 0x96, 0x01, 0x00, 0x00, 0x48, 0x8B, 0xC4,
    0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x58, 0x48, 0x89, 0x58, 0x10,
};

using game_objects::RENAME_PATTERN;

// UUserWidget::SetPlayerContext: root widget, class and class base list.
inline constexpr std::array<pattern_scan::ByteCheck, 5> SET_PLAYER_CHECKS = {{
    {.offset = 0x26u, .bytes = "\x48\x8B\x5F\x28"sv},
    {.offset = 0x34u, .bytes = "\x48\x8B\x4B\x10"sv},
    {.offset = 0x38u, .bytes = "\x4C\x8D\x40\x30"sv},
    {.offset = 0x40u, .bytes = "\x3B\x41\x38"sv},
    {.offset = 0x48u, .bytes = "\x48\x8B\x41\x30"sv},
}};

// UObject outer.
inline constexpr std::array<pattern_scan::ByteCheck, 1> USER_WIDGET_CLASS_CHECKS = {{
    {.offset = 0x41u, .bytes = "\x4D\x8B\x76\x20"sv},
}};

// UUserWidget initialize virtual slot.
inline constexpr std::array<pattern_scan::ByteCheck, 1> CREATE_MENU_CHECKS = {{
    {.offset = 0x480u, .bytes = "\xFF\x92\xD0\x02\x00\x00"sv},
}};

// UUserWidget initialized event virtual slot.
inline constexpr std::array<pattern_scan::ByteCheck, 1> INITIALIZE_CHECKS = {{
    {.offset = 0x2C6u, .bytes = "\xFF\x90\x10\x03\x00\x00"sv},
}};

// UObject::Rename flags: no loader reset and do not mark changed.
inline constexpr std::array<pattern_scan::ByteCheck, 2> RENAME_CHECKS = {{
    {.offset = 0x25Du, .bytes = "\x41\xF6\xC6\x01"sv},
    {.offset = 0x39Au, .bytes = "\xF6\x45\x58\x04"sv},
}};

inline bool IsObjectOfClass(const void* object, const void* class_object) {
  if (object == nullptr || class_object == nullptr) return false;
  void* object_class = nullptr;
  std::memcpy(&object_class, static_cast<const uint8_t*>(object) + OBJECT_CLASS_OFFSET,
              sizeof(object_class));
  if (object_class == nullptr) return false;
  int32_t class_depth = 0;
  int32_t object_class_depth = 0;
  std::memcpy(&class_depth,
              static_cast<const uint8_t*>(class_object) + CLASS_DEPTH_OFFSET, sizeof(class_depth));
  std::memcpy(&object_class_depth,
              static_cast<const uint8_t*>(object_class) + CLASS_DEPTH_OFFSET,
              sizeof(object_class_depth));
  if (class_depth < 0 || object_class_depth < class_depth) return false;
  void* class_vtable = nullptr;
  std::memcpy(&class_vtable,
              static_cast<const uint8_t*>(object_class) + CLASS_VTABLE_OFFSET,
              sizeof(class_vtable));
  if (class_vtable == nullptr) return false;
  void* entry = nullptr;
  std::memcpy(&entry, static_cast<void**>(class_vtable) + class_depth, sizeof(entry));
  return entry == static_cast<const uint8_t*>(class_object) + CLASS_VTABLE_OFFSET;
}

inline uint8_t* GetWidgetRoot(const uint8_t* widget) {
  if (widget == nullptr) return nullptr;
  void* tree = nullptr;
  std::memcpy(&tree, widget + WIDGET_TREE_OFFSET, sizeof(tree));
  if (tree == nullptr) return nullptr;
  void* root = nullptr;
  std::memcpy(&root, static_cast<const uint8_t*>(tree) + WIDGET_TREE_ROOT_OFFSET, sizeof(root));
  return static_cast<uint8_t*>(root);
}

inline void __fastcall CollectChild(void* context, void** widget) {
  if (widget != nullptr && *widget != nullptr) {
    static_cast<std::vector<void*>*>(context)->push_back(*widget);
  }
}

inline bool IsPlainWidget(uint8_t* widget) {
  if (widget == nullptr) return false;
  void* vtable = nullptr;
  std::memcpy(&vtable, widget, sizeof(vtable));
  if (vtable == nullptr) return false;
  void* initialize = nullptr;
  std::memcpy(&initialize, static_cast<void**>(vtable) + INITIALIZE_SLOT_OFFSET / sizeof(void*),
              sizeof(initialize));
  if (initialize != static_cast<void*>(state.initialize)) return false;
  const uint8_t* const user_widget_class = state.get_user_widget_class();
  if (user_widget_class == nullptr) return false;
  uint8_t* const root = GetWidgetRoot(widget);
  if (root == nullptr) return true;
  if (IsObjectOfClass(root, user_widget_class) && !IsPlainWidget(root)) return false;
  std::vector<void*> children;
  const ForEachChildCallback callback = {.visit = &CollectChild, .context = &children};
  state.for_each_child(root, &callback);
  for (void* child : children) {
    if (IsObjectOfClass(child, user_widget_class)
        && !IsPlainWidget(static_cast<uint8_t*>(child))) {
      return false;
    }
  }
  return true;
}

inline void RunFirstTimeEvents(uint8_t* widget) {
  if (widget == nullptr) return;
  const uint8_t* const user_widget_class = state.get_user_widget_class();
  uint8_t* const root = GetWidgetRoot(widget);
  if (root != nullptr) {
    if (IsObjectOfClass(root, user_widget_class)) {
      RunFirstTimeEvents(root);
    }
    std::vector<void*> children;
    const ForEachChildCallback callback = {.visit = &CollectChild, .context = &children};
    state.for_each_child(root, &callback);
    for (void* child : children) {
      if (IsObjectOfClass(child, user_widget_class)) {
        RunFirstTimeEvents(static_cast<uint8_t*>(child));
      }
    }
  }
  if (state.is_player_valid(
          reinterpret_cast<const PlayerContext*>(widget + PLAYER_CONTEXT_OFFSET))) {
    void* vtable = nullptr;
    std::memcpy(&vtable, widget, sizeof(vtable));
    if (vtable != nullptr) {
      void* first_event = nullptr;
      std::memcpy(&first_event,
                  static_cast<void**>(vtable) + FIRST_EVENT_SLOT_OFFSET / sizeof(void*),
                  sizeof(first_event));
      if (first_event != nullptr) {
        reinterpret_cast<void(__fastcall*)(uint8_t*)>(first_event)(widget);
      }
    }
  }
}

inline uint8_t* __fastcall HookCreateMenu(
    void* outer, uint8_t* class_object, uint64_t name, void* local_player, void* controller) {
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Create menu");
  if (TracyIsConnected && class_object != nullptr) {
    const std::string text = game_objects::ObjectName(class_object);
    if (!text.empty()) {
      ZoneText(text.data(), text.size());
    }
  }
#endif
  if (options::build_menus_early == 0.f || !game_objects::IsGameThread()) {
    return state.create_menu(outer, class_object, name, local_player, controller);
  }
  const bool outermost = call_depth == 0u;
  ++call_depth;

  if (outer != nullptr && name == 0u && class_object != nullptr && !state.stored.empty()) {
    StoredWidget entry;
    bool found = false;
    for (size_t i = 0u; i < state.stored.size(); ++i) {
      void* widget_class = nullptr;
      std::memcpy(&widget_class, state.stored[i].widget + OBJECT_CLASS_OFFSET,
                  sizeof(widget_class));
      if (widget_class == class_object && game_objects::IsUsable(state.stored[i].widget)) {
        entry = state.stored[i];
        state.stored.erase(state.stored.begin() + static_cast<std::ptrdiff_t>(i));
        const auto class_it = state.classes.find(entry.class_path);
        if (class_it != state.classes.end() && class_it->second.stored_count > 0u) {
          class_it->second.stored_count -= 1u;
        }
        found = true;
        break;
      }
    }
    if (found) {
      if (state.rename(entry.widget, nullptr, outer, RENAME_OUTER_FLAGS)) {
        if (outermost) {
          const auto class_it = state.classes.find(entry.class_path);
          if (class_it != state.classes.end()) {
            class_it->second.creations_this_tick += 1u;
          }
        }
        if (controller != nullptr) {
          PlayerContext context = {};
          state.make_player(&context, controller, local_player);
          state.set_player(entry.widget, &context);
        }
        const uint8_t* const user_widget_class = state.get_user_widget_class();
        if (user_widget_class != nullptr) {
          void* parent = nullptr;
          std::memcpy(&parent, entry.widget + OBJECT_OUTER_OFFSET, sizeof(parent));
          while (parent != nullptr) {
            if (IsObjectOfClass(parent, user_widget_class)) {
              state.set_player(
                  entry.widget,
                  reinterpret_cast<const PlayerContext*>(
                      static_cast<uint8_t*>(parent) + PLAYER_CONTEXT_OFFSET));
              break;
            }
            void* next_outer = nullptr;
            std::memcpy(&next_outer, static_cast<uint8_t*>(parent) + OBJECT_OUTER_OFFSET,
                        sizeof(next_outer));
            parent = next_outer;
          }
        }
        RunFirstTimeEvents(entry.widget);
        if (entry.kept) {
          game_objects::Release(entry.widget);
        }
        --call_depth;
        return entry.widget;
      }
      if (entry.kept) {
        game_objects::Release(entry.widget);
      }
    }
  }

  const auto start = std::chrono::steady_clock::now();
  uint8_t* const result = state.create_menu(outer, class_object, name, local_player, controller);
  const double elapsed_us = std::chrono::duration<double, std::micro>(
      std::chrono::steady_clock::now() - start).count();

  if (outermost && class_object != nullptr) {
    const std::wstring path = game_objects::ObjectPath(class_object);
    if (path.size() > 6u && path.compare(0u, 6u, L"/Game/") == 0) {
      bool first_check = false;
      {
        auto [class_it, inserted] = state.classes.try_emplace(path);
        if (inserted) {
          state.class_order.push_back(path);
        }
        ClassEntry& entry = class_it->second;
        if (entry.average_us <= 0.0) {
          entry.average_us = elapsed_us;
        } else {
          entry.average_us += (elapsed_us - entry.average_us) * AVERAGE_WEIGHT;
        }
        entry.creations_this_tick += 1u;
        if (!entry.plain_checked) {
          entry.plain_checked = true;
          first_check = true;
          if (result == nullptr) {
            entry.unpoolable = true;
          }
        }
      }
      if (first_check && result != nullptr && !IsPlainWidget(result)) {
        const auto class_it = state.classes.find(path);
        if (class_it != state.classes.end()) {
          class_it->second.unpoolable = true;
        }
      }
    }
  }
  --call_depth;
  return result;
}

inline bool OnGameTick(double previous_tick_ms) {
  if (!state.installed) return false;
  if (options::build_menus_early == 0.f) {
    if (!state.stored.empty()) {
      std::vector<StoredWidget> to_release = std::move(state.stored);
      state.stored = {};
      for (const auto& item : to_release) {
        if (item.kept) {
          game_objects::Release(item.widget);
        }
      }
      for (auto& entry : state.classes | std::views::values) {
        entry.stored_count = 0u;
      }
    }
    for (auto& entry : state.classes | std::views::values) {
      entry.creations_this_tick = 0u;
    }
    state.started = false;
    state.next_class = 0u;
    return false;
  }

  const auto now = std::chrono::steady_clock::now();

  bool wanted_changed = false;
  for (const auto& path : state.class_order) {
    const auto class_it = state.classes.find(path);
    if (class_it == state.classes.end()) continue;
    ClassEntry& entry = class_it->second;
    if (entry.absent_ticks > 0u) {
      entry.absent_ticks -= 1u;
    }
    const uint32_t count = entry.creations_this_tick;
    entry.creations_this_tick = 0u;
    if (count == 0u || entry.unpoolable || entry.average_us < MIN_CLASS_AVERAGE_US) continue;
    if (static_cast<double>(count) * entry.average_us < MIN_TICK_SAVING_US) continue;
    const uint32_t wanted = std::max(entry.wanted_count, std::min(count, MAX_TARGET_PER_CLASS));
    if (wanted > entry.wanted_count) {
      entry.wanted_count = wanted;
      wanted_changed = true;
    }
  }
  std::vector<std::pair<const std::wstring*, ClassEntry*>> ranked_classes;
  ranked_classes.reserve(state.class_order.size());
  for (const auto& path : state.class_order) {
    const auto class_it = state.classes.find(path);
    if (class_it != state.classes.end()) {
      ranked_classes.emplace_back(&class_it->first, &class_it->second);
    }
  }
  std::sort(ranked_classes.begin(), ranked_classes.end(),
      [](const auto& left, const auto& right) {
        if (left.second->average_us != right.second->average_us) {
          return left.second->average_us > right.second->average_us;
        }
        return *left.first < *right.first;
      });
  uint32_t remaining_target = MAX_TOTAL_TARGET;
  for (const auto& ranked : ranked_classes) {
    const uint32_t granted = std::min(ranked.second->wanted_count, remaining_target);
    remaining_target -= granted;
    ranked.second->target = granted;
  }
  for (std::size_t i = 0u; i < state.stored.size();) {
    const auto class_it = state.classes.find(state.stored[i].class_path);
    if (class_it != state.classes.end()
        && class_it->second.stored_count > class_it->second.target) {
      if (state.stored[i].kept) {
        game_objects::Release(state.stored[i].widget);
      }
      class_it->second.stored_count -= 1u;
      state.stored.erase(state.stored.begin() + static_cast<std::ptrdiff_t>(i));
    } else {
      ++i;
    }
  }
  if (wanted_changed) {
    std::string content;
    for (const auto& path : state.class_order) {
      const auto class_it = state.classes.find(path);
      if (class_it == state.classes.end()) continue;
      const ClassEntry& entry = class_it->second;
      if (entry.wanted_count == 0u) continue;
      const int utf8_size = WideCharToMultiByte(
          CP_UTF8, 0, path.data(), static_cast<int>(path.size()), nullptr, 0, nullptr, nullptr);
      if (utf8_size <= 0) continue;
      std::string utf8_path(static_cast<std::size_t>(utf8_size), '\0');
      WideCharToMultiByte(CP_UTF8, 0, path.data(), static_cast<int>(path.size()),
                          utf8_path.data(), utf8_size, nullptr, nullptr);
      content += std::to_string(entry.wanted_count);
      content.push_back(' ');
      content += std::to_string(static_cast<uint64_t>(std::llround(entry.average_us)));
      content.push_back(' ');
      content += utf8_path;
      content.push_back('\n');
    }
    const std::filesystem::path file_path =
        renodx::utils::path::GetExecutableBasePath() / L"renodx-fate-extra-menus.txt";
    std::ofstream file(file_path, std::ios::binary | std::ios::trunc);
    if (file) {
      file.write(content.data(), static_cast<std::streamsize>(content.size()));
      file.flush();
    }
    if (!file && !state.write_warned) {
      state.write_warned = true;
      renodx::utils::log::w("fate-extra early_menus: failed to write renodx-fate-extra-menus.txt.");
    }
  }

  bool built = false;
  if (!state.started) {
    state.started = true;
    state.start_time = now;
  } else if (previous_tick_ms <= MAX_TICK_MS && !state.class_order.empty()) {
    const double elapsed = std::chrono::duration<double>(now - state.start_time).count();
    if (elapsed >= START_DELAY_SECONDS) {
      for (size_t attempt = 0u; attempt < state.class_order.size(); ++attempt) {
        if (state.next_class >= state.class_order.size()) {
          state.next_class = 0u;
        }
        const std::wstring path = state.class_order[state.next_class];
        state.next_class = (state.next_class + 1u) % state.class_order.size();
        bool eligible = false;
        {
          const auto class_it = state.classes.find(path);
          if (class_it == state.classes.end()) continue;
          const ClassEntry& entry = class_it->second;
          eligible = entry.target > 0u
                     && !entry.unpoolable
                     && entry.stored_count < entry.target
                     && entry.average_us >= MIN_CLASS_AVERAGE_US
                     && entry.average_us <= MAX_CLASS_AVERAGE_US
                     && entry.absent_ticks == 0u;
        }
        if (!eligible) continue;
        void* const class_object = game_objects::Find(path);
        if (class_object == nullptr) {
          const auto class_it = state.classes.find(path);
          if (class_it != state.classes.end()) {
            class_it->second.absent_ticks = ABSENT_RETRY_TICKS;
          }
          break;
        }
        void* const outer = game_objects::Find(L"/Engine/Transient");
        if (outer == nullptr) {
          break;
        }
        {
          const auto class_it = state.classes.find(path);
          if (class_it != state.classes.end()) {
            class_it->second.absent_ticks = 0u;
          }
        }
#ifdef FATE_EXTRA_TRACY
        ZoneScopedN("Build menu early");
        if (TracyIsConnected) {
          const std::string text = game_objects::ObjectName(class_object);
          if (!text.empty()) {
            ZoneText(text.data(), text.size());
          }
        }
#endif
        ++call_depth;
        uint8_t* const widget = state.create_menu(
            outer, static_cast<uint8_t*>(class_object), 0u, nullptr, nullptr);
        --call_depth;
        built = true;
        if (widget == nullptr) {
          const auto class_it = state.classes.find(path);
          if (class_it != state.classes.end()) {
            class_it->second.unpoolable = true;
          }
          break;
        }
        if (!IsPlainWidget(widget)) {
          const auto class_it = state.classes.find(path);
          if (class_it != state.classes.end()) {
            class_it->second.unpoolable = true;
            class_it->second.plain_checked = true;
          }
          break;
        }
        const bool kept = game_objects::Keep(widget);
        state.stored.push_back(StoredWidget{
            .widget = widget, .kept = kept, .class_path = path});
        const auto class_it = state.classes.find(path);
        if (class_it != state.classes.end()) {
          class_it->second.stored_count += 1u;
          class_it->second.plain_checked = true;
        }
        break;
      }
    }
  }

  return built;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    if (!game_objects::Initialize()) {
      renodx::utils::log::w(
          "fate-extra early_menus: game objects unavailable; Build Menus Early unavailable.");
      return;
    }
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra early_menus: main module .text section is unavailable; Build Menus Early unavailable.");
      return;
    }
    const uint8_t* const create_menu =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_MENU_PATTERN);
    const uint8_t* const initialize =
        pattern_scan::FindUniquePattern(text.begin, text.size, INITIALIZE_PATTERN);
    const uint8_t* const user_widget_class =
        pattern_scan::FindUniquePattern(text.begin, text.size, USER_WIDGET_CLASS_PATTERN);
    const uint8_t* const set_player =
        pattern_scan::FindUniquePattern(text.begin, text.size, SET_PLAYER_PATTERN);
    const uint8_t* const make_player =
        pattern_scan::FindUniquePattern(text.begin, text.size, MAKE_PLAYER_PATTERN);
    const uint8_t* const is_player_valid =
        pattern_scan::FindUniquePattern(text.begin, text.size, IS_PLAYER_VALID_PATTERN);
    const uint8_t* const for_each_child =
        pattern_scan::FindUniquePattern(text.begin, text.size, FOR_EACH_CHILD_PATTERN);
    const uint8_t* const rename =
        pattern_scan::FindUniquePattern(text.begin, text.size, game_objects::RENAME_PATTERN);
    if (create_menu == nullptr || initialize == nullptr || user_widget_class == nullptr
        || set_player == nullptr || make_player == nullptr || is_player_valid == nullptr
        || for_each_child == nullptr || rename == nullptr) {
      renodx::utils::log::w(
          "fate-extra early_menus: one or more patterns were not found; Build Menus Early unavailable.");
      return;
    }
    const uint8_t* const user_widget_class_fn =
        pattern_scan::ResolveCall(text, user_widget_class + 0x1E);
    if (user_widget_class_fn == nullptr
        || pattern_scan::ResolveCall(text, set_player + 0x2F) != user_widget_class_fn
        || pattern_scan::ResolveCall(text, set_player + 0x7E) != for_each_child
        || pattern_scan::ResolveCall(text, initialize + 0x2A7) != is_player_valid
        || pattern_scan::ResolveCall(text, create_menu + 0x46A) != make_player
        || pattern_scan::ResolveCall(text, create_menu + 0x475) != set_player) {
      renodx::utils::log::w(
          "fate-extra early_menus: function calls do not match; Build Menus Early unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, set_player, SET_PLAYER_CHECKS)
        || !pattern_scan::MatchesAll(text, user_widget_class, USER_WIDGET_CLASS_CHECKS)
        || !pattern_scan::MatchesAll(text, create_menu, CREATE_MENU_CHECKS)
        || !pattern_scan::MatchesAll(text, initialize, INITIALIZE_CHECKS)
        || !pattern_scan::MatchesAll(text, rename, RENAME_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra early_menus: menu fields do not match; Build Menus Early unavailable.");
      return;
    }
    state.create_menu = reinterpret_cast<CreateMenu>(const_cast<uint8_t*>(create_menu));
    state.initialize = const_cast<uint8_t*>(initialize);
    state.get_user_widget_class =
        reinterpret_cast<GetUserWidgetClass>(const_cast<uint8_t*>(user_widget_class_fn));
    state.set_player = reinterpret_cast<SetPlayer>(const_cast<uint8_t*>(set_player));
    state.make_player = reinterpret_cast<MakePlayer>(const_cast<uint8_t*>(make_player));
    state.is_player_valid =
        reinterpret_cast<IsPlayerValid>(const_cast<uint8_t*>(is_player_valid));
    state.for_each_child =
        reinterpret_cast<ForEachChild>(const_cast<uint8_t*>(for_each_child));
    state.rename = reinterpret_cast<Rename>(const_cast<uint8_t*>(rename));

    const std::filesystem::path file_path =
        renodx::utils::path::GetExecutableBasePath() / L"renodx-fate-extra-menus.txt";
    std::ifstream file(file_path, std::ios::binary);
    if (file) {
      std::string line;
      while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const int wide_size = MultiByteToWideChar(
            CP_UTF8, 0, line.data(), static_cast<int>(line.size()), nullptr, 0);
        if (wide_size <= 0) continue;
        std::wstring text_line(static_cast<std::size_t>(wide_size), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()),
                            text_line.data(), wide_size);
        const size_t first = text_line.find(L' ');
        if (first == std::wstring::npos) continue;
        const size_t second = text_line.find(L' ', first + 1u);
        if (second == std::wstring::npos) continue;
        const std::wstring count_text = text_line.substr(0u, first);
        wchar_t* count_end = nullptr;
        const unsigned long parsed_count = std::wcstoul(count_text.c_str(), &count_end, 10);
        if (count_end == count_text.c_str() || count_end == nullptr || *count_end != L'\0') continue;
        const std::wstring average_text =
            text_line.substr(first + 1u, second - first - 1u);
        wchar_t* average_end = nullptr;
        const double parsed_average = std::wcstod(average_text.c_str(), &average_end);
        if (average_end == average_text.c_str() || average_end == nullptr
            || *average_end != L'\0') {
          continue;
        }
        const std::wstring path = text_line.substr(second + 1u);
        if (parsed_count == 0ul || parsed_count > MAX_TARGET_PER_CLASS) continue;
        if (!std::isfinite(parsed_average) || parsed_average < MIN_CLASS_AVERAGE_US
            || parsed_average > 1000000.0) {
          continue;
        }
        if (path.size() <= 6u || path.compare(0u, 6u, L"/Game/") != 0) continue;
        if (state.classes.contains(path)) continue;
        const auto [class_it, inserted] = state.classes.try_emplace(path);
        if (!inserted) continue;
        ClassEntry& entry = class_it->second;
        entry.average_us = parsed_average;
        entry.wanted_count = static_cast<uint32_t>(parsed_count);
        state.class_order.push_back(path);
      }
    }
  }

  if (state.create_menu == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.create_menu, &HookCreateMenu),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.create_menu = nullptr;
    state.initialize = nullptr;
    state.get_user_widget_class = nullptr;
    state.set_player = nullptr;
    state.make_player = nullptr;
    state.is_player_valid = nullptr;
    state.for_each_child = nullptr;
    state.rename = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra early_menus: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.create_menu != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.create_menu, &HookCreateMenu),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra early_menus: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::early_menus
