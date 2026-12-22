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

namespace fate_extra::animation_values {

using namespace std::string_view_literals;

using ApplyCurves = void(__fastcall*)(uint8_t* component, const uint8_t* material_curves, const uint8_t* morph_curves);
using SetOnMaterials = void(__fastcall*)(uint8_t* component, uint64_t name, float value);
using SetValue = void(__fastcall*)(uint8_t* material, uint64_t name, float value);
using GetNumMaterials = int32_t(__fastcall*)(uint8_t* component);
using GetMaterial = uint8_t*(__fastcall*)(uint8_t* component, int32_t index);

inline constexpr int32_t MAX_CURVES = 1024;
inline constexpr std::size_t CURVE_STRIDE = 20u;
inline constexpr std::size_t ENTRY_STRIDE = 36u;

struct Curve {
  uint64_t name = 0u;
  float value = 0.f;
  uint32_t seen = 0u;
  bool differs = false;
};

struct State {
  ApplyCurves apply_curves = nullptr;
  SetOnMaterials set_on_materials = nullptr;
  SetValue set_value = nullptr;
  const uint8_t* get_materials = nullptr;
  const uint8_t* dynamic_material_class = nullptr;
  uint8_t* handled = nullptr;
  std::vector<Curve> curves;
  std::vector<int32_t> slots;
  std::vector<uint8_t*> materials;
  reshade::api::device* device = nullptr;
  bool installed = false;
#ifdef FATE_EXTRA_TRACY
  uint32_t depth = 0u;
  uint32_t handled_calls = 0u;
  uint64_t checked = 0u;
  uint64_t written = 0u;
  uint64_t meshes_handled = 0u;
  uint64_t meshes_left = 0u;
  int32_t longest_value_list = 0;
  int32_t most_curves = 0;
  uint64_t differences = 0u;
  bool difference_logged = false;
#endif
};
inline State state;

inline constexpr std::array<int, 36> APPLY_CURVES_PATTERN = {
    0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x55, 0x41,
    0x56, 0x41, 0x57, 0x48, 0x8B, 0xEC, 0x48, 0x83, 0xEC, 0x70, 0x4D, 0x8B,
    0xF0, 0x48, 0x8B, 0xF2, 0x48, 0x8B, 0xF9, 0x48, 0x85, 0xD2, 0x0F, 0x84,
};

inline constexpr std::array<int, 40> SET_ON_MATERIALS_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x6C, 0x24, 0x20, 0x48, 0x89, 0x54, 0x24,
    0x10, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x40, 0x0F, 0xB6, 0x81, 0x20, 0x05,
    0x00, 0x00, 0x48, 0x8B, 0xDA, 0x0F, 0x29, 0x74, 0x24, 0x30, 0x0F, 0x28,
};

inline constexpr std::array<int, 37> SET_VALUE_PATTERN = {
    0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0x54, 0x24, 0x20, 0x48, 0x8D, 0x54, 0x24,
    0x20, 0xC6, 0x44, 0x24, 0x28, 0x02, 0xC7, 0x44, 0x24, 0x2C, 0xFF, 0xFF, 0xFF,
    0xFF, 0xE8, -1, -1, -1, -1, 0x48, 0x83, 0xC4, 0x38, 0xC3,
};

inline constexpr std::array<int, 108> FIND_VALUE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x30,
    0x44, 0x8B, 0x0A, 0x48, 0x8D, 0x99, 0xE8, 0x00, 0x00, 0x00, 0x48, 0x63, 0x7B, 0x08, 0x45, 0x33, 0xF6, 0x44,
    0x8B, 0x52, 0x04, 0x48, 0x8B, 0xF2, 0x44, 0x8B, 0x5A, 0x0C, 0x48, 0x8B, 0xE9, 0x0F, 0xB6, 0x42, 0x08, 0x0F,
    0x29, 0x74, 0x24, 0x20, 0x0F, 0x28, 0xF2, 0x85, 0xFF, 0x7E, 0x28, 0x48, 0x8B, 0x13, 0x41, 0x8B, 0xCE, 0x44,
    0x39, 0x52, 0x04, 0x75, 0x10, 0x44, 0x39, 0x0A, 0x75, 0x0B, 0x44, 0x39, 0x5A, 0x0C, 0x75, 0x05, 0x38, 0x42,
    0x08, 0x74, 0x55, 0x48, 0xFF, 0xC1, 0x48, 0x83, 0xC2, 0x24, 0x48, 0x3B, 0xCF, 0x7C, 0xDE, 0x8D, 0x47, 0x01,
};

inline constexpr std::array<int, 40> GET_MATERIALS_PATTERN = {
    0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x33,
    0xF6, 0x48, 0x8B, 0xFA, 0x48, 0x89, 0x32, 0x4C, 0x8B, 0xF1, 0x48, 0x89, 0x72, 0x08,
    0x48, 0x8B, 0x01, 0xFF, 0x90, 0xD0, 0x06, 0x00, 0x00, 0x48, 0x63, 0xE8,
};

inline constexpr std::array<pattern_scan::ByteCheck, 3> SET_ON_MATERIALS_CHECKS = {{
    {.offset = 0x2Cu, .bytes = "\xA8\x01"sv},
    {.offset = 0x3Cu, .bytes = "\xFF\x90\x90\x08\x00\x00"sv},
    {.offset = 0x62u, .bytes = "\x48\x8B\x55\x10"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 1> GET_MATERIALS_CHECKS = {{
    {.offset = 0x8Fu, .bytes = "\xFF\x90\x78\x05\x00\x00"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 8> APPLY_CURVES_CHECKS = {{
    {.offset = 0x28u, .bytes = "\x8B\x42\x08"sv},
    {.offset = 0x2Bu, .bytes = "\x2B\x42\x34"sv},
    {.offset = 0x36u, .bytes = "\x44\x8B\x5A\x28"sv},
    {.offset = 0x3Au, .bytes = "\x4C\x8D\x52\x10"sv},
    {.offset = 0x66u, .bytes = "\x49\x8B\x42\x10"sv},
    {.offset = 0x123u, .bytes = "\x48\x8D\x0C\x80"sv},
    {.offset = 0x12Eu, .bytes = "\xF3\x0F\x10\x54\x8A\x08"sv},
    {.offset = 0x134u, .bytes = "\x48\x8B\x14\x8A"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 4> FIND_VALUE_CHECKS = {{
    {.offset = 0x8Eu, .bytes = "\xC7\x42\x0C\xFF\xFF\xFF\xFF"sv},
    {.offset = 0x9Bu, .bytes = "\xC6\x42\x08\x02"sv},
    {.offset = 0xB2u, .bytes = "\x0F\x2E\x72\x10"sv},
    {.offset = 0xC0u, .bytes = "\x0F\x11\x02"sv},
}};

inline uint32_t HashName(uint64_t name) {
  const uint32_t id = static_cast<uint32_t>(name);
  const uint32_t number = static_cast<uint32_t>(name >> 32);
  return ((id * 0x9E3779B1u) >> 16) ^ id ^ number;
}

inline bool WriteChangedValues(uint8_t* component, const uint8_t* curves) {
  if (options::skip_unchanged_animation_values == 0.f || !game_objects::IsGameThread()
      || component == nullptr || curves == nullptr || (component[0x520] & 1u) != 0u) {
    return false;
  }
  const uint8_t* elements = nullptr;
  int32_t slot_count = 0;
  int32_t bit_count = 0;
  int32_t free_count = 0;
  std::memcpy(&elements, curves, sizeof(elements));
  std::memcpy(&slot_count, curves + 0x08, sizeof(slot_count));
  std::memcpy(&bit_count, curves + 0x28, sizeof(bit_count));
  std::memcpy(&free_count, curves + 0x34, sizeof(free_count));
  const int32_t curve_count = slot_count - free_count;
  if (elements == nullptr || curve_count <= 0 || curve_count > MAX_CURVES
      || bit_count != slot_count) {
    return false;
  }

  const uint8_t* vtable = nullptr;
  std::memcpy(&vtable, component, sizeof(vtable));
  const uint8_t* get_materials_slot = nullptr;
  if (vtable != nullptr) {
    std::memcpy(&get_materials_slot, vtable + 0x890, sizeof(get_materials_slot));
  }
  if (state.get_materials == nullptr || get_materials_slot != state.get_materials) {
#ifdef FATE_EXTRA_TRACY
    ++state.meshes_left;
#endif
    return false;
  }

  if (state.dynamic_material_class == nullptr) {
    state.dynamic_material_class = static_cast<const uint8_t*>(
        game_objects::Find(L"/Script/Engine.MaterialInstanceDynamic"));
  }
  if (state.dynamic_material_class == nullptr) {
#ifdef FATE_EXTRA_TRACY
    ++state.meshes_left;
#endif
    return false;
  }

  GetNumMaterials get_num_materials = nullptr;
  GetMaterial get_material = nullptr;
  std::memcpy(&get_num_materials, vtable + 0x6D0, sizeof(get_num_materials));
  std::memcpy(&get_material, vtable + 0x578, sizeof(get_material));
  if (get_num_materials == nullptr || get_material == nullptr) {
#ifdef FATE_EXTRA_TRACY
    ++state.meshes_left;
#endif
    return false;
  }
  state.materials.clear();
  const int32_t material_count = get_num_materials(component);
  for (int32_t material_index = 0; material_index < material_count; ++material_index) {
    uint8_t* material = get_material(component, material_index);
    if (material == nullptr) continue;
    const uint8_t* material_class = nullptr;
    std::memcpy(&material_class, material + 0x10, sizeof(material_class));
    if (material_class != state.dynamic_material_class) {
#ifdef FATE_EXTRA_TRACY
      ++state.meshes_left;
#endif
      return false;
    }
    state.materials.push_back(material);
  }
  if (state.materials.empty()) {
#ifdef FATE_EXTRA_TRACY
    ++state.meshes_left;
#endif
    return false;
  }

  const uint32_t* heap_bits = nullptr;
  std::memcpy(&heap_bits, curves + 0x20, sizeof(heap_bits));
  const uint32_t* bits =
      heap_bits != nullptr ? heap_bits : reinterpret_cast<const uint32_t*>(curves + 0x10);
  state.curves.clear();
  for (int32_t slot = 0; slot < slot_count; ++slot) {
    if ((bits[slot >> 5] & (1u << (slot & 31))) == 0u) continue;
    const uint8_t* const element =
        elements + static_cast<std::size_t>(slot) * CURVE_STRIDE;
    Curve curve;
    std::memcpy(&curve.name, element, sizeof(curve.name));
    std::memcpy(&curve.value, element + 8, sizeof(curve.value));
    state.curves.push_back(curve);
  }
  if (static_cast<int32_t>(state.curves.size()) != curve_count) {
#ifdef FATE_EXTRA_TRACY
    ++state.meshes_left;
#endif
    return false;
  }
#ifdef FATE_EXTRA_TRACY
  if (curve_count > state.most_curves) state.most_curves = curve_count;
#endif

  const uint32_t table_size = std::bit_ceil(static_cast<uint32_t>(curve_count) * 2u);
  state.slots.assign(table_size, -1);
  const uint32_t mask = table_size - 1u;
  for (int32_t curve_index = 0; curve_index < curve_count; ++curve_index) {
    uint32_t slot = HashName(state.curves[curve_index].name) & mask;
    while (state.slots[slot] != -1) {
      slot = (slot + 1u) & mask;
    }
    state.slots[slot] = curve_index;
  }

  uint32_t pass = 0u;
  for (uint8_t* material : state.materials) {
    ++pass;
    const uint8_t* entries = nullptr;
    int32_t entry_count = 0;
    std::memcpy(&entries, material + 0xE8, sizeof(entries));
    std::memcpy(&entry_count, material + 0xF0, sizeof(entry_count));
#ifdef FATE_EXTRA_TRACY
    if (entry_count > state.longest_value_list) state.longest_value_list = entry_count;
#endif
    int32_t found = 0;
    bool any = false;
    for (int32_t entry_index = 0;
         entries != nullptr && entry_index < entry_count && found < curve_count;
         ++entry_index) {
      const uint8_t* const entry =
          entries + static_cast<std::size_t>(entry_index) * ENTRY_STRIDE;
      if (entry[8] != 2u) continue;
      int32_t index = 0;
      std::memcpy(&index, entry + 0x0C, sizeof(index));
      if (index != -1) continue;
      uint64_t name = 0u;
      std::memcpy(&name, entry, sizeof(name));
      uint32_t slot = HashName(name) & mask;
      int32_t curve_index = -1;
      while (state.slots[slot] != -1) {
        const int32_t candidate = state.slots[slot];
        if (state.curves[candidate].name == name) {
          curve_index = candidate;
          break;
        }
        slot = (slot + 1u) & mask;
      }
      if (curve_index < 0) continue;
      Curve& curve = state.curves[curve_index];
      if (curve.seen == pass) continue;
      curve.seen = pass;
      ++found;
      float old_value = 0.f;
      std::memcpy(&old_value, entry + 0x10, sizeof(old_value));
      const bool differs = old_value < curve.value || old_value > curve.value;
      curve.differs = differs;
      any = any || differs;
    }
    if (any || found < curve_count) {
      for (const Curve& curve : state.curves) {
        if (curve.seen != pass || curve.differs) {
          state.set_value(material, curve.name, curve.value);
#ifdef FATE_EXTRA_TRACY
          ++state.written;
#endif
        }
      }
    }
  }
#ifdef FATE_EXTRA_TRACY
  state.checked += static_cast<uint64_t>(state.curves.size())
                  * static_cast<uint64_t>(state.materials.size());
  ++state.meshes_handled;
#endif
  return true;
}

inline void __fastcall HookSetOnMaterials(uint8_t* component, uint64_t name, float value) {
  // The thread check comes first: other threads must not read state.handled.
  if (game_objects::IsGameThread() && component != nullptr && component == state.handled) return;
  state.set_on_materials(component, name, value);
}

inline void __fastcall HookApplyCurves(
    uint8_t* component, const uint8_t* material_curves, const uint8_t* morph_curves) {
  const auto apply = [&]() {
    if (!WriteChangedValues(component, material_curves)) {
      state.apply_curves(component, material_curves, morph_curves);
      return;
    }
    struct HandledGuard {
      uint8_t* previous = nullptr;
      ~HandledGuard() { state.handled = previous; }
    };
    const HandledGuard guard{.previous = state.handled};
    state.handled = component;
    state.apply_curves(component, material_curves, morph_curves);
#ifdef FATE_EXTRA_TRACY
    if (++state.handled_calls % 64u == 0u) {
      const uint8_t* vtable = nullptr;
      std::memcpy(&vtable, component, sizeof(vtable));
      GetNumMaterials get_num_materials = nullptr;
      GetMaterial get_material = nullptr;
      if (vtable != nullptr) {
        std::memcpy(&get_num_materials, vtable + 0x6D0, sizeof(get_num_materials));
        std::memcpy(&get_material, vtable + 0x578, sizeof(get_material));
      }
      if (get_num_materials != nullptr && get_material != nullptr) {
        state.materials.clear();
        const int32_t material_count = get_num_materials(component);
        for (int32_t material_index = 0; material_index < material_count; ++material_index) {
          uint8_t* material = get_material(component, material_index);
          if (material != nullptr) state.materials.push_back(material);
        }
      }
      const uint8_t* elements = nullptr;
      int32_t slot_count = 0;
      int32_t bit_count = 0;
      int32_t free_count = 0;
      if (material_curves != nullptr) {
        std::memcpy(&elements, material_curves, sizeof(elements));
        std::memcpy(&slot_count, material_curves + 0x08, sizeof(slot_count));
        std::memcpy(&bit_count, material_curves + 0x28, sizeof(bit_count));
        std::memcpy(&free_count, material_curves + 0x34, sizeof(free_count));
      }
      const int32_t curve_count = slot_count - free_count;
      state.curves.clear();
      const uint32_t* heap_bits = nullptr;
      if (material_curves != nullptr) {
        std::memcpy(&heap_bits, material_curves + 0x20, sizeof(heap_bits));
      }
      const uint32_t* bits = material_curves == nullptr
                                 ? nullptr
                                 : (heap_bits != nullptr
                                        ? heap_bits
                                        : reinterpret_cast<const uint32_t*>(material_curves + 0x10));
      if (elements != nullptr && bits != nullptr && curve_count > 0
          && curve_count <= MAX_CURVES && bit_count == slot_count) {
        for (int32_t slot = 0; slot < slot_count; ++slot) {
          if ((bits[slot >> 5] & (1u << (slot & 31))) == 0u) continue;
          const uint8_t* const element =
              elements + static_cast<std::size_t>(slot) * CURVE_STRIDE;
          Curve curve;
          std::memcpy(&curve.name, element, sizeof(curve.name));
          std::memcpy(&curve.value, element + 8, sizeof(curve.value));
          state.curves.push_back(curve);
        }
      }
      for (const uint8_t* material : state.materials) {
        for (const Curve& curve : state.curves) {
          const uint8_t* entries = nullptr;
          int32_t entry_count = 0;
          std::memcpy(&entries, material + 0xE8, sizeof(entries));
          std::memcpy(&entry_count, material + 0xF0, sizeof(entry_count));
          bool found = false;
          float old_value = 0.f;
          for (int32_t entry_index = 0; entries != nullptr && entry_index < entry_count;
               ++entry_index) {
            const uint8_t* const entry =
                entries + static_cast<std::size_t>(entry_index) * ENTRY_STRIDE;
            if (entry[8] != 2u) continue;
            int32_t index = 0;
            std::memcpy(&index, entry + 0x0C, sizeof(index));
            if (index != -1) continue;
            uint64_t name = 0u;
            std::memcpy(&name, entry, sizeof(name));
            if (name != curve.name) continue;
            std::memcpy(&old_value, entry + 0x10, sizeof(old_value));
            found = true;
            break;
          }
          if (found && !(old_value < curve.value || old_value > curve.value)) continue;
          ++state.differences;
          if (!state.difference_logged) {
            state.difference_logged = true;
            const std::string name_text = game_objects::NameText(&curve.name);
            renodx::utils::log::w(std::format(
                "fate-extra animation_values: curve {} still differs on component 0x{:x} after apply",
                name_text, reinterpret_cast<uintptr_t>(component)));
          }
        }
      }
    }
#endif
  };
#ifdef FATE_EXTRA_TRACY
  const bool outermost = state.depth == 0u;
  ++state.depth;
  struct DepthGuard {
    uint32_t* depth = nullptr;
    ~DepthGuard() { --*depth; }
  };
  const DepthGuard depth_guard{.depth = &state.depth};
  if (outermost) {
    ZoneScopedN("Apply animation values");
    apply();
  } else {
    apply();
  }
#else
  apply();
#endif
}

#ifdef FATE_EXTRA_TRACY
inline void OnGameTick() {
  TracyPlot("Animation values checked", static_cast<int64_t>(state.checked));
  TracyPlot("Animation values written", static_cast<int64_t>(state.written));
  TracyPlot("Animation meshes handled", static_cast<int64_t>(state.meshes_handled));
  TracyPlot("Animation meshes left to the game", static_cast<int64_t>(state.meshes_left));
  TracyPlot("Animation longest value list", static_cast<int64_t>(state.longest_value_list));
  TracyPlot("Animation most curves", static_cast<int64_t>(state.most_curves));
  TracyPlot("Animation value differences", static_cast<int64_t>(state.differences));
  state.checked = 0u;
  state.written = 0u;
  state.meshes_handled = 0u;
  state.meshes_left = 0u;
  state.longest_value_list = 0;
  state.most_curves = 0;
}
#endif

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;
  if (!game_objects::Initialize()) {
    renodx::utils::log::w(
        "fate-extra animation_values: game objects unavailable; "
        "Skip Unchanged Animation Values unavailable.");
    return;
  }

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra animation_values: main module .text section is unavailable; "
          "Skip Unchanged Animation Values unavailable.");
      return;
    }
    const uint8_t* const apply_curves =
        pattern_scan::FindUniquePattern(text.begin, text.size, APPLY_CURVES_PATTERN);
    const uint8_t* const set_on_materials =
        pattern_scan::FindUniquePattern(text.begin, text.size, SET_ON_MATERIALS_PATTERN);
    const uint8_t* const set_value =
        pattern_scan::FindUniquePattern(text.begin, text.size, SET_VALUE_PATTERN);
    const uint8_t* const find_value =
        pattern_scan::FindUniquePattern(text.begin, text.size, FIND_VALUE_PATTERN);
    const uint8_t* const get_materials =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_MATERIALS_PATTERN);
    if (apply_curves == nullptr || set_on_materials == nullptr || set_value == nullptr
        || find_value == nullptr || get_materials == nullptr) {
      renodx::utils::log::w(
          "fate-extra animation_values: one or more patterns were not found; "
          "Skip Unchanged Animation Values unavailable.");
      return;
    }
    const bool call_table_ok =
        pattern_scan::ResolveCall(text, apply_curves + 0x13B) == set_on_materials
        && pattern_scan::ResolveCall(text, set_on_materials + 0x9A) == set_value
        && pattern_scan::ResolveCall(text, set_on_materials + 0x1E8) == set_value
        && pattern_scan::ResolveCall(text, set_value + 0x1B) == find_value;
    if (!call_table_ok
        || !pattern_scan::MatchesAll(text, set_on_materials, SET_ON_MATERIALS_CHECKS)
        || !pattern_scan::MatchesAll(text, get_materials, GET_MATERIALS_CHECKS)
        || !pattern_scan::MatchesAll(text, apply_curves, APPLY_CURVES_CHECKS)
        || !pattern_scan::MatchesAll(text, find_value, FIND_VALUE_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra animation_values: animation value checks do not match; "
          "Skip Unchanged Animation Values unavailable.");
      return;
    }
    state.apply_curves =
        reinterpret_cast<ApplyCurves>(const_cast<uint8_t*>(apply_curves));
    state.set_on_materials =
        reinterpret_cast<SetOnMaterials>(const_cast<uint8_t*>(set_on_materials));
    state.set_value = reinterpret_cast<SetValue>(const_cast<uint8_t*>(set_value));
    state.get_materials = get_materials;
  }

  if (state.apply_curves == nullptr || state.set_on_materials == nullptr
      || state.set_value == nullptr || state.get_materials == nullptr) {
    return;
  }
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.apply_curves, &HookApplyCurves),
        renodx::utils::detour::Function(&state.set_on_materials, &HookSetOnMaterials),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.apply_curves = nullptr;
    state.set_on_materials = nullptr;
    state.set_value = nullptr;
    state.get_materials = nullptr;
    state.dynamic_material_class = nullptr;
    state.handled = nullptr;
    state.device = nullptr;
    renodx::utils::log::e(
        "fate-extra animation_values: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.apply_curves != nullptr && state.set_on_materials != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.apply_curves, &HookApplyCurves),
          renodx::utils::detour::Function(&state.set_on_materials, &HookSetOnMaterials),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e(
        "fate-extra animation_values: hook removal failed: ", error.what());
    return;
  }
  state.dynamic_material_class = nullptr;
  state.handled = nullptr;
  state.curves.clear();
  state.slots.clear();
  state.materials.clear();
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::animation_values
