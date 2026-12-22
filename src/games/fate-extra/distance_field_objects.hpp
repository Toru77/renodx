#pragma once

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>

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
    if (fill_object_data == nullptr || reserve_object_list == nullptr
        || get_instances == nullptr) {
      renodx::utils::log::w(
          "fate-extra distance_field_objects: one or more patterns were not found; "
          "Size Object List Once unavailable.");
      return;
    }
    const std::size_t reserve_offset =
        static_cast<std::size_t>(reserve_object_list - text.begin);
    const auto call_target = [&](std::size_t call_offset) -> const uint8_t* {
      if (reserve_offset + call_offset + 5u > text.size
          || reserve_object_list[call_offset] != 0xE8) {
        return nullptr;
      }
      int32_t displacement = 0;
      std::memcpy(&displacement, reserve_object_list + call_offset + 1u, sizeof(displacement));
      const intptr_t target_offset =
          static_cast<intptr_t>(reserve_offset + call_offset + 5u) + displacement;
      if (target_offset < 0 || static_cast<std::size_t>(target_offset) >= text.size) {
        return nullptr;
      }
      return text.begin + target_offset;
    };
    const uint8_t* const resize_data = call_target(0x31u);
    const uint8_t* const resize_indices = call_target(0x48u);
    if (resize_data == nullptr || resize_indices == nullptr) {
      renodx::utils::log::w(
          "fate-extra distance_field_objects: reserve call site checks do not match; "
          "Size Object List Once unavailable.");
      return;
    }
    int32_t entries_displacement = 0;
    std::memcpy(
        &entries_displacement, reserve_object_list + 0x1Du, sizeof(entries_displacement));
    const uintptr_t entries_address =
        reinterpret_cast<uintptr_t>(reserve_object_list + 0x21u)
        + static_cast<intptr_t>(entries_displacement);
    const HMODULE module = GetModuleHandleW(nullptr);
    if (module == nullptr) {
      renodx::utils::log::w(
          "fate-extra distance_field_objects: main module is unavailable; "
          "Size Object List Once unavailable.");
      return;
    }
    const auto* const module_base = reinterpret_cast<const uint8_t*>(module);
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        module_base + reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base)->e_lfanew);
    const uintptr_t module_start = reinterpret_cast<uintptr_t>(module_base);
    const std::size_t image_size = nt->OptionalHeader.SizeOfImage;
    if (entries_address < module_start
        || static_cast<std::size_t>(entries_address - module_start) > image_size
        || image_size - static_cast<std::size_t>(entries_address - module_start)
               < sizeof(int32_t)) {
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
    state.entries_per_object = reinterpret_cast<const int32_t*>(entries_address);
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
