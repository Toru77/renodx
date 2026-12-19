#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <intrin.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <unordered_map>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./profiling.hpp"
#endif

namespace fate_extra::buffer_updates {

using CreateView = void(__fastcall*)(
    ID3D12Device* device, ID3D12Resource* resource,
    const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, SIZE_T handle);

struct Entry {
  uint64_t resource = 0u;
  uint64_t generation = 0u;
  SIZE_T native_handle = 0u;
  ID3D12Device* native_device = nullptr;
  reshade::api::device* api_device = nullptr;
  D3D12_SHADER_RESOURCE_VIEW_DESC desc = {};
  reshade::api::resource_view_desc api_desc = {};
};

struct Capture {
  bool active = false;
  reshade::api::resource resource = {};
  bool created = false;
  reshade::api::resource_view_desc created_desc = {};
  uint32_t count = 0u;
  reshade::api::device* api_device = nullptr;
  reshade::api::resource_view view = {};
  reshade::api::resource_view_desc final_desc = {};
};
inline thread_local Capture capture = {};

struct State {
  std::mutex mutex;
  CreateView create_view = nullptr;
  const uint8_t* rename_return_address = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  std::unordered_map<uint64_t, Entry> views;
  std::unordered_map<uint64_t, uint64_t> resource_generations;
#ifdef FATE_EXTRA_TRACY
  uint32_t logged_check_failures = 0u;
#endif
};
inline State state;

inline constexpr std::array<int, 47> RENAME_BUFFER_PATTERN = {
    0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x4C, 0x8D, 0x79, 0x48, 0x48,
    0x8B, 0xF1, 0x49, 0x8B, 0xCF, 0x4C, 0x89, 0xBC, 0x24, 0x90, 0x00, 0x00, 0x00, 0xE8, -1, -1,
    -1, -1, 0x48, 0x8D, 0x5E, 0x10, 0x48, 0x8B, 0xCB, 0xFF, 0x15, -1, -1, -1, -1,
};

inline constexpr std::array<uint8_t, 30> UPDATE_SRV_PREFIX = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
    0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20,
    0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30,
};

inline constexpr std::array<uint8_t, 9> CREATE_VIEW_THUNK = {
    0x48, 0x8B, 0x01, 0xFF, 0xA0, 0x90, 0x00, 0x00, 0x00,
};

inline constexpr std::size_t RENAME_CALL_OFFSET = 0x7Bu;
inline constexpr std::size_t RENAME_RETURN_OFFSET = 0x80u;
inline constexpr std::size_t UPDATE_SRV_JUMP_OFFSET = 0x271u;

inline void __fastcall HookCreateView(
    ID3D12Device* device, ID3D12Resource* resource,
    const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, SIZE_T handle) {
#ifdef FATE_EXTRA_TRACY
  const auto start = std::chrono::steady_clock::now();
  double check_ms = 0.0;
#endif
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  const bool is_rename = return_address == state.rename_return_address;
#ifdef FATE_EXTRA_TRACY
  const auto finish = [&](bool fast, bool check_failed) {
    if (!is_rename) return;
    const double elapsed_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count() - check_ms;
    const std::unique_lock lock(profiling::frame_stats.mutex);
    auto& values = profiling::frame_stats.values;
    values.buffer_view_updates += 1u;
    if (fast) {
      values.buffer_view_updates_fast += 1u;
    }
    if (check_failed) {
      values.buffer_view_updates_check_failed += 1u;
    }
    values.buffer_view_update_ms += elapsed_ms;
  };
#endif
  const bool enabled = options::fast_buffer_updates != 0.f;
  if (!enabled) {
    {
      const std::unique_lock lock(state.mutex);
      if (!state.views.empty()) {
        state.views.clear();
      }
    }
    state.create_view(device, resource, desc, handle);
#ifdef FATE_EXTRA_TRACY
    finish(false, false);
#endif
    return;
  }
  if (desc == nullptr || resource == nullptr || desc->ViewDimension != D3D12_SRV_DIMENSION_BUFFER) {
    {
      const std::unique_lock lock(state.mutex);
      state.views.erase(handle);
    }
    state.create_view(device, resource, desc, handle);
#ifdef FATE_EXTRA_TRACY
    finish(false, false);
#endif
    return;
  }
  if (is_rename) {
    ID3D12Device* native_device = nullptr;
    SIZE_T native_handle = 0u;
    bool fast = false;
#ifdef FATE_EXTRA_TRACY
    reshade::api::device* api_device = nullptr;
    uint64_t expected_resource = 0u;
    reshade::api::resource_view_desc api_desc = {};
#endif
    {
      const std::unique_lock lock(state.mutex);
      const auto view_it = state.views.find(handle);
      if (view_it != state.views.end()) {
        const auto& entry = view_it->second;
        const auto generation_it = state.resource_generations.find(entry.resource);
        if (entry.resource == reinterpret_cast<uint64_t>(resource)
            && generation_it != state.resource_generations.end()
            && entry.generation == generation_it->second
            && entry.desc.Format == desc->Format
            && entry.desc.ViewDimension == desc->ViewDimension
            && entry.desc.Shader4ComponentMapping == desc->Shader4ComponentMapping
            && entry.desc.Buffer.NumElements == desc->Buffer.NumElements
            && entry.desc.Buffer.StructureByteStride == desc->Buffer.StructureByteStride
            && entry.desc.Buffer.Flags == desc->Buffer.Flags) {
          native_device = entry.native_device;
          native_handle = entry.native_handle;
          fast = true;
#ifdef FATE_EXTRA_TRACY
          api_device = entry.api_device;
          expected_resource = entry.resource;
          api_desc = entry.api_desc;
#endif
        }
      }
    }
    if (fast) {
      native_device->CreateShaderResourceView(resource, desc, {native_handle});
#ifdef FATE_EXTRA_TRACY
      bool check_failed = false;
      if (options::check_buffer_updates != 0.f) {
        const auto check_start = std::chrono::steady_clock::now();
        const auto actual_resource = api_device->get_resource_from_view({native_handle});
        const auto actual_desc = api_device->get_resource_view_desc({native_handle});
        if (actual_resource.handle != expected_resource
            || actual_desc.type != api_desc.type
            || actual_desc.format != api_desc.format
            || actual_desc.buffer.size != api_desc.buffer.size) {
          check_failed = true;
          bool log_failure = false;
          {
            const std::unique_lock lock(state.mutex);
            if (state.logged_check_failures < 40u) {
              ++state.logged_check_failures;
              log_failure = true;
            }
          }
          if (log_failure) {
            renodx::utils::log::w(renodx::utils::log::BuildString(
                "fate-extra buffer_updates: check failed view=",
                renodx::utils::log::AsPtr(static_cast<uint64_t>(native_handle)),
                " resource=", renodx::utils::log::AsPtr(actual_resource.handle),
                " expected_resource=", renodx::utils::log::AsPtr(expected_resource),
                " type=", static_cast<uint32_t>(actual_desc.type),
                " expected_type=", static_cast<uint32_t>(api_desc.type),
                " format=", static_cast<uint32_t>(actual_desc.format),
                " expected_format=", static_cast<uint32_t>(api_desc.format),
                " size=", actual_desc.buffer.size,
                " expected_size=", api_desc.buffer.size));
          }
        }
        check_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - check_start).count();
      }
      finish(true, check_failed);
#endif
      return;
    }
  }

  uint64_t generation = 0u;
  {
    const std::unique_lock lock(state.mutex);
    generation = state.resource_generations[reinterpret_cast<uint64_t>(resource)];
  }
  capture = {};
  capture.active = true;
  state.create_view(device, resource, desc, handle);
  capture.active = false;

  auto* const api_device = state.device;
  ID3D12Device* const native_device = reinterpret_cast<ID3D12Device*>(api_device->get_native());
  if (capture.count == 1u
      && capture.resource.handle == reinterpret_cast<uint64_t>(resource)
      && capture.api_device == api_device
      && capture.view.handle != 0u
      && capture.created
      && capture.final_desc.type == reshade::api::resource_view_type::buffer
      && capture.final_desc.format == static_cast<reshade::api::format>(static_cast<uint32_t>(desc->Format))
      && capture.final_desc.type == capture.created_desc.type
      && capture.final_desc.format == capture.created_desc.format
      && capture.final_desc.buffer.offset == capture.created_desc.buffer.offset
      && capture.final_desc.buffer.size == capture.created_desc.buffer.size) {
    const std::unique_lock lock(state.mutex);
    state.views[handle] = {
        .resource = capture.resource.handle,
        .generation = generation,
        .native_handle = capture.view.handle,
        .native_device = native_device,
        .api_device = api_device,
        .desc = *desc,
        .api_desc = capture.final_desc,
    };
  } else {
    const std::unique_lock lock(state.mutex);
    state.views.erase(handle);
  }
#ifdef FATE_EXTRA_TRACY
  finish(false, false);
#endif
}

inline bool OnCreateResourceView(
    reshade::api::device* /*device*/,
    reshade::api::resource /*resource*/,
    reshade::api::resource_usage /*usage_type*/,
    reshade::api::resource_view_desc& desc) {
  if (capture.active) {
    capture.created = true;
    capture.created_desc = desc;
  }
  return false;
}

inline void OnInitResourceView(
    reshade::api::device* device,
    reshade::api::resource resource,
    reshade::api::resource_usage /*usage_type*/,
    const reshade::api::resource_view_desc& desc,
    reshade::api::resource_view view) {
  if (!capture.active) return;
  ++capture.count;
  capture.resource = resource;
  capture.api_device = device;
  capture.view = view;
  capture.final_desc = desc;
}

inline void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource) {
  const std::unique_lock lock(state.mutex);
  const auto it = state.resource_generations.find(resource.handle);
  if (it != state.resource_generations.end()) {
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
      renodx::utils::log::w("fate-extra buffer_updates: main module .text section is unavailable; Fast Buffer Updates unavailable.");
      return;
    }
    const uint8_t* const match =
        pattern_scan::FindUniquePattern(text.begin, text.size, RENAME_BUFFER_PATTERN);
    if (match == nullptr) {
      renodx::utils::log::w("fate-extra buffer_updates: RenameBuffer pattern not found; Fast Buffer Updates unavailable.");
      return;
    }
    const std::size_t match_offset = static_cast<std::size_t>(match - text.begin);
    if (text.size - match_offset <= RENAME_RETURN_OFFSET || match[RENAME_CALL_OFFSET] != 0xE8) {
      renodx::utils::log::w("fate-extra buffer_updates: RenameBuffer call site does not match; Fast Buffer Updates unavailable.");
      return;
    }
    int32_t update_srv_displacement = 0;
    std::memcpy(&update_srv_displacement, match + RENAME_CALL_OFFSET + 1u, sizeof(update_srv_displacement));
    const intptr_t update_srv_offset =
        static_cast<intptr_t>(match_offset + RENAME_RETURN_OFFSET) + update_srv_displacement;
    if (update_srv_offset < 0) {
      renodx::utils::log::w("fate-extra buffer_updates: UpdateSrv target is invalid; Fast Buffer Updates unavailable.");
      return;
    }
    const std::size_t update_srv = static_cast<std::size_t>(update_srv_offset);
    if (update_srv > text.size
        || text.size - update_srv < UPDATE_SRV_PREFIX.size()
        || text.size - update_srv < UPDATE_SRV_JUMP_OFFSET + 5u
        || std::memcmp(text.begin + update_srv, UPDATE_SRV_PREFIX.data(), UPDATE_SRV_PREFIX.size()) != 0
        || text.begin[update_srv + UPDATE_SRV_JUMP_OFFSET] != 0xE9) {
      renodx::utils::log::w("fate-extra buffer_updates: UpdateSrv layout does not match; Fast Buffer Updates unavailable.");
      return;
    }
    int32_t thunk_displacement = 0;
    std::memcpy(&thunk_displacement, text.begin + update_srv + UPDATE_SRV_JUMP_OFFSET + 1u,
                sizeof(thunk_displacement));
    const intptr_t thunk_offset =
        static_cast<intptr_t>(update_srv + UPDATE_SRV_JUMP_OFFSET + 5u) + thunk_displacement;
    if (thunk_offset < 0) {
      renodx::utils::log::w("fate-extra buffer_updates: CreateView thunk is invalid; Fast Buffer Updates unavailable.");
      return;
    }
    const std::size_t thunk = static_cast<std::size_t>(thunk_offset);
    if (thunk > text.size
        || text.size - thunk < CREATE_VIEW_THUNK.size()
        || std::memcmp(text.begin + thunk, CREATE_VIEW_THUNK.data(), CREATE_VIEW_THUNK.size()) != 0) {
      renodx::utils::log::w("fate-extra buffer_updates: CreateView thunk does not match; Fast Buffer Updates unavailable.");
      return;
    }
    state.create_view = reinterpret_cast<CreateView>(
        const_cast<uint8_t*>(text.begin + thunk));
    state.rename_return_address = match + RENAME_RETURN_OFFSET;
  }

  if (state.create_view == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.create_view, &HookCreateView),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.create_view = nullptr;
    state.rename_return_address = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra buffer_updates: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.create_view != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.create_view, &HookCreateView),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra buffer_updates: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
  {
    const std::unique_lock lock(state.mutex);
    state.views.clear();
    state.resource_generations.clear();
  }
}

}  // namespace fate_extra::buffer_updates
