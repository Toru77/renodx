#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./object_changes.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::character_file_stats {

struct MeshList {
  uint8_t** data;
  int32_t count;
  int32_t capacity;
};

using ToonBeginPlay = void(__fastcall*)(uint8_t* component);
using CharacterBeginPlay = void(__fastcall*)(uint8_t* actor);
using FilesReady = void(__fastcall*)(uint8_t* component);
using GetMeshes = void(__fastcall*)(uint8_t* component, MeshList* out);

struct Entry {
  std::string name;
  std::vector<std::string> at_toon;
  std::vector<std::string> at_end;
  object_changes::Snapshot values;
  std::chrono::steady_clock::time_point begin_end = {};
  std::chrono::steady_clock::time_point requested = {};
  std::string differences;
  std::string values_changed;
  uint8_t* owner = nullptr;
  int32_t index = -1;
  int32_t slots = 0;
  int gathers = 0;
  bool ended = false;
};

struct State {
  ToonBeginPlay toon_begin_play = nullptr;
  CharacterBeginPlay character_begin_play = nullptr;
  FilesReady files_ready = nullptr;
  GetMeshes get_meshes = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  std::unordered_map<const uint8_t*, Entry> entries;
};
inline State state;

inline constexpr std::size_t MAX_MESSAGE_TEXT = 4000u;

inline constexpr std::array<int, 40> TOON_BEGIN_PLAY_PATTERN = {
    0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x5B, 0x08, 0x49, 0x89, 0x73, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x60,
    0xC7, 0x44, 0x24, 0x38, 0x38, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48,
    0x89, 0x44, 0x24, 0x30, 0x49, 0x8D, 0x53, 0xC8,
};

inline constexpr std::array<int, 40> CHARACTER_BEGIN_PLAY_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0x91, 0x88, 0x02, 0x00, 0x00, 0x48, 0x8B, 0xD9,
    0x8B, 0x81, 0x20, 0x07, 0x00, 0x00, 0x89, 0x81, 0x24, 0x07, 0x00, 0x00, 0x8B, 0x82, 0x9C, 0x01,
    0x00, 0x00, 0x89, 0x81, 0x2C, 0x08, 0x00, 0x00,
};

inline constexpr std::array<int, 40> FILES_READY_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x41, 0x56, 0x48, 0x81, 0xEC, 0x80,
    0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x45, 0x33, 0xF6, 0x48, 0x8B, 0xF9,
    0x44, 0x38, 0x30, 0x74, 0x4B, 0x48, 0x8D, 0x81,
};

inline constexpr std::array<int, 40> GET_MESHES_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41, 0x55, 0x41, 0x56, 0x48, 0x8B, 0xEC, 0x48,
    0x83, 0xEC, 0x30, 0x8B, 0x42, 0x0C, 0x45, 0x33, 0xED, 0x44, 0x89, 0x6A, 0x08, 0x48, 0x8B, 0xFA,
    0x4C, 0x8B, 0xF1, 0x85, 0xC0, 0x79, 0x0A, 0x33,
};

inline void SendText(std::string& text) {
  if (text.size() > MAX_MESSAGE_TEXT) {
    text.resize(MAX_MESSAGE_TEXT);
  }
  TracyMessage(text.data(), text.size());
}

inline std::vector<std::string> Signature(const uint8_t* component, int32_t* slots = nullptr) {
  std::vector<std::string> lines;
  if (slots != nullptr) *slots = 0;
  if (component == nullptr || state.get_meshes == nullptr) return lines;
  uint8_t* owner = nullptr;
  std::memcpy(&owner, component + 0xA0, sizeof(owner));
  if (owner == nullptr) return lines;

  static std::array<uint8_t*, 1024> mesh_buffer = {};
  MeshList list = {
      .data = mesh_buffer.data(),
      .count = 0,
      .capacity = static_cast<int32_t>(mesh_buffer.size()),
  };
  state.get_meshes(const_cast<uint8_t*>(component), &list);
  if (list.data == nullptr || list.count <= 0) return lines;

  using SlotCount = int32_t(__fastcall*)(const uint8_t* mesh);
  using GetMaterial = const uint8_t*(__fastcall*)(const uint8_t* mesh, int32_t slot);
  lines.reserve(static_cast<std::size_t>(list.count));
  for (int32_t i = 0; i < list.count; ++i) {
    const uint8_t* mesh = nullptr;
    std::memcpy(&mesh, list.data + i, sizeof(mesh));
    const uint8_t* asset = nullptr;
    std::string line;
    if (mesh != nullptr) {
      line += game_objects::ObjectName(mesh);
      std::memcpy(&asset, mesh + 0x530, sizeof(asset));
    } else {
      line += "-";
    }
    line += " | ";
    if (asset != nullptr) {
      line += game_objects::ObjectName(asset);
    } else {
      line += "-";
    }
    line += " | ";

    if (mesh != nullptr) {
      const uint8_t* vtable = nullptr;
      std::memcpy(&vtable, mesh, sizeof(vtable));
      const void* count_fn = nullptr;
      const void* material_fn = nullptr;
      if (vtable != nullptr) {
        std::memcpy(&count_fn, vtable + 0x6D0, sizeof(count_fn));
        std::memcpy(&material_fn, vtable + 0x578, sizeof(material_fn));
      }
      int32_t count = 0;
      if (count_fn != nullptr) {
        count = reinterpret_cast<SlotCount>(const_cast<void*>(count_fn))(mesh);
      }
      if (count > 0) {
        if (slots != nullptr) *slots += count;
        for (int32_t slot = 0; slot < count; ++slot) {
          if (slot != 0) line += ", ";
          const uint8_t* material = nullptr;
          if (material_fn != nullptr) {
            material = reinterpret_cast<GetMaterial>(const_cast<void*>(material_fn))(mesh, slot);
          }
          if (material != nullptr) {
            line += game_objects::ObjectName(material);
          } else {
            line += "-";
          }
        }
      }
    }
    lines.push_back(std::move(line));
  }
  return lines;
}

inline void __fastcall HookToonBeginPlay(uint8_t* component) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.toon_begin_play(component);
    return;
  }
  state.toon_begin_play(component);
  if (component == nullptr) return;
  if (state.entries.size() > 256u) {
    state.entries.clear();
  }
  Entry entry;
  uint8_t* owner = nullptr;
  std::memcpy(&owner, component + 0xA0, sizeof(owner));
  int32_t index = -1;
  std::memcpy(&index, component + 0x0C, sizeof(index));
  entry.name = game_objects::ObjectName(owner);
  entry.owner = owner;
  entry.index = index;
  entry.at_toon = Signature(component);
  state.entries[component] = std::move(entry);
}

inline void __fastcall HookCharacterBeginPlay(uint8_t* actor) {
  if (!game_objects::IsGameThread() || !TracyIsConnected) {
    state.character_begin_play(actor);
    return;
  }
  state.character_begin_play(actor);

  const auto is_alive = [](const uint8_t* component, int32_t index) -> bool {
    uint8_t* const item = game_objects::GetItemByIndex(index);
    if (item == nullptr) return false;
    const uint8_t* object = nullptr;
    std::memcpy(&object, item, sizeof(object));
    if (object != component) return false;
    const int32_t flags = std::atomic_ref<int32_t>(*reinterpret_cast<int32_t*>(item + 8))
                              .load(std::memory_order_acquire);
    return (static_cast<uint32_t>(flags) & 0x30000000u) == 0u;
  };

  std::vector<std::pair<const uint8_t*, int32_t>> matches;
  for (const auto& [component, entry] : state.entries) {
    if (entry.ended || entry.owner != actor) continue;
    if (!is_alive(component, entry.index)) continue;
    matches.emplace_back(component, entry.index);
  }
  for (const auto& [component, index] : matches) {
    if (!is_alive(component, index)) continue;
    int32_t slots = 0;
    std::vector<std::string> at_end = Signature(component, &slots);
    const auto now = std::chrono::steady_clock::now();
    const auto found = state.entries.find(component);
    if (found == state.entries.end() || found->second.ended) continue;
    Entry& entry = found->second;
    entry.at_end = std::move(at_end);
    entry.slots = slots;
    object_changes::Take(component, &entry.values);
    entry.begin_end = now;
    entry.ended = true;
    const bool complete = entry.at_toon == entry.at_end;
    std::string message = std::format(
        "Character files at begin play | {} | meshes {} | slots {} | complete at toon begin play {}",
        entry.name, entry.at_end.size(), entry.slots, complete ? 1 : 0);
    SendText(message);
  }
}

inline void BeforeGather(uint8_t* component) {
  if (component == nullptr) return;
  const auto found = state.entries.find(component);
  if (found == state.entries.end() || !found->second.ended || found->second.gathers >= 4) return;

  const std::vector<std::string> at_end = found->second.at_end;
  object_changes::Snapshot values = found->second.values;
  const std::vector<std::string> now = Signature(component);
  std::string differences;
  for (const std::string& line : at_end) {
    if (std::find(now.begin(), now.end(), line) == now.end()) {
      if (!differences.empty()) differences.push_back('\n');
      differences += "- ";
      differences += line;
    }
  }
  for (const std::string& line : now) {
    if (std::find(at_end.begin(), at_end.end(), line) == at_end.end()) {
      if (!differences.empty()) differences.push_back('\n');
      differences += "+ ";
      differences += line;
    }
  }
  std::string changed = object_changes::ChangedProperties(component, &values);
  while (!changed.empty() && changed.back() == ' ') {
    changed.pop_back();
  }

  const auto current = state.entries.find(component);
  if (current == state.entries.end() || !current->second.ended || current->second.gathers >= 4) return;
  current->second.differences = std::move(differences);
  current->second.values_changed = std::move(changed);
}

inline void AfterGather(uint8_t* component) {
  if (component == nullptr) return;
  const auto found = state.entries.find(component);
  if (found == state.entries.end() || !found->second.ended || found->second.gathers >= 4) return;

  Entry& entry = found->second;
  ++entry.gathers;
  int32_t files = 0;
  const uint8_t* handle = nullptr;
  std::memcpy(&handle, component + 0x4C0, sizeof(handle));
  if (handle != nullptr) {
    std::memcpy(&files, handle + 0x70, sizeof(files));
  }
  const auto now = std::chrono::steady_clock::now();
  if (files > 0) {
    entry.requested = now;
  }
  const double ms = std::chrono::duration<double, std::milli>(now - entry.begin_end).count();
  const bool same = entry.differences.empty();
  const std::string values = entry.values_changed.empty() ? "-" : entry.values_changed;
  std::string message = std::format(
      "Character files compare | {} | gather {} | {:.2f} ms after begin play | files {} | same {} | "
      "values changed: {} | {}",
      entry.name, entry.gathers, ms, files, same ? 1 : 0, values, entry.differences);
  SendText(message);
}

inline void __fastcall HookFilesReady(uint8_t* component) {
  if (!game_objects::IsGameThread() || !TracyIsConnected || component == nullptr) {
    state.files_ready(component);
    return;
  }
  {
    const auto found = state.entries.find(component);
    if (found != state.entries.end() && found->second.requested != std::chrono::steady_clock::time_point{}) {
      const uint8_t* handle = nullptr;
      std::memcpy(&handle, component + 0x4C0, sizeof(handle));
      if (handle != nullptr) {
        int32_t files = 0;
        std::memcpy(&files, handle + 0x70, sizeof(files));
        const auto now = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - found->second.requested).count();
        std::string message = std::format(
            "Character files ready | {} | files {} | {:.2f} ms after request", found->second.name, files, ms);
        found->second.requested = std::chrono::steady_clock::time_point{};
        SendText(message);
      }
    }
  }
  state.files_ready(component);
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  game_objects::Initialize();
  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra character_file_stats: main module .text section is unavailable; character file stats unavailable.");
      return;
    }
    const uint8_t* const toon_begin_play =
        pattern_scan::FindUniquePattern(text.begin, text.size, TOON_BEGIN_PLAY_PATTERN);
    if (toon_begin_play == nullptr) {
      renodx::utils::log::w(
          "fate-extra character_file_stats: toon begin play pattern not found; Character files at begin play unavailable.");
    } else {
      state.toon_begin_play = reinterpret_cast<ToonBeginPlay>(const_cast<uint8_t*>(toon_begin_play));
    }
    const uint8_t* const character_begin_play =
        pattern_scan::FindUniquePattern(text.begin, text.size, CHARACTER_BEGIN_PLAY_PATTERN);
    if (character_begin_play == nullptr) {
      renodx::utils::log::w(
          "fate-extra character_file_stats: character begin play pattern not found; Character files at begin play unavailable.");
    } else {
      state.character_begin_play =
          reinterpret_cast<CharacterBeginPlay>(const_cast<uint8_t*>(character_begin_play));
    }
    const uint8_t* const files_ready =
        pattern_scan::FindUniquePattern(text.begin, text.size, FILES_READY_PATTERN);
    if (files_ready == nullptr) {
      renodx::utils::log::w(
          "fate-extra character_file_stats: files ready pattern not found; Character files ready unavailable.");
    } else {
      state.files_ready = reinterpret_cast<FilesReady>(const_cast<uint8_t*>(files_ready));
    }
    const uint8_t* const get_meshes =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_MESHES_PATTERN);
    if (get_meshes == nullptr) {
      renodx::utils::log::w(
          "fate-extra character_file_stats: get meshes pattern not found; Character file signature unavailable.");
    } else {
      state.get_meshes = reinterpret_cast<GetMeshes>(const_cast<uint8_t*>(get_meshes));
    }
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.toon_begin_play != nullptr) {
    hooks.emplace_back(&state.toon_begin_play, &HookToonBeginPlay);
  }
  if (state.character_begin_play != nullptr) {
    hooks.emplace_back(&state.character_begin_play, &HookCharacterBeginPlay);
  }
  if (state.files_ready != nullptr) {
    hooks.emplace_back(&state.files_ready, &HookFilesReady);
  }
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.toon_begin_play = nullptr;
    state.character_begin_play = nullptr;
    state.files_ready = nullptr;
    state.get_meshes = nullptr;
    state.device = nullptr;
    state.entries.clear();
    renodx::utils::log::e("fate-extra character_file_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    if (state.toon_begin_play != nullptr) {
      hooks.emplace_back(&state.toon_begin_play, &HookToonBeginPlay);
    }
    if (state.character_begin_play != nullptr) {
      hooks.emplace_back(&state.character_begin_play, &HookCharacterBeginPlay);
    }
    if (state.files_ready != nullptr) {
      hooks.emplace_back(&state.files_ready, &HookFilesReady);
    }
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra character_file_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.entries.clear();
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::character_file_stats

#endif
