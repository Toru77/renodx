#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>
#include <string_view>

#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./cutscene_state.hpp"
#include "./game_objects.hpp"
#include "./material_copies.hpp"
#include "./options.hpp"
#include "./outline_fade_curve.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::outline_fade {

using namespace std::string_view_literals;

using ScalabilityFn = void*(__fastcall*)();
using SetCullDistanceFn = void(__fastcall*)(uint8_t* component, float distance);
using CollectionSetScalarFn = bool(__fastcall*)(void* instance, uint64_t name, float value);
using WorldGetCollectionFn = void*(__fastcall*)(void* world, void* collection);
using MaterialSetScalarFn = void(__fastcall*)(void* instance, uint64_t name, float value);

inline constexpr std::size_t LD_MAX_DRAW_DISTANCE_OFFSET = 0x2B0u;
inline constexpr std::size_t WORLD_OFFSET = 0xA8u;
inline constexpr std::size_t CLASS_OFFSET = 0x10u;
inline constexpr std::size_t OBJECT_NAME_OFFSET = 0x18u;
inline constexpr std::size_t OBJECT_INDEX_OFFSET = 0x0Cu;
inline constexpr std::size_t SCALABILITY_SCALE_OFFSET = 0x18u;
inline constexpr std::size_t COLLECTION_ARRAY_OFFSET = 0x38u;
inline constexpr std::size_t COLLECTION_ENTRY_STRIDE = 0x1Cu;
inline constexpr std::size_t COLLECTION_VALUE_OFFSET = 0x18u;
inline constexpr std::size_t STRUCT_PROPERTY_LIST_OFFSET = 0x50u;
inline constexpr std::size_t PROPERTY_NEXT_OFFSET = 0x20u;
inline constexpr std::size_t PROPERTY_NAME_OFFSET = 0x28u;
inline constexpr std::size_t PROPERTY_OFFSET_OFFSET = 0x4Cu;
inline constexpr int32_t MAX_ARRAY_COUNT = 4096;
inline constexpr std::size_t MAX_TRACKED_COMPONENTS = 1024u;
inline constexpr std::size_t MAX_CHANGED_INSTANCES = 1024u;
inline constexpr std::size_t MAX_PARENT_FITS = 128u;

// clang-format off
inline constexpr std::array<int, 56> LIMIT_SITE_PATTERN = {
    0xE8, -1, -1, -1, -1, 0xF3, 0x0F, 0x5E, 0x70, 0x18, 0x48, 0x8B, 0x05, -1, -1, -1,
    -1, 0x80, 0x38, 0x00, 0x74, 0x22, 0x49, 0x8B, 0xCE, 0xE8, -1, -1, -1, -1, 0x84, 0xC0,
    0x75, 0x06, 0x38, 0x44, 0x24, 0x30, 0x74, 0x05, 0x45, 0x84, 0xED, 0x74, 0x0B, 0x0F,
    0x28, 0xCE, 0x48, 0x8B, 0xCE, 0xE8, -1, -1, -1, -1,
};
inline constexpr std::array<int, 40> COLLECTION_SET_SCALAR_PATTERN = {
    0xF3, 0x0F, 0x11, 0x54, 0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10, 0x53, 0x55, 0x56, 0x48, 0x83,
    0xEC, 0x40, 0x48, 0x8B, 0x41, 0x30, 0x48, 0x8B, 0xDA, 0x0F, 0x29, 0x74, 0x24, 0x30, 0x48, 0x8B,
    0xF1, 0x0F, 0x28, 0xF2, 0x48, 0x63, 0x50, 0x40,
};
inline constexpr std::array<int, 21> WORLD_GET_COLLECTION_PATTERN = {
    0x48, 0x63, 0x81, 0x90, 0x01, 0x00, 0x00, 0x45, 0x33, 0xC0, 0x85, 0xC0, 0x7E, -1, 0x4C, 0x8B,
    0x89, 0x88, 0x01, 0x00, 0x00,
};
inline constexpr std::array<int, 28> MATERIAL_SET_SCALAR_PATTERN = {
    0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0x54, 0x24, 0x20, 0x48, 0x8D, 0x54, 0x24, 0x20, 0xC6, 0x44,
    0x24, 0x28, 0x02, 0xC7, 0x44, 0x24, 0x2C, 0xFF, 0xFF, 0xFF, 0xFF, 0xE8,
};
// clang-format on

inline constexpr std::array<pattern_scan::ByteCheck, 2> SET_CULL_DISTANCE_CHECKS = {{
    {.offset = 0x15u, .bytes = "\xF3\x0F\x10\x99\xB0\x02\x00\x00"sv},
    {.offset = 0x80u, .bytes = "\x48\x8B\x83\xA8\x00\x00\x00"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 2> COLLECTION_SET_SCALAR_CHECKS = {{
    {.offset = 0x37u, .bytes = "\x48\x39\x18"sv},
    {.offset = 0x3Fu, .bytes = "\x48\x83\xC0\x1C"sv},
}};
inline constexpr std::array<pattern_scan::ByteCheck, 3> MATERIAL_INFO_SETTER_CHECKS = {{
    {.offset = 0x15u, .bytes = "\x48\x8D\x99\xE8\x00\x00\x00"sv},
    {.offset = 0x60u, .bytes = "\x48\x83\xC2\x24"sv},
    {.offset = 0xB2u, .bytes = "\x0F\x2E\x72\x10"sv},
}};

struct TrackedComponent {
  uint8_t* component = nullptr;
  int32_t index = 0;
  int32_t serial = 0;
  uint64_t name = 0u;
};

struct ChangedInstance {
  const uint8_t* object = nullptr;
  int32_t index = 0;
  int32_t serial = 0;
  uint64_t name = 0u;
  uint64_t seen = 0u;
};

struct ParentFit {
  const uint8_t* parent = nullptr;
  uint64_t seen_pass = 0u;
  bool has_values = false;
  bool fit_valid = false;
  std::array<float, 6> originals = {};
  float limit = 0.f;
  std::array<float, 6> fitted = {};
};

struct State {
  ScalabilityFn scalability = nullptr;
  SetCullDistanceFn set_cull_distance = nullptr;
  CollectionSetScalarFn collection_set_scalar = nullptr;
  WorldGetCollectionFn world_get_collection = nullptr;
  MaterialSetScalarFn material_set_scalar = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool part2_setter_ready = false;
  bool part2_checked = false;
  bool part2_available = false;
  std::size_t override_materials_offset = 0u;
  std::array<uint64_t, 6> scalar_names = {};
  uint64_t dynamic_class_name = 0u;
  uint64_t constant_class_name = 0u;
  std::array<TrackedComponent, MAX_TRACKED_COMPONENTS> components = {};
  std::size_t component_count = 0u;
  bool dirty = false;
  uint64_t tick = 0u;
  bool last_option = false;
  bool last_cutscene = false;
  bool warned_values = false;
  bool have_fit = false;
  float fit_limit = 0.f;
  std::array<float, 6> fit_originals = {};
  OutlineCurve fitted_curve = {};
  float last_logged_limit = 0.f;
  uint64_t pass_serial = 0u;
  std::array<ChangedInstance, MAX_CHANGED_INSTANCES> changed = {};
  std::size_t changed_count = 0u;
  std::array<ParentFit, MAX_PARENT_FITS> parent_fits = {};
  std::size_t parent_fit_count = 0u;
  std::size_t parent_fit_next = 0u;
};
inline State state;

inline bool IsAliveNamed(const uint8_t* object, int32_t index, int32_t serial, uint64_t name) {
  return game_objects::IsAlive(object, index, serial)
         && material_copies::ReadAt<uint64_t>(object, OBJECT_NAME_OFFSET) == name;
}

inline OutlineCurve ToCurve(const std::array<float, 6>& values) {
  return OutlineCurve{
      .near_distance = values[0],
      .focus_distance = values[1],
      .far_distance = values[2],
      .near_size = values[3],
      .focus_size = values[4],
      .far_size = values[5],
  };
}

inline std::array<float, 6> FromCurve(const OutlineCurve& curve) {
  return std::array<float, 6>{
      curve.near_distance,
      curve.focus_distance,
      curve.far_distance,
      curve.near_size,
      curve.focus_size,
      curve.far_size,
  };
}

inline bool ReadScalarValues(
    const uint8_t* object, std::size_t array_offset, std::size_t entry_stride, std::size_t value_offset,
    std::array<float, 6>* values) {
  const uint8_t* entries = material_copies::ReadAt<const uint8_t*>(object, array_offset);
  const int32_t count =
      material_copies::ReadAt<int32_t>(object, array_offset + material_copies::ARRAY_COUNT_OFFSET);
  if (count < 0 || count > MAX_ARRAY_COUNT) return false;
  if (count > 0 && entries == nullptr) return false;
  bool found[6] = {};
  for (int32_t i = 0; i < count; ++i) {
    const uint8_t* entry = entries + static_cast<std::size_t>(i) * entry_stride;
    const uint64_t name = material_copies::ReadAt<uint64_t>(entry, 0u);
    for (std::size_t k = 0u; k < 6u; ++k) {
      if (name != state.scalar_names[k]) continue;
      (*values)[k] = material_copies::ReadAt<float>(entry, value_offset);
      found[k] = true;
    }
  }
  for (std::size_t k = 0u; k < 6u; ++k) {
    if (!found[k] || !std::isfinite((*values)[k])) return false;
  }
  const OutlineCurve curve = ToCurve(*values);
  if (curve.near_size < 0.f || curve.near_size > 10.f || curve.focus_size < 0.f
      || curve.focus_size > 10.f || curve.far_size < 0.f || curve.far_size > 10.f) {
    return false;
  }
  return curve.focus_distance > 0.f && curve.far_distance > curve.focus_distance;
}

inline void __fastcall HookSetCullDistance(uint8_t* component, float distance) {
  state.set_cull_distance(component, distance);
  if (!game_objects::IsGameThread() || component == nullptr) return;
  const std::string name = game_objects::ObjectName(component);
  if (name.empty() || name.find("Outline") == std::string::npos) return;
  const uint64_t object_name = material_copies::ReadAt<uint64_t>(component, OBJECT_NAME_OFFSET);
  const int32_t index = material_copies::ReadAt<int32_t>(component, OBJECT_INDEX_OFFSET);
  int32_t serial = 0;
  if (const uint8_t* item = game_objects::GetItemByIndex(index); item != nullptr) {
    serial = material_copies::ReadAt<int32_t>(item, 0x10u);
  }
  for (std::size_t i = 0u; i < state.component_count; ++i) {
    TrackedComponent& entry = state.components[i];
    if (entry.component != component) continue;
    if (entry.index != index || entry.serial != serial || entry.name != object_name) {
      entry.index = index;
      entry.serial = serial;
      entry.name = object_name;
      state.dirty = true;
    }
    return;
  }
  if (state.component_count >= MAX_TRACKED_COMPONENTS) return;
  state.components[state.component_count++] = {
      .component = component,
      .index = index,
      .serial = serial,
      .name = object_name,
  };
  state.dirty = true;
}

inline void ProcessMaterials(std::size_t live_count, float limit, bool fade_in_use) {
  if (!state.part2_checked) {
    if (live_count == 0u) return;
    state.part2_checked = true;
    if (state.part2_setter_ready) {
      const auto find_property_offset = [](const uint8_t* class_object, std::string_view wanted,
                                           int32_t* offset) {
        if (class_object == nullptr || offset == nullptr) return false;
        const uint8_t* property =
            material_copies::ReadAt<const uint8_t*>(class_object, STRUCT_PROPERTY_LIST_OFFSET);
        for (int32_t i = 0; property != nullptr && i < MAX_ARRAY_COUNT; ++i) {
          if (std::string_view(game_objects::NameText(property + PROPERTY_NAME_OFFSET)) == wanted) {
            *offset = material_copies::ReadAt<int32_t>(property, PROPERTY_OFFSET_OFFSET);
            return true;
          }
          property = material_copies::ReadAt<const uint8_t*>(property, PROPERTY_NEXT_OFFSET);
        }
        return false;
      };
      const uint8_t* const mesh_component =
          static_cast<const uint8_t*>(game_objects::Find(L"/Script/Engine.MeshComponent"));
      const uint8_t* const primitive_component =
          static_cast<const uint8_t*>(game_objects::Find(L"/Script/Engine.PrimitiveComponent"));
      int32_t override_materials = 0;
      int32_t max_draw_distance = 0;
      if (find_property_offset(mesh_component, "OverrideMaterials", &override_materials)
          && override_materials >= 0x100 && override_materials <= 0x2000
          && find_property_offset(primitive_component, "LDMaxDrawDistance", &max_draw_distance)
          && max_draw_distance == 0x2B0) {
        state.override_materials_offset = static_cast<std::size_t>(override_materials);
        state.part2_available = true;
      }
    }
    if (!state.part2_available) {
      renodx::utils::log::w(
          "fate-extra outline_fade: material setter or property check failed; "
          "Fade Character Outlines per-material fade unavailable.");
      return;
    }
  }
  if (!state.part2_available || state.material_set_scalar == nullptr) return;

  const auto has_class_name = [](const uint8_t* object, uint64_t class_name) {
    if (object == nullptr) return false;
    const uint8_t* object_class = material_copies::ReadAt<const uint8_t*>(object, CLASS_OFFSET);
    return object_class != nullptr
           && material_copies::ReadAt<uint64_t>(object_class, OBJECT_NAME_OFFSET) == class_name;
  };
  const auto restore_instance = [&](ChangedInstance& entry) {
    if (!IsAliveNamed(entry.object, entry.index, entry.serial, entry.name)) return;
    const uint8_t* parent =
        material_copies::ReadAt<const uint8_t*>(entry.object, material_copies::PARENT_OFFSET);
    std::array<float, 6> parent_values = {};
    if (parent == nullptr || !game_objects::IsUsable(parent)
        || !has_class_name(parent, state.constant_class_name)
        || !ReadScalarValues(
            parent, material_copies::ARRAY_OFFSETS[0],
            static_cast<std::size_t>(material_copies::ENTRY_SIZES[0]),
            material_copies::INFO_VALUE_OFFSET, &parent_values)) {
      return;
    }
    for (std::size_t k = 0u; k < 6u; ++k) {
      state.material_set_scalar(
          const_cast<uint8_t*>(entry.object), state.scalar_names[k], parent_values[k]);
    }
  };

  if (!fade_in_use) {
    for (std::size_t i = 0u; i < state.changed_count; ++i) {
      restore_instance(state.changed[i]);
    }
    state.changed_count = 0u;
    return;
  }

  ++state.pass_serial;
  for (std::size_t component_index = 0u; component_index < live_count; ++component_index) {
    const uint8_t* component = state.components[component_index].component;
    const uint8_t* materials =
        material_copies::ReadAt<const uint8_t*>(component, state.override_materials_offset);
    const int32_t material_count = material_copies::ReadAt<int32_t>(
        component, state.override_materials_offset + material_copies::ARRAY_COUNT_OFFSET);
    if (material_count <= 0 || material_count > MAX_ARRAY_COUNT || materials == nullptr) continue;
    for (int32_t i = 0; i < material_count; ++i) {
      const uint8_t* material = material_copies::ReadAt<const uint8_t*>(
          materials, static_cast<std::size_t>(i) * sizeof(void*));
      if (material == nullptr || !game_objects::IsUsable(material)
          || !has_class_name(material, state.dynamic_class_name)) {
        continue;
      }
      const uint8_t* parent =
          material_copies::ReadAt<const uint8_t*>(material, material_copies::PARENT_OFFSET);
      if (parent == nullptr || !game_objects::IsUsable(parent)
          || !has_class_name(parent, state.constant_class_name)) {
        continue;
      }
      ParentFit* fit = nullptr;
      for (std::size_t f = 0u; f < state.parent_fit_count; ++f) {
        if (state.parent_fits[f].parent == parent) {
          fit = &state.parent_fits[f];
          break;
        }
      }
      if (fit == nullptr) {
        if (state.parent_fit_count < MAX_PARENT_FITS) {
          fit = &state.parent_fits[state.parent_fit_count++];
        } else {
          fit = &state.parent_fits[state.parent_fit_next];
          state.parent_fit_next = (state.parent_fit_next + 1u) % MAX_PARENT_FITS;
        }
        *fit = {};
        fit->parent = parent;
      }
      if (fit->seen_pass != state.pass_serial) {
        fit->seen_pass = state.pass_serial;
        std::array<float, 6> parent_values = {};
        fit->has_values = ReadScalarValues(
            parent, material_copies::ARRAY_OFFSETS[0],
            static_cast<std::size_t>(material_copies::ENTRY_SIZES[0]),
            material_copies::INFO_VALUE_OFFSET, &parent_values);
        if (fit->has_values) {
          if (!fit->fit_valid || fit->limit != limit || fit->originals != parent_values) {
            fit->originals = parent_values;
            fit->limit = limit;
            fit->fitted = FromCurve(FitCurve(ToCurve(parent_values), limit).curve);
            fit->fit_valid = true;
          }
        } else {
          fit->fit_valid = false;
        }
      }
      if (!fit->has_values) continue;
      const std::array<float, 6> fitted_values = fit->fitted;
      const uint64_t material_name =
          material_copies::ReadAt<uint64_t>(material, OBJECT_NAME_OFFSET);
      std::size_t changed_index = state.changed_count;
      for (std::size_t c = 0u; c < state.changed_count; ++c) {
        if (state.changed[c].object != material) continue;
        changed_index = c;
        break;
      }
      const int32_t object_index =
          material_copies::ReadAt<int32_t>(material, OBJECT_INDEX_OFFSET);
      const uint8_t* item = game_objects::GetItemByIndex(object_index);
      if (item == nullptr) continue;
      const int32_t object_serial = material_copies::ReadAt<int32_t>(item, 0x10u);
      if (changed_index == state.changed_count) {
        if (state.changed_count >= MAX_CHANGED_INSTANCES) continue;
        state.changed[state.changed_count++] = {
            .object = material,
            .index = object_index,
            .serial = object_serial,
            .name = material_name,
            .seen = state.pass_serial,
        };
      } else {
        ChangedInstance& entry = state.changed[changed_index];
        entry.index = object_index;
        entry.serial = object_serial;
        entry.name = material_name;
        entry.seen = state.pass_serial;
      }
      for (std::size_t k = 0u; k < 6u; ++k) {
        state.material_set_scalar(
            const_cast<uint8_t*>(material), state.scalar_names[k], fitted_values[k]);
      }
    }
  }
  for (std::size_t i = 0u; i < state.changed_count;) {
    if (state.changed[i].seen == state.pass_serial) {
      ++i;
      continue;
    }
    restore_instance(state.changed[i]);
    state.changed[i] = state.changed[--state.changed_count];
  }
}

inline void OnGameTick() {
  if (!state.installed) return;
  ++state.tick;
  const bool option_on = options::fade_outlines != 0.f;
  const bool cutscene = cutscene_state::state.active;
  if (!state.dirty && option_on == state.last_option && cutscene == state.last_cutscene
      && (state.tick % 30u) != 0u) {
    return;
  }
  state.dirty = false;
  state.last_option = option_on;
  state.last_cutscene = cutscene;
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Fade character outlines");
#endif

  for (std::size_t i = 0u; i < state.component_count;) {
    const TrackedComponent& entry = state.components[i];
    if (IsAliveNamed(entry.component, entry.index, entry.serial, entry.name)) {
      ++i;
    } else {
      state.components[i] = state.components[--state.component_count];
    }
  }
  const std::size_t live_count = state.component_count;
#ifdef FATE_EXTRA_TRACY
  const auto plot = [&](float limit_value) {
    if (!TracyIsConnected) return;
    TracyPlot("Outline fade limit (m)", static_cast<double>(limit_value));
    TracyPlot("Outline meshes", static_cast<int64_t>(live_count));
  };
#endif

  bool limit_valid = live_count > 0u;
  float limit = 0.f;
  if (limit_valid) {
    const void* scalability = state.scalability != nullptr ? state.scalability() : nullptr;
    float scale = 0.f;
    if (scalability != nullptr) {
      scale = material_copies::ReadAt<float>(scalability, SCALABILITY_SCALE_OFFSET);
    }
    if (scalability == nullptr || !std::isfinite(scale)) {
      limit_valid = false;
    }
    for (std::size_t i = 0u; i < live_count && limit_valid; ++i) {
      const float max_draw_distance =
          material_copies::ReadAt<float>(state.components[i].component, LD_MAX_DRAW_DISTANCE_OFFSET);
      const float component_limit = max_draw_distance * scale / 100.f;
      if (!(component_limit > 0.f) || !std::isfinite(component_limit)) {
        limit_valid = false;
        break;
      }
      if (component_limit > limit) limit = component_limit;
    }
    if (limit_valid && !(limit >= 1.f && limit <= 1000.f)) limit_valid = false;
  }

  static const std::wstring collection_path =
      L"/Game/Record/Character/Common/MaterialParameterCollection/"
      L"MPC_CharaCommonAndDissolve.MPC_CharaCommonAndDissolve";
  const uint8_t* collection = static_cast<const uint8_t*>(game_objects::Find(collection_path));
  if (collection == nullptr) {
#ifdef FATE_EXTRA_TRACY
    plot(0.f);
#endif
    return;
  }

  std::array<float, 6> originals = {};
  if (!ReadScalarValues(
          collection, COLLECTION_ARRAY_OFFSET, COLLECTION_ENTRY_STRIDE, COLLECTION_VALUE_OFFSET,
          &originals)) {
    if (!state.warned_values) {
      state.warned_values = true;
      renodx::utils::log::w(
          "fate-extra outline_fade: MPC_CharaCommonAndDissolve scalar values are missing or "
          "invalid; Fade Character Outlines not applied.");
    }
#ifdef FATE_EXTRA_TRACY
    plot(0.f);
#endif
    return;
  }

  const bool fade_in_use = option_on && !cutscene && limit_valid;
  std::array<float, 6> values_to_use = originals;
  if (fade_in_use) {
    bool changed = !state.have_fit || state.fit_limit != limit;
    if (!changed) {
      for (std::size_t k = 0u; k < 6u; ++k) {
        if (state.fit_originals[k] != originals[k]) {
          changed = true;
          break;
        }
      }
    }
    if (changed) {
      const CurveFit fit = FitCurve(ToCurve(originals), limit);
      state.fitted_curve = fit.curve;
      state.fit_limit = limit;
      state.fit_originals = originals;
      state.have_fit = true;
    }
    values_to_use = FromCurve(state.fitted_curve);
  }

  const uint8_t* world = nullptr;
  for (std::size_t i = 0u; i < live_count; ++i) {
    const uint8_t* component_world =
        material_copies::ReadAt<const uint8_t*>(state.components[i].component, WORLD_OFFSET);
    if (component_world != nullptr) {
      world = component_world;
      break;
    }
  }
  if (world != nullptr && state.world_get_collection != nullptr
      && state.collection_set_scalar != nullptr) {
    void* const instance = state.world_get_collection(
        const_cast<uint8_t*>(world), const_cast<uint8_t*>(collection));
    if (instance != nullptr) {
      for (std::size_t k = 0u; k < 6u; ++k) {
        state.collection_set_scalar(instance, state.scalar_names[k], values_to_use[k]);
      }
    }
  }

  if (fade_in_use && limit != state.last_logged_limit) {
    state.last_logged_limit = limit;
    renodx::utils::log::i(std::format(
        "fate-extra outline_fade: outlines end at {:.1f} m; fade starts at {:.1f} m.", limit,
        0.7f * limit));
  }

  ProcessMaterials(live_count, limit, fade_in_use);

#ifdef FATE_EXTRA_TRACY
  plot(fade_in_use ? limit : 0.f);
#endif
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    if (!game_objects::Initialize()) {
      renodx::utils::log::w(
          "fate-extra outline_fade: game objects unavailable; Fade Character Outlines unavailable.");
      return;
    }
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra outline_fade: main module .text section is unavailable; "
          "Fade Character Outlines unavailable.");
      return;
    }
    const uint8_t* const limit_site =
        pattern_scan::FindUniquePattern(text.begin, text.size, LIMIT_SITE_PATTERN);
    const uint8_t* const collection_set_scalar =
        pattern_scan::FindUniquePattern(text.begin, text.size, COLLECTION_SET_SCALAR_PATTERN);
    const uint8_t* const world_get_collection =
        pattern_scan::FindUniquePattern(text.begin, text.size, WORLD_GET_COLLECTION_PATTERN);
    if (limit_site == nullptr || collection_set_scalar == nullptr
        || world_get_collection == nullptr) {
      renodx::utils::log::w(
          "fate-extra outline_fade: pattern was not found; Fade Character Outlines unavailable.");
      return;
    }
    const uint8_t* const scalability = pattern_scan::ResolveCall(text, limit_site);
    const uint8_t* const set_cull_distance = pattern_scan::ResolveCall(text, limit_site + 0x33);
    if (scalability == nullptr || set_cull_distance == nullptr) {
      renodx::utils::log::w(
          "fate-extra outline_fade: calls do not match; Fade Character Outlines unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, set_cull_distance, SET_CULL_DISTANCE_CHECKS)
        || !pattern_scan::MatchesAll(text, collection_set_scalar, COLLECTION_SET_SCALAR_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra outline_fade: fields do not match; Fade Character Outlines unavailable.");
      return;
    }

    const std::array<const wchar_t*, 6> scalar_names = {
        L"NearDistance",
        L"FocusDistance",
        L"FarDistance",
        L"NearSize",
        L"FocusSize",
        L"FarSize",
    };
    for (std::size_t i = 0u; i < scalar_names.size(); ++i) {
      state.scalar_names[i] = game_objects::MakeName(scalar_names[i]);
    }
    state.dynamic_class_name = game_objects::MakeName(L"MaterialInstanceDynamic");
    state.constant_class_name = game_objects::MakeName(L"MaterialInstanceConstant");

    const uint8_t* const material_set_scalar =
        pattern_scan::FindUniquePattern(text.begin, text.size, MATERIAL_SET_SCALAR_PATTERN);
    const uint8_t* const material_info_setter =
        material_set_scalar != nullptr
            ? pattern_scan::ResolveCall(text, material_set_scalar + 0x1B)
            : nullptr;
    if (material_set_scalar != nullptr && material_info_setter != nullptr
        && pattern_scan::MatchesAll(text, material_info_setter, MATERIAL_INFO_SETTER_CHECKS)) {
      state.material_set_scalar =
          reinterpret_cast<MaterialSetScalarFn>(const_cast<uint8_t*>(material_set_scalar));
      state.part2_setter_ready = true;
    }

    state.scalability = reinterpret_cast<ScalabilityFn>(const_cast<uint8_t*>(scalability));
    state.set_cull_distance =
        reinterpret_cast<SetCullDistanceFn>(const_cast<uint8_t*>(set_cull_distance));
    state.collection_set_scalar =
        reinterpret_cast<CollectionSetScalarFn>(const_cast<uint8_t*>(collection_set_scalar));
    state.world_get_collection =
        reinterpret_cast<WorldGetCollectionFn>(const_cast<uint8_t*>(world_get_collection));
  }

  if (state.scalability == nullptr || state.set_cull_distance == nullptr
      || state.collection_set_scalar == nullptr || state.world_get_collection == nullptr) {
    return;
  }
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.set_cull_distance, &HookSetCullDistance),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.set_cull_distance = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra outline_fade: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.set_cull_distance != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.set_cull_distance, &HookSetCullDistance),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra outline_fade: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the scan results for the next device.
  state.components = {};
  state.component_count = 0u;
  state.dirty = false;
  state.tick = 0u;
  state.last_option = false;
  state.last_cutscene = false;
  state.warned_values = false;
  state.have_fit = false;
  state.fit_limit = 0.f;
  state.fit_originals = {};
  state.fitted_curve = {};
  state.last_logged_limit = 0.f;
  state.pass_serial = 0u;
  state.changed = {};
  state.changed_count = 0u;
  state.parent_fits = {};
  state.parent_fit_count = 0u;
  state.parent_fit_next = 0u;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::outline_fade
