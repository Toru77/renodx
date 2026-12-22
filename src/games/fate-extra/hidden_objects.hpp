#pragma once

#include <Windows.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./lighting_updates.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./spread_loading.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::hidden_objects {

using namespace std::string_view_literals;

using HideActorAndVisibleLevel = void(__fastcall*)(uint8_t* subsystem, uint8_t* streaming_level);
using ApplyRenderChanges = void(__fastcall*)(uint8_t* component);

struct State {
  HideActorAndVisibleLevel hide_actor_and_visible_level = nullptr;
  ApplyRenderChanges apply_render_changes = nullptr;
  const uint8_t* instanced_rebuild_component_code = nullptr;
  const uint8_t* hierarchical_instanced_rebuild_component_code = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  std::vector<uint8_t*> components;
};
inline State state;

inline constexpr std::array<int, 44> HIDE_ACTOR_AND_VISIBLE_LEVEL_PATTERN = {
    0x48, 0x85, 0xD2, 0x0F, 0x84, -1, -1, -1, -1, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x48,
    0x48, 0x89, 0x5C, 0x24, 0x60, 0x48, 0x8B, 0xFA, 0x48, 0x8B, 0x9A, 0x28, 0x01, 0x00, 0x00, 0x4C,
    0x8B, 0xF1, 0x4C, 0x89, 0x7C, 0x24, 0x30, 0x45, 0x33, 0xFF, 0x48, 0x85,
};

inline constexpr std::array<int, 60> APPLY_RENDER_CHANGES_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB6, 0x81, 0x88, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9,
    0xA8, 0x01, 0x74, 0x6B, 0xA8, 0x20, 0x74, 0x3D, 0xA8, 0x02, 0x74, 0x10, 0x48, 0x8B, 0x01, 0xFF,
    0x90, 0x00, 0x03, 0x00, 0x00, 0x0F, 0xB6, 0x83, 0x88, 0x00, 0x00, 0x00, 0xA8, 0x01, 0x74, 0x4F,
    0x48, 0x8B, 0x83, 0xA8, 0x00, 0x00, 0x00, 0x48, 0x83, 0xB8, 0xA8, 0x01,
};

inline constexpr std::array<int, 50> INSTANCED_REBUILD_COMPONENT_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB6, 0x81, 0x88, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9,
    0x24, 0x03, 0x3C, 0x03, 0x75, 0x4D, 0x48, 0x8B, 0x01, 0xFF, 0x90, 0x00, 0x03, 0x00, 0x00, 0x33,
    0xD2, 0x48, 0x8B, 0xCB, 0xE8, -1, -1, -1, -1, 0xFF, 0x83, 0x24, 0x06, 0x00, 0x00, 0x48, 0x8B, 0xCB,
};

inline constexpr std::array<int, 44> HIERARCHICAL_INSTANCED_REBUILD_COMPONENT_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x83, 0xB9, 0x00, 0x06, 0x00, 0x00, 0x00, 0x48, 0x8B,
    0xD9, 0x74, 0x19, 0xE8, -1, -1, -1, -1, 0x41, 0xB0, 0x01, 0x48, 0x8B, 0xCB, 0x41, 0x0F, 0xB6, 0xD0,
    0x48, 0x83, 0xC4, 0x20, 0x5B, 0xE9, -1, -1, -1, -1,
};

inline constexpr std::array<int, 36> MARK_END_OF_FRAME_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x54, 0x24, 0x10, 0x55, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B,
    0xF1, 0x48, 0x8B, 0xDA, 0x0F, 0xB6, 0x8A, 0x8B, 0x00, 0x00, 0x00, 0x8B, 0xC1, 0x24, 0x30, 0x3C, 0x10,
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> HIDE_ACTOR_LEVEL_CHECKS = {{
    {.offset = 0x105, .bytes = "\x48\x8B\x9D\x98\x00\x00\x00"sv},  // ULevel actor list
    {.offset = 0x10E, .bytes = "\x48\x63\x8D\xA0\x00\x00\x00"sv},  // ULevel actor count
}};

inline constexpr std::array<pattern_scan::ByteCheck, 5> HIDDEN_COMPONENTS_CHECKS = {{
    {.offset = 0x1B, .bytes = "\x4C\x8D\xA9\xA0\x01\x00\x00"sv},  // AActor component set
    {.offset = 0x29, .bytes = "\x41\x8B\x7D\x28"sv},  // TSet of components bit count
    {.offset = 0x2D, .bytes = "\x4D\x8D\x7D\x10"sv},  // TSet of components inline bits
    {.offset = 0x52, .bytes = "\x49\x8B\x47\x10"sv},  // TSet of components heap bits
    {.offset = 0x19A, .bytes = "\x48\x8B\x00\x48\x03\xC9\x48\x8B\x34\xC8"sv},  // TSet of components elements, stride 0x10
}};

inline constexpr std::array<pattern_scan::ByteCheck, 3> MARK_END_OF_FRAME_CHECKS = {{
    {.offset = 0x47, .bytes = "\x0F\xB6\x83\x8B\x00\x00\x00"sv},  // UActorComponent end of tick bits read
    {.offset = 0x54, .bytes = "\x24\xEF\x0C\x20"sv},  // game thread list bit 0x20 set
    {.offset = 0x5E, .bytes = "\x88\x83\x8B\x00\x00\x00"sv},  // UActorComponent end of tick bits written back
}};

inline constexpr std::array<pattern_scan::ByteCheck, 1> REBUILD_LIGHTING_SLOT_CHECKS = {{
    {.offset = 0x158, .bytes = "\xFF\x90\x40\x05\x00\x00"sv},  // UActorComponent vtable slot 0x540 call
}};

// The game's end-of-tick pass still visits these components, finds the dirty bit cleared and does
// nothing; a part shown again in the same tick is marked dirty again. Removing hidden map objects
// at the switch takes them out of the scene before the next frame waits for the end of the tick.
inline void __fastcall HookHideActorAndVisibleLevel(uint8_t* subsystem, uint8_t* streaming_level) {
  state.hide_actor_and_visible_level(subsystem, streaming_level);
  if (options::remove_hidden_objects_early == 0.f
      || streaming_level == nullptr
      || !lighting_updates::state.installed
      || lighting_updates::state.update_scene == nullptr
      || lighting_updates::state.rebuild_component_code == nullptr) {
    return;
  }
  uint8_t* level = nullptr;
  std::memcpy(&level, streaming_level + 0x128, sizeof(level));
  if (level == nullptr) return;
  uint8_t** actors = nullptr;
  int32_t actor_count = 0;
  std::memcpy(&actors, level + 0x98, sizeof(actors));
  std::memcpy(&actor_count, level + 0xA0, sizeof(actor_count));
  if (actors == nullptr || actor_count <= 0) return;

#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Remove hidden objects early");
#endif

  state.components.clear();
#ifdef FATE_EXTRA_TRACY
  std::size_t changed_count = 0u;
#endif
  for (int32_t actor_index = 0; actor_index < actor_count; ++actor_index) {
    uint8_t* actor = nullptr;
    std::memcpy(&actor, actors + actor_index, sizeof(actor));
    if (actor == nullptr) continue;
    const uint8_t* const set = actor + 0x1A0;
    uint8_t* elements = nullptr;
    int32_t bit_count = 0;
    const uint32_t* heap_bits = nullptr;
    std::memcpy(&elements, set, sizeof(elements));
    std::memcpy(&bit_count, set + 0x28, sizeof(bit_count));
    std::memcpy(&heap_bits, set + 0x20, sizeof(heap_bits));
    if (elements == nullptr || bit_count <= 0) continue;
    const uint32_t* const bits =
        heap_bits != nullptr ? heap_bits : reinterpret_cast<const uint32_t*>(set + 0x10);
    const int32_t word_count = (bit_count + 31) / 32;
    for (int32_t word_index = 0; word_index < word_count; ++word_index) {
      uint32_t word = bits[word_index];
      if (word_index + 1 == word_count && (bit_count & 31) != 0) {
        word &= (uint32_t{1} << (bit_count & 31)) - 1u;
      }
      while (word != 0u) {
        const uint32_t bit = static_cast<uint32_t>(std::countr_zero(word));
        word &= word - 1u;
        const int32_t index = word_index * 32 + static_cast<int32_t>(bit);
        uint8_t* component = nullptr;
        std::memcpy(
            &component, elements + static_cast<std::size_t>(index) * 0x10u, sizeof(component));
        if (component == nullptr) continue;
        if ((component[0x88] & 0x23u) != 0x23u) continue;
#ifdef FATE_EXTRA_TRACY
        ++changed_count;
#endif
        if ((component[0x8B] & 0x30u) != 0x20u) continue;
        const uint8_t* vtable = nullptr;
        std::memcpy(&vtable, component, sizeof(vtable));
        if (vtable == nullptr) continue;
        const uint8_t* slot = nullptr;
        std::memcpy(&slot, vtable + 0x540, sizeof(slot));
        if (slot == nullptr
            || (slot != lighting_updates::state.rebuild_component_code
                && slot != state.instanced_rebuild_component_code
                && slot != state.hierarchical_instanced_rebuild_component_code)) {
          continue;
        }
        state.components.push_back(component);
      }
    }
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    const std::string text =
        std::format("{} objects of {} changed", state.components.size(), changed_count);
    ZoneText(text.data(), text.size());
  }
#endif
  if (state.components.empty()) return;

  for (uint8_t* component : state.components) {
    state.apply_render_changes(component);
  }
  uint8_t* const first = state.components.front();
  state.components.clear();
  lighting_updates::state.update_scene(first, nullptr);
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    if (lighting_updates::state.rebuild_component_code == nullptr) {
      renodx::utils::log::w(
          "fate-extra hidden_objects: lighting updates are unavailable; "
          "Remove Hidden Objects Early unavailable.");
      return;
    }
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra hidden_objects: main module .text section is unavailable; "
          "Remove Hidden Objects Early unavailable.");
      return;
    }
    const uint8_t* const hide_actor_and_visible_level =
        pattern_scan::FindUniquePattern(
            text.begin, text.size, HIDE_ACTOR_AND_VISIBLE_LEVEL_PATTERN);
    const uint8_t* const apply_render_changes =
        pattern_scan::FindUniquePattern(text.begin, text.size, APPLY_RENDER_CHANGES_PATTERN);
    const uint8_t* const mark_end_of_frame =
        pattern_scan::FindUniquePattern(text.begin, text.size, MARK_END_OF_FRAME_PATTERN);
    if (hide_actor_and_visible_level == nullptr || apply_render_changes == nullptr
        || mark_end_of_frame == nullptr) {
      renodx::utils::log::w(
          "fate-extra hidden_objects: one or more patterns were not found; "
          "Remove Hidden Objects Early unavailable.");
      return;
    }
    const uint8_t* const hide_actor_level =
        pattern_scan::ResolveCall(text, hide_actor_and_visible_level + 0x5Eu);
    const uint8_t* const hide_map = spread_loading::state.hide_map_code;
    const uint8_t* const hide_map_actor =
        hide_map != nullptr ? pattern_scan::ResolveCall(text, hide_map + 0x1A5u) : nullptr;
    const uint8_t* const hidden_components =
        hide_map_actor != nullptr ? pattern_scan::ResolveCall(text, hide_map_actor + 0xEDu)
                                  : nullptr;
    if (hide_actor_level == nullptr || hidden_components == nullptr
        || !pattern_scan::MatchesAll(text, hide_actor_level, HIDE_ACTOR_LEVEL_CHECKS)
        || !pattern_scan::MatchesAll(text, hidden_components, HIDDEN_COMPONENTS_CHECKS)
        || !pattern_scan::MatchesAll(text, mark_end_of_frame, MARK_END_OF_FRAME_CHECKS)
        || !pattern_scan::MatchesAll(
               text, lighting_updates::state.rebuild_lighting_code, REBUILD_LIGHTING_SLOT_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra hidden_objects: field checks do not match; "
          "Remove Hidden Objects Early unavailable.");
      return;
    }
    state.hide_actor_and_visible_level = reinterpret_cast<HideActorAndVisibleLevel>(
        const_cast<uint8_t*>(hide_actor_and_visible_level));
    state.apply_render_changes =
        reinterpret_cast<ApplyRenderChanges>(const_cast<uint8_t*>(apply_render_changes));
    const uint8_t* const instanced_rebuild_component =
        pattern_scan::FindUniquePattern(
            text.begin, text.size, INSTANCED_REBUILD_COMPONENT_PATTERN);
    if (instanced_rebuild_component == nullptr) {
      renodx::utils::log::w(
          "fate-extra hidden_objects: instanced mesh rebuild pattern was not found; "
          "instanced mesh components stay with the game's end-of-tick pass.");
    } else {
      state.instanced_rebuild_component_code = instanced_rebuild_component;
    }
    const uint8_t* const hierarchical_instanced_rebuild_component =
        pattern_scan::FindUniquePattern(
            text.begin, text.size, HIERARCHICAL_INSTANCED_REBUILD_COMPONENT_PATTERN);
    if (hierarchical_instanced_rebuild_component == nullptr) {
      renodx::utils::log::w(
          "fate-extra hidden_objects: hierarchical instanced mesh rebuild pattern was not found; "
          "hierarchical instanced mesh components stay with the game's end-of-tick pass.");
    } else {
      state.hierarchical_instanced_rebuild_component_code =
          hierarchical_instanced_rebuild_component;
    }
  }

  if (state.hide_actor_and_visible_level == nullptr || state.apply_render_changes == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(
            &state.hide_actor_and_visible_level, &HookHideActorAndVisibleLevel),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.hide_actor_and_visible_level = nullptr;
    state.apply_render_changes = nullptr;
    state.instanced_rebuild_component_code = nullptr;
    state.hierarchical_instanced_rebuild_component_code = nullptr;
    state.device = nullptr;
    state.components.clear();
    renodx::utils::log::e("fate-extra hidden_objects: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.hide_actor_and_visible_level != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(
              &state.hide_actor_and_visible_level, &HookHideActorAndVisibleLevel),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra hidden_objects: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.components.clear();
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::hidden_objects
