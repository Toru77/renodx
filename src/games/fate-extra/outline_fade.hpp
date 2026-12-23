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
#include "./last_text_only.hpp"
#include "./material_copies.hpp"
#include "./options.hpp"
#include "./outline_fade_curve.hpp"
#include "./pattern_scan.hpp"
#include "./visible_characters.hpp"

namespace fate_extra::outline_fade {

using namespace std::string_view_literals;

using ScalabilityFn = void*(__fastcall*)();
using SetCullDistanceFn = void(__fastcall*)(uint8_t* component, float distance);
using CollectionSetScalarFn = bool(__fastcall*)(void* instance, uint64_t name, float value);
using WorldGetCollectionFn = void*(__fastcall*)(void* world, void* collection);
using MaterialSetScalarFn = void(__fastcall*)(void* instance, uint64_t name, float value);

inline constexpr std::size_t LD_MAX_DRAW_DISTANCE_OFFSET = 0x2B0u;
inline constexpr std::size_t BOUNDS_ORIGIN_OFFSET = 0x100u;
inline constexpr std::size_t CAMERA_LOCATION_OFFSET = 0x1DF0u;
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
inline constexpr std::size_t MAX_DISTINCT_LIMITS = 16u;
inline constexpr std::size_t MAX_FIT_CACHE = 32u;
inline constexpr float FIT_ERROR_LIMIT = 0.1f;
inline constexpr float UNITS_PER_METRE = 100.f;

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
  bool active = false;
  bool uses_far_curve = false;
  bool far_side = false;
  float switch_distance = 0.f;
  std::array<float, 6> originals = {};
  std::array<float, 6> far_values = {};
  const uint8_t* component = nullptr;
  int32_t component_index = 0;
  int32_t component_serial = 0;
  uint64_t component_name = 0u;
};

struct FitCacheEntry {
  std::array<float, 6> originals = {};
  float limit = 0.f;
  CurveFit fit = {};
};

struct DistinctLimit {
  float limit = 0.f;
  std::size_t count = 0u;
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
  uint32_t cutscene_ticks = 0u;
  bool warned_values = false;
  bool warned_camera = false;
  float last_logged_limit = 0.f;
  uint64_t pass_serial = 0u;
  std::array<ChangedInstance, MAX_CHANGED_INSTANCES> changed = {};
  std::size_t changed_count = 0u;
  std::array<FitCacheEntry, MAX_FIT_CACHE> fit_cache = {};
  std::size_t fit_cache_count = 0u;
  std::size_t fit_cache_next = 0u;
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

inline bool UsableComponentLimit(const uint8_t* component, float scale, float* limit) {
  if (component == nullptr || limit == nullptr || !std::isfinite(scale)) return false;
  const float max_draw_distance =
      material_copies::ReadAt<float>(component, LD_MAX_DRAW_DISTANCE_OFFSET);
  const float component_limit = max_draw_distance * scale / UNITS_PER_METRE;
  if (!std::isfinite(component_limit) || component_limit < 1.f || component_limit > 1000.f) {
    return false;
  }
  *limit = component_limit;
  return true;
}

inline bool HasClassName(const uint8_t* object, uint64_t class_name) {
  if (object == nullptr) return false;
  const uint8_t* object_class = material_copies::ReadAt<const uint8_t*>(object, CLASS_OFFSET);
  return object_class != nullptr
         && material_copies::ReadAt<uint64_t>(object_class, OBJECT_NAME_OFFSET) == class_name;
}

inline CurveFit FitWithCache(const std::array<float, 6>& originals, float limit) {
  for (std::size_t i = 0u; i < state.fit_cache_count; ++i) {
    const FitCacheEntry& entry = state.fit_cache[i];
    if (entry.limit == limit && entry.originals == originals) return entry.fit;
  }
  FitCacheEntry* slot = nullptr;
  if (state.fit_cache_count < MAX_FIT_CACHE) {
    slot = &state.fit_cache[state.fit_cache_count++];
  } else {
    slot = &state.fit_cache[state.fit_cache_next];
    state.fit_cache_next = (state.fit_cache_next + 1u) % MAX_FIT_CACHE;
  }
  slot->originals = originals;
  slot->limit = limit;
  slot->fit = FitCurve(ToCurve(originals), limit);
  return slot->fit;
}

inline void WarnCameraUnavailable() {
  if (visible_characters::state.installed && last_text_only::state.views_available
      && visible_characters::state.camera_manager != nullptr) {
    return;
  }
  if (state.warned_camera) return;
  state.warned_camera = true;
  renodx::utils::log::w(
      "fate-extra outline_fade: camera view is unavailable; Fade Character Outlines own material "
      "values are left at the originals.");
}

inline bool ReadCameraLocation(float* location) {
  if (location == nullptr || !visible_characters::state.installed
      || !last_text_only::state.views_available
      || visible_characters::state.camera_manager == nullptr) {
    return false;
  }
  const uint8_t* component = nullptr;
  for (std::size_t i = 0u; i < state.component_count; ++i) {
    const TrackedComponent& entry = state.components[i];
    if (!IsAliveNamed(entry.component, entry.index, entry.serial, entry.name)) continue;
    component = entry.component;
    break;
  }
  if (component == nullptr) return false;
  const uint8_t* const manager =
      visible_characters::state.camera_manager(const_cast<uint8_t*>(component), 0);
  if (manager == nullptr) return false;
  for (std::size_t axis = 0u; axis < 3u; ++axis) {
    location[axis] = material_copies::ReadAt<float>(
        manager, CAMERA_LOCATION_OFFSET + axis * sizeof(float));
    if (!std::isfinite(location[axis])) return false;
  }
  return true;
}

inline bool ComponentCameraDistance(
    const uint8_t* component, const float* camera_location, float* distance_m) {
  if (component == nullptr || camera_location == nullptr || distance_m == nullptr) return false;
  float origin[3] = {};
  for (std::size_t axis = 0u; axis < 3u; ++axis) {
    origin[axis] = material_copies::ReadAt<float>(
        component, BOUNDS_ORIGIN_OFFSET + axis * sizeof(float));
    if (!std::isfinite(origin[axis])) return false;
  }
  const float dx = origin[0] - camera_location[0];
  const float dy = origin[1] - camera_location[1];
  const float dz = origin[2] - camera_location[2];
  const float distance_units = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (!std::isfinite(distance_units)) return false;
  *distance_m = distance_units / UNITS_PER_METRE;
  return true;
}

inline void SetMaterialScalars(const uint8_t* material, const std::array<float, 6>& values) {
  for (std::size_t k = 0u; k < 6u; ++k) {
    state.material_set_scalar(
        const_cast<uint8_t*>(material), state.scalar_names[k], values[k]);
  }
}

inline void RestoreInstance(const ChangedInstance& entry) {
  if (!IsAliveNamed(entry.object, entry.index, entry.serial, entry.name)) return;
  const uint8_t* parent =
      material_copies::ReadAt<const uint8_t*>(entry.object, material_copies::PARENT_OFFSET);
  std::array<float, 6> parent_values = {};
  if (parent == nullptr || !game_objects::IsUsable(parent)
      || !HasClassName(parent, state.constant_class_name)
      || !ReadScalarValues(
          parent, material_copies::ARRAY_OFFSETS[0],
          static_cast<std::size_t>(material_copies::ENTRY_SIZES[0]),
          material_copies::INFO_VALUE_OFFSET, &parent_values)) {
    return;
  }
  SetMaterialScalars(entry.object, parent_values);
}

inline void __fastcall HookSetCullDistance(uint8_t* component, float distance) {
  const float before =
      (component != nullptr
           ? material_copies::ReadAt<float>(component, LD_MAX_DRAW_DISTANCE_OFFSET)
           : 0.f);
  state.set_cull_distance(component, distance);
  if (!game_objects::IsGameThread() || component == nullptr) return;
  const float after = material_copies::ReadAt<float>(component, LD_MAX_DRAW_DISTANCE_OFFSET);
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
    if (after != before) state.dirty = true;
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

inline void ProcessMaterials(std::size_t live_count, float scale, bool option_on) {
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

  if (!option_on) {
    for (std::size_t i = 0u; i < state.changed_count; ++i) {
      RestoreInstance(state.changed[i]);
    }
    state.changed_count = 0u;
    return;
  }

  for (std::size_t i = 0u; i < state.changed_count;) {
    ChangedInstance& entry = state.changed[i];
    if (!IsAliveNamed(entry.object, entry.index, entry.serial, entry.name)) {
      state.changed[i] = state.changed[--state.changed_count];
      continue;
    }
    entry.active = false;
    ++i;
  }

  ++state.pass_serial;
  float camera_location[3] = {};
  const bool camera_valid = live_count > 0u && ReadCameraLocation(camera_location);

  for (std::size_t component_index = 0u; component_index < live_count; ++component_index) {
    const TrackedComponent& tracked = state.components[component_index];
    if (!IsAliveNamed(tracked.component, tracked.index, tracked.serial, tracked.name)) continue;
    float component_limit = 0.f;
    const bool component_limit_valid =
        UsableComponentLimit(tracked.component, scale, &component_limit);
    const uint8_t* materials =
        material_copies::ReadAt<const uint8_t*>(tracked.component, state.override_materials_offset);
    const int32_t material_count = material_copies::ReadAt<int32_t>(
        tracked.component, state.override_materials_offset + material_copies::ARRAY_COUNT_OFFSET);
    if (material_count <= 0 || material_count > MAX_ARRAY_COUNT || materials == nullptr) continue;
    for (int32_t i = 0; i < material_count; ++i) {
      const uint8_t* material = material_copies::ReadAt<const uint8_t*>(
          materials, static_cast<std::size_t>(i) * sizeof(void*));
      if (material == nullptr) continue;
      const int32_t object_index = material_copies::ReadAt<int32_t>(material, OBJECT_INDEX_OFFSET);
      const uint64_t material_name = material_copies::ReadAt<uint64_t>(material, OBJECT_NAME_OFFSET);
      const uint8_t* item = game_objects::GetItemByIndex(object_index);
      if (item == nullptr) continue;
      const int32_t object_serial = material_copies::ReadAt<int32_t>(item, 0x10u);
      if (!IsAliveNamed(material, object_index, object_serial, material_name)) continue;
      if (!HasClassName(material, state.dynamic_class_name)) continue;
      const uint8_t* parent =
          material_copies::ReadAt<const uint8_t*>(material, material_copies::PARENT_OFFSET);
      if (parent == nullptr || !game_objects::IsUsable(parent)
          || !HasClassName(parent, state.constant_class_name)) {
        continue;
      }
      std::array<float, 6> parent_values = {};
      if (!ReadScalarValues(
              parent, material_copies::ARRAY_OFFSETS[0],
              static_cast<std::size_t>(material_copies::ENTRY_SIZES[0]),
              material_copies::INFO_VALUE_OFFSET, &parent_values)) {
        continue;
      }
      std::size_t changed_index = state.changed_count;
      for (std::size_t c = 0u; c < state.changed_count; ++c) {
        if (state.changed[c].object != material) continue;
        changed_index = c;
        break;
      }
      const auto restore_and_drop = [&]() {
        if (changed_index >= state.changed_count) return;
        RestoreInstance(state.changed[changed_index]);
        state.changed[changed_index] = state.changed[--state.changed_count];
      };
      const auto prepare_entry = [&]() -> ChangedInstance* {
        if (changed_index >= state.changed_count) {
          if (state.changed_count < MAX_CHANGED_INSTANCES) {
            changed_index = state.changed_count++;
          } else {
            std::size_t oldest = 0u;
            for (std::size_t c = 1u; c < state.changed_count; ++c) {
              if (state.changed[c].seen < state.changed[oldest].seen) oldest = c;
            }
            RestoreInstance(state.changed[oldest]);
            changed_index = oldest;
          }
          state.changed[changed_index] = {};
        }
        ChangedInstance& entry = state.changed[changed_index];
        entry.object = material;
        entry.index = object_index;
        entry.serial = object_serial;
        entry.name = material_name;
        return &entry;
      };
      if (!component_limit_valid) {
        restore_and_drop();
        continue;
      }
      const CurveFit fit = FitWithCache(parent_values, component_limit);
      if (fit.error <= FIT_ERROR_LIMIT) {
        ChangedInstance* const entry = prepare_entry();
        entry->seen = state.pass_serial;
        entry->active = true;
        entry->uses_far_curve = false;
        entry->far_side = false;
        entry->switch_distance = 0.f;
        entry->originals = parent_values;
        entry->far_values = {};
        entry->component = tracked.component;
        entry->component_index = tracked.index;
        entry->component_serial = tracked.serial;
        entry->component_name = tracked.name;
        const std::array<float, 6> fitted_values = FromCurve(fit.curve);
        SetMaterialScalars(entry->object, fitted_values);
        continue;
      }
      const FarCurveResult far_result = FarCurve(ToCurve(parent_values), component_limit);
      if (!(far_result.exact_from < far_result.fade_start)) {
        restore_and_drop();
        continue;
      }
      if (!camera_valid) {
        WarnCameraUnavailable();
        restore_and_drop();
        continue;
      }
      float distance_m = 0.f;
      if (!ComponentCameraDistance(tracked.component, camera_location, &distance_m)) {
        restore_and_drop();
        continue;
      }
      const bool far_side = distance_m >= far_result.switch_distance;
      const std::array<float, 6> far_values = FromCurve(far_result.curve);
      bool write_values = true;
      if (changed_index < state.changed_count) {
        const ChangedInstance& existing = state.changed[changed_index];
        write_values = !existing.uses_far_curve || existing.far_side != far_side
                       || existing.switch_distance != far_result.switch_distance
                       || existing.far_values != far_values
                       || existing.originals != parent_values;
      }
      ChangedInstance* const entry = prepare_entry();
      entry->seen = state.pass_serial;
      entry->active = true;
      entry->uses_far_curve = true;
      entry->far_side = far_side;
      entry->switch_distance = far_result.switch_distance;
      entry->originals = parent_values;
      entry->far_values = far_values;
      entry->component = tracked.component;
      entry->component_index = tracked.index;
      entry->component_serial = tracked.serial;
      entry->component_name = tracked.name;
      if (write_values) {
        const std::array<float, 6>& values = (far_side ? far_values : parent_values);
        SetMaterialScalars(entry->object, values);
      }
    }
  }

  for (std::size_t i = 0u; i < state.changed_count;) {
    ChangedInstance& entry = state.changed[i];
    if (entry.active) {
      ++i;
      continue;
    }
    if (!IsAliveNamed(entry.object, entry.index, entry.serial, entry.name)) {
      state.changed[i] = state.changed[--state.changed_count];
      continue;
    }
    if (entry.component == nullptr
        || !IsAliveNamed(entry.component, entry.component_index, entry.component_serial,
                         entry.component_name)) {
      state.changed[i] = state.changed[--state.changed_count];
      continue;
    }
    float unused_limit = 0.f;
    if (!UsableComponentLimit(entry.component, scale, &unused_limit)) {
      RestoreInstance(entry);
      state.changed[i] = state.changed[--state.changed_count];
      continue;
    }
    ++i;
  }
}

inline void CheckMaterialSides() {
  bool have_far_curve = false;
  for (std::size_t i = 0u; i < state.changed_count; ++i) {
    if (!state.changed[i].active || !state.changed[i].uses_far_curve) continue;
    have_far_curve = true;
    break;
  }
  if (!have_far_curve) return;
  float camera_location[3] = {};
  const bool camera_valid = ReadCameraLocation(camera_location);
  for (std::size_t i = 0u; i < state.changed_count;) {
    ChangedInstance& entry = state.changed[i];
    if (!entry.active || !entry.uses_far_curve) {
      ++i;
      continue;
    }
    if (!IsAliveNamed(entry.object, entry.index, entry.serial, entry.name)) {
      state.changed[i] = state.changed[--state.changed_count];
      continue;
    }
    if (!IsAliveNamed(entry.component, entry.component_index, entry.component_serial,
                      entry.component_name)) {
      entry.active = false;
      ++i;
      continue;
    }
    if (!camera_valid) {
      WarnCameraUnavailable();
      if (entry.far_side) {
        RestoreInstance(entry);
        entry.far_side = false;
      }
      ++i;
      continue;
    }
    float distance_m = 0.f;
    if (!ComponentCameraDistance(entry.component, camera_location, &distance_m)) {
      if (entry.far_side) {
        RestoreInstance(entry);
        entry.far_side = false;
      }
      ++i;
      continue;
    }
    const bool far_side = distance_m >= entry.switch_distance;
    if (far_side != entry.far_side) {
      const std::array<float, 6>& values = (far_side ? entry.far_values : entry.originals);
      SetMaterialScalars(entry.object, values);
      entry.far_side = far_side;
    }
    ++i;
  }
}

inline void OnGameTick() {
  if (!state.installed) return;
  ++state.tick;
  const bool option_on = options::fade_outlines != 0.f;
  const bool cutscene = cutscene_state::state.active;
  const bool cutscene_changed = cutscene != state.last_cutscene;
  if (cutscene_changed) state.cutscene_ticks = 11u;
  const bool run_pass = state.dirty || option_on != state.last_option || cutscene_changed
                        || state.cutscene_ticks > 0u || (state.tick % 30u) == 0u;
  if (!run_pass) {
    if (option_on) CheckMaterialSides();
    return;
  }
  if (state.cutscene_ticks > 0u) --state.cutscene_ticks;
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

  float scale = 0.f;
  bool limit_valid = false;
  float limit = 0.f;
  if (live_count > 0u && state.scalability != nullptr) {
    const void* scalability = state.scalability();
    if (scalability != nullptr) {
      scale = material_copies::ReadAt<float>(scalability, SCALABILITY_SCALE_OFFSET);
    }
    if (std::isfinite(scale)) {
      std::array<DistinctLimit, MAX_DISTINCT_LIMITS> distinct = {};
      std::size_t distinct_count = 0u;
      std::size_t no_limit_count = 0u;
      for (std::size_t i = 0u; i < live_count; ++i) {
        float component_limit = 0.f;
        if (!UsableComponentLimit(state.components[i].component, scale, &component_limit)) {
          ++no_limit_count;
          continue;
        }
        bool found = false;
        for (std::size_t d = 0u; d < distinct_count; ++d) {
          if (distinct[d].limit != component_limit) continue;
          ++distinct[d].count;
          found = true;
          break;
        }
        if (found) continue;
        if (distinct_count < MAX_DISTINCT_LIMITS) {
          distinct[distinct_count++] = {.limit = component_limit, .count = 1u};
        }
      }
      std::size_t best_count = 0u;
      float best_limit = 0.f;
      for (std::size_t d = 0u; d < distinct_count; ++d) {
        if (distinct[d].count > best_count
            || (distinct[d].count == best_count && distinct[d].limit > best_limit)) {
          best_count = distinct[d].count;
          best_limit = distinct[d].limit;
        }
      }
      if (best_count > 0u && best_count >= no_limit_count) {
        limit_valid = true;
        limit = best_limit;
      }
    }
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

  const bool fade_in_use = option_on && limit_valid;
  std::array<float, 6> values_to_use = originals;
  if (fade_in_use) {
    const CurveFit fit = FitWithCache(originals, limit);
    values_to_use = FromCurve(fit.curve);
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

  ProcessMaterials(live_count, scale, option_on);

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
  state.cutscene_ticks = 0u;
  state.warned_values = false;
  state.warned_camera = false;
  state.last_logged_limit = 0.f;
  state.pass_serial = 0u;
  state.changed = {};
  state.changed_count = 0u;
  state.fit_cache = {};
  state.fit_cache_count = 0u;
  state.fit_cache_next = 0u;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::outline_fade
