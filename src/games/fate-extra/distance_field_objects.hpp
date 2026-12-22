#pragma once

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::distance_field_objects {

using namespace std::string_view_literals;

struct UploadArray {
  void* data;
  int32_t count;
  int32_t capacity;
};
static_assert(sizeof(UploadArray) == 16u);

using FillObjectData = bool(__fastcall*)(
    bool is_add, void* command_list, uint8_t* scene, uint8_t* object, int32_t original_count,
    const void* inverse_size, bool prepare, void* transforms, UploadArray* indices,
    UploadArray* data);
using ResizeUploadArray = void(__fastcall*)(UploadArray* array, int32_t new_capacity);

struct State {
  FillObjectData fill_object_data = nullptr;
  ResizeUploadArray resize_data = nullptr;
  ResizeUploadArray resize_indices = nullptr;
  const uint8_t* get_instances = nullptr;
  const int32_t* entries_per_object = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 52> FILL_OBJECT_DATA_PATTERN = {
    0x88, 0x4C, 0x24, 0x08, 0x55, 0x56, 0x57, 0x41, 0x55, 0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0xD0,
    0xFB, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0x30, 0x05, 0x00, 0x00, 0x49, 0x8B, 0x40, 0x08, 0x45, 0x33,
    0xED, 0x48, 0x8B, 0xBD, 0x98, 0x04, 0x00, 0x00, 0x49, 0x8B, 0xF1, 0x48, 0x89, 0x85, 0x40, 0x01,
    0x00, 0x00, 0x4C, 0x8D,
};

inline constexpr std::array<int, 80> RESERVE_OBJECT_LIST_PATTERN = {
    0x41, 0x8B, 0xB5, 0x88, 0x23, 0x00, 0x00, 0x41, 0x2B, 0xB5, 0xB4, 0x23, 0x00, 0x00, 0x03, 0xF1,
    0x48, 0x89, 0x55, 0xE0, 0x48, 0x89, 0x55, 0xE8, 0x8B, 0xD6, 0x0F, 0xAF, 0x15, -1, -1, -1,
    -1, 0x0F, 0x29, 0xB4, 0x24, 0x50, 0x01, 0x00, 0x00, 0x85, 0xD2, 0x74, 0x11, 0x48, 0x8D, 0x4D,
    0xC0, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x45, 0xC0, 0x48, 0x89, 0x45, 0xB8, 0x85, 0xF6, 0x74,
    0x1C, 0x8B, 0xD6, 0x48, 0x8D, 0x4D, 0x90, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x55,
};

inline constexpr std::array<int, 48> GET_INSTANCES_PATTERN = {
    0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x5B, 0x10, 0x49, 0x89, 0x73, 0x18, 0x49, 0x89, 0x7B, 0x20, 0x41,
    0x56, 0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x84, 0x24, 0xF8, 0x00, 0x00, 0x00,
    0x4C, 0x8B, 0xF1, 0x48, 0x8B, 0xB4, 0x24, 0xF0, 0x00, 0x00, 0x00, 0x49, 0x89, 0x43, 0xA0, 0x48,
};

inline constexpr std::array<int, 54> INSTANCE_COUNT_PATTERN = {
    0x4C, 0x8B, 0xDC, 0x41, 0x55, 0x48, 0x81, 0xEC, 0xD0, 0x01, 0x00, 0x00, 0x48, 0x83, 0xB9, 0xE0,
    0x01, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xE9, 0x4C, 0x89, 0x84, 0x24, 0xB0, 0x00, 0x00, 0x00, 0x0F,
    0x84, -1, -1, -1, -1, 0x48, 0x8B, 0x81, 0x88, 0x07, 0x00, 0x00, 0x4C, 0x8B, 0x48, 0x28, 0x41, 0x8B,
    0x41, 0x40, 0x89, 0x02,
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> FILL_OBJECT_DATA_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x4Eu, .bytes = "\x48\x8B\x4E\x08"sv},
    pattern_scan::ByteCheck{.offset = 0x98u, .bytes = "\xFF\x90\x88\x00\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 3> RESERVE_OBJECT_LIST_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x21u, .bytes = "\x4C\x8B\x69\x08"sv},
    pattern_scan::ByteCheck{.offset = 0x1DDu, .bytes = "\x4D\x8D\xB5\x60\x23\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x34Eu, .bytes = "\x41\x8B\x8D\x68\x23\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> GET_INSTANCES_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x81u, .bytes = "\x49\x8B\xBE\x88\x07\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> RESIZE_DATA_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x19u, .bytes = "\x48\xC1\xE1\x04"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> RESIZE_INDICES_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x19u, .bytes = "\x48\xC1\xE1\x02"sv},
};

inline bool __fastcall HookFillObjectData(
    bool is_add, void* command_list, uint8_t* scene, uint8_t* object, int32_t original_count,
    const void* inverse_size, bool prepare, void* transforms, UploadArray* indices,
    UploadArray* data) {
  if (options::size_object_list_once != 0.f && is_add && scene != nullptr && object != nullptr
      && indices != nullptr && data != nullptr) {
    uint8_t* scene_data = nullptr;
    std::memcpy(&scene_data, scene + 8, sizeof(scene_data));
    if (scene_data != nullptr) {
      uint8_t** adds = nullptr;
      int32_t count = 0;
      std::memcpy(&adds, scene_data + 0x2360, sizeof(adds));
      std::memcpy(&count, scene_data + 0x2368, sizeof(count));
      if (adds != nullptr && count > 0 && adds[0] == object) {
        int64_t added_instances = 0;
        for (int32_t i = 0; i < count; ++i) {
          int64_t instances = 1;
          uint8_t* const add = adds[i];
          if (add != nullptr) {
            uint8_t* proxy = nullptr;
            std::memcpy(&proxy, add + 8, sizeof(proxy));
            if (proxy != nullptr) {
              const uint8_t* vtable = nullptr;
              std::memcpy(&vtable, proxy, sizeof(vtable));
              if (vtable != nullptr) {
                const uint8_t* get_instances = nullptr;
                std::memcpy(&get_instances, vtable + 0x88, sizeof(get_instances));
                if (get_instances == state.get_instances) {
                  uint8_t* render_data = nullptr;
                  std::memcpy(&render_data, proxy + 0x788, sizeof(render_data));
                  if (render_data != nullptr) {
                    uint8_t* buffer = nullptr;
                    std::memcpy(&buffer, render_data + 0x28, sizeof(buffer));
                    if (buffer != nullptr) {
                      int32_t instance_count = 0;
                      std::memcpy(&instance_count, buffer + 0x40, sizeof(instance_count));
                      if (instance_count >= 1) instances = instance_count;
                    }
                  }
                }
              }
            }
          }
          added_instances += instances;
        }
        int32_t updated = 0;
        int32_t removed = 0;
        std::memcpy(&updated, scene_data + 0x2388, sizeof(updated));
        std::memcpy(&removed, scene_data + 0x23B4, sizeof(removed));
        const int64_t pending_updates = static_cast<int64_t>(updated) - removed;
        const int64_t instances = added_instances + pending_updates;
        const int32_t entries_per_object = *state.entries_per_object;
        // The game reserves one entry per object, but an instanced mesh writes one entry per
        // instance, so the upload arrays grow repeatedly while the object list is filled.
        if (entries_per_object > 0 && instances > 0) {
          constexpr int64_t MAX_ELEMENTS = 16ll * 1024ll * 1024ll;
          if (instances <= MAX_ELEMENTS / entries_per_object) {
            const int32_t wanted_indices = static_cast<int32_t>(instances);
            const int32_t wanted_data = static_cast<int32_t>(instances * entries_per_object);
            if (wanted_indices > indices->capacity || wanted_data > data->capacity) {
#ifdef FATE_EXTRA_TRACY
              ZoneScopedN("Size object list");
              if (TracyIsConnected) {
                const std::string text = std::format(
                    "{} objects, {} instances", static_cast<int64_t>(count) + pending_updates,
                    instances);
                ZoneText(text.data(), text.size());
              }
#endif
              if (wanted_data > data->capacity) {
                state.resize_data(data, wanted_data);
              }
              if (wanted_indices > indices->capacity) {
                state.resize_indices(indices, wanted_indices);
              }
            }
          }
        }
      }
    }
  }
  return state.fill_object_data(
      is_add, command_list, scene, object, original_count, inverse_size, prepare, transforms,
      indices, data);
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra distance_field_objects: main module .text section is unavailable; "
          "Size Object List Once unavailable.");
      return;
    }
    const uint8_t* const fill_object_data =
        pattern_scan::FindUniquePattern(text.begin, text.size, FILL_OBJECT_DATA_PATTERN);
    const uint8_t* const reserve_object_list =
        pattern_scan::FindUniquePattern(text.begin, text.size, RESERVE_OBJECT_LIST_PATTERN);
    const uint8_t* const get_instances =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_INSTANCES_PATTERN);
    const uint8_t* const instance_count =
        pattern_scan::FindUniquePattern(text.begin, text.size, INSTANCE_COUNT_PATTERN);
    if (fill_object_data == nullptr || reserve_object_list == nullptr
        || get_instances == nullptr || instance_count == nullptr) {
      renodx::utils::log::w(
          "fate-extra distance_field_objects: one or more patterns were not found; "
          "Size Object List Once unavailable.");
      return;
    }
    const std::size_t reserve_offset =
        static_cast<std::size_t>(reserve_object_list - text.begin);
    if (reserve_offset < 0x395u
        || !pattern_scan::MatchesAll(text, fill_object_data, FILL_OBJECT_DATA_CHECKS)
        || !pattern_scan::MatchesAll(text, text.begin + reserve_offset - 0x395u,
                                     RESERVE_OBJECT_LIST_CHECKS)
        || !pattern_scan::MatchesAll(text, get_instances, GET_INSTANCES_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra distance_field_objects: object checks do not match; "
          "Size Object List Once unavailable.");
      return;
    }
    const uint8_t* const resize_data =
        pattern_scan::ResolveCall(text, reserve_object_list + 0x31);
    const uint8_t* const resize_indices =
        pattern_scan::ResolveCall(text, reserve_object_list + 0x48);
    if (resize_data == nullptr || resize_indices == nullptr
        || pattern_scan::ResolveCall(text, reserve_object_list + 0x141) != fill_object_data
        || !pattern_scan::MatchesAll(text, resize_data, RESIZE_DATA_CHECKS)
        || !pattern_scan::MatchesAll(text, resize_indices, RESIZE_INDICES_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra distance_field_objects: reserve call site checks do not match; "
          "Size Object List Once unavailable.");
      return;
    }
    const uint8_t* const entries_per_object =
        pattern_scan::ResolveRelative(reserve_object_list + 0x1D);
    if (entries_per_object == nullptr) {
      renodx::utils::log::w(
          "fate-extra distance_field_objects: entries per object address is outside the main "
          "module; Size Object List Once unavailable.");
      return;
    }
    state.fill_object_data =
        reinterpret_cast<FillObjectData>(const_cast<uint8_t*>(fill_object_data));
    state.resize_data =
        reinterpret_cast<ResizeUploadArray>(const_cast<uint8_t*>(resize_data));
    state.resize_indices =
        reinterpret_cast<ResizeUploadArray>(const_cast<uint8_t*>(resize_indices));
    state.get_instances = get_instances;
    state.entries_per_object = reinterpret_cast<const int32_t*>(entries_per_object);
  }

  if (state.fill_object_data == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.fill_object_data, &HookFillObjectData),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.fill_object_data = nullptr;
    state.resize_data = nullptr;
    state.resize_indices = nullptr;
    state.get_instances = nullptr;
    state.entries_per_object = nullptr;
    state.device = nullptr;
    renodx::utils::log::e(
        "fate-extra distance_field_objects: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.fill_object_data != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.fill_object_data, &HookFillObjectData),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e(
        "fate-extra distance_field_objects: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::distance_field_objects
