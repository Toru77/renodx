#pragma once

#ifdef FATE_EXTRA_TRACY

#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./pattern_scan.hpp"
#include "./profiling.hpp"

namespace fate_extra::buffer_view_stats {

using RenameBuffer = void(__fastcall*)(void* buffer, void* new_location);

struct State {
  RenameBuffer rename_buffer = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 47> RENAME_BUFFER_PATTERN = {
    0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x4C, 0x8D, 0x79, 0x48, 0x48,
    0x8B, 0xF1, 0x49, 0x8B, 0xCF, 0x4C, 0x89, 0xBC, 0x24, 0x90, 0x00, 0x00, 0x00, 0xE8, -1, -1,
    -1, -1, 0x48, 0x8D, 0x5E, 0x10, 0x48, 0x8B, 0xCB, 0xFF, 0x15, -1, -1, -1, -1,
};

inline thread_local bool renaming = false;

struct RememberedViewDesc {
  reshade::api::resource_view_desc desc = {};
  reshade::api::resource resource = {};
  bool valid = false;
};
inline thread_local RememberedViewDesc remembered_view_desc = {};

struct ViewInfo {
  uint64_t resource = 0u;
  uint64_t generation = 0u;
};

struct ViewMapState {
  std::shared_mutex mutex;
  std::unordered_map<uint64_t, ViewInfo> views;
  std::unordered_map<uint64_t, uint64_t> resource_generations;
};
inline ViewMapState view_map;

inline void __fastcall HookRenameBuffer(void* buffer, void* new_location) {
  struct RenameScope {
    bool previous = renaming;
    RenameScope() { renaming = true; }
    ~RenameScope() { renaming = previous; }
  };
  const auto start = std::chrono::steady_clock::now();
  {
    const RenameScope scope;
    state.rename_buffer(buffer, new_location);
  }
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  {
    const std::unique_lock lock(profiling::frame_stats.mutex);
    auto& values = profiling::frame_stats.values;
    values.buffer_renames += 1u;
    values.buffer_rename_ms += elapsed_ms;
  }
}

inline bool OnCreateResourceView(
    reshade::api::device* /*device*/,
    reshade::api::resource resource,
    reshade::api::resource_usage /*usage_type*/,
    reshade::api::resource_view_desc& desc) {
  if (renaming) {
    remembered_view_desc.desc = desc;
    remembered_view_desc.resource = resource;
    remembered_view_desc.valid = true;
  }
  return false;
}

inline void OnInitResourceView(
    reshade::api::device* /*device*/,
    reshade::api::resource resource,
    reshade::api::resource_usage /*usage_type*/,
    const reshade::api::resource_view_desc& desc,
    reshade::api::resource_view view) {
  const bool is_renaming = renaming;
  bool first = false;
  bool same = false;
  bool different = false;
  bool recreated = false;
  bool changed = false;
  bool buffer_view = false;
  {
    const std::unique_lock lock(view_map.mutex);
    if (desc.type != reshade::api::resource_view_type::buffer || resource.handle == 0u) {
      view_map.views.erase(view.handle);
    } else {
      buffer_view = true;
      uint64_t& generation = view_map.resource_generations[resource.handle];
      if (is_renaming) {
        const auto it = view_map.views.find(view.handle);
        if (it == view_map.views.end()) {
          first = true;
        } else if (it->second.resource == resource.handle) {
          if (it->second.generation == generation) {
            same = true;
          } else {
            recreated = true;
          }
        } else {
          different = true;
        }
        changed = true;
        if (remembered_view_desc.valid && remembered_view_desc.resource == resource) {
          changed = desc.type != remembered_view_desc.desc.type
                    || desc.format != remembered_view_desc.desc.format;
          if (!changed) {
            changed = desc.buffer.offset != remembered_view_desc.desc.buffer.offset
                      || desc.buffer.size != remembered_view_desc.desc.buffer.size;
          }
        }
        remembered_view_desc.valid = false;
      }
      view_map.views[view.handle] = {
          .resource = resource.handle,
          .generation = generation,
      };
    }
  }
  if (!is_renaming || !buffer_view) return;
  const std::unique_lock lock(profiling::frame_stats.mutex);
  auto& values = profiling::frame_stats.values;
  values.buffer_rename_views += 1u;
  if (first) {
    values.buffer_rename_views_first += 1u;
  }
  if (same) {
    values.buffer_rename_views_same += 1u;
  }
  if (different) {
    values.buffer_rename_views_different += 1u;
  }
  if (recreated) {
    values.buffer_rename_views_recreated += 1u;
  }
  if (changed) {
    values.buffer_rename_views_changed += 1u;
  }
}

inline void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource) {
  const std::unique_lock lock(view_map.mutex);
  const auto it = view_map.resource_generations.find(resource.handle);
  if (it != view_map.resource_generations.end()) {
    ++it->second;
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra buffer_view_stats: main module .text section is unavailable; Buffer view measurement unavailable.");
      return;
    }
    const uint8_t* const match = pattern_scan::FindUniquePattern(text.begin, text.size, RENAME_BUFFER_PATTERN);
    if (match == nullptr) {
      renodx::utils::log::w("fate-extra buffer_view_stats: RenameBuffer pattern not found; Buffer view measurement unavailable.");
      return;
    }
    state.rename_buffer = reinterpret_cast<RenameBuffer>(const_cast<uint8_t*>(match));
  }

  if (state.rename_buffer == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.rename_buffer, &HookRenameBuffer),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.rename_buffer = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra buffer_view_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.rename_buffer != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.rename_buffer, &HookRenameBuffer),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra buffer_view_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
  {
    const std::unique_lock lock(view_map.mutex);
    view_map.views.clear();
    view_map.resource_generations.clear();
  }
  remembered_view_desc.valid = false;
}

}  // namespace fate_extra::buffer_view_stats

#endif
