#pragma once

#include <Windows.h>
#include <d3d12.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::lighting_textures {

using namespace std::string_view_literals;

using CreateLayerTexture = void(__fastcall*)(void* layer, const void* dimensions);
using AllocateTexture = HRESULT(__fastcall*)(
    uint8_t* pool, D3D12_RESOURCE_DESC* desc, const D3D12_CLEAR_VALUE* clear_value,
    uint8_t format, uint8_t* location, D3D12_RESOURCE_STATES state, const wchar_t* name);
using PoolAllocate = uint32_t(__fastcall*)(
    uint8_t* allocator, uint64_t size, uint64_t alignment, uint8_t** heap);
using CreatePlacedResource = HRESULT(__fastcall*)(
    uint8_t* adapter, const D3D12_RESOURCE_DESC* desc, uint8_t* heap, uint64_t offset,
    D3D12_RESOURCE_STATES state, int32_t, int32_t, const D3D12_CLEAR_VALUE* clear_value,
    uint8_t** resource, const wchar_t* name, bool);
using ResetLocation = void(__fastcall*)(uint8_t* location);
using SetLocationResource = void(__fastcall*)(uint8_t* location, uint8_t* resource);

struct State {
  CreateLayerTexture create_layer_texture_a = nullptr;
  CreateLayerTexture create_layer_texture_b = nullptr;
  AllocateTexture allocate_texture = nullptr;
  PoolAllocate pool_allocate = nullptr;
  CreatePlacedResource create_placed = nullptr;
  ResetLocation reset_location = nullptr;
  SetLocationResource set_location_resource = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool disabled = false;
};
inline State state;

inline thread_local bool creating_layer_texture = false;

inline constexpr std::array<int, 40> CREATE_LAYER_TEXTURE_A_PATTERN = {
    0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x5B, 0x18, 0x49, 0x89, 0x73, 0x20, 0x57, 0x48, 0x81, 0xEC,
    0xC0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48,
    0x89, 0x84, 0x24, 0xB0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xF1,
};

inline constexpr std::array<int, 44> CREATE_LAYER_TEXTURE_B_PATTERN = {
    0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x5B, 0x18, 0x49, 0x89, 0x73, 0x20, 0x57, 0x48, 0x81, 0xEC,
    0xC0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48,
    0x89, 0x84, 0x24, 0xB0, 0x00, 0x00, 0x00, 0x0F, 0x10, 0x05, -1, -1, -1, -1,
};

inline constexpr std::array<int, 39> ALLOCATE_TEXTURE_PATTERN = {
    0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D,
    0x6C, 0x24, 0xF9, 0x48, 0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1,
    -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x45, 0xF7,
};

inline constexpr std::array<int, 21> POOL_ALLOCATE_PATTERN = {
    0x40, 0x53, 0x57, 0x41, 0x54, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x48, 0x48, 0x8D, 0x7A, 0xFF,
    0x4D, 0x8B, 0xE1, 0x49, 0x03, 0xF8,
};

inline constexpr std::array<int, 23> CREATE_PLACED_RESOURCE_PATTERN = {
    0x40, 0x55, 0x56, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00,
    0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1,
};

inline constexpr std::array<int, 22> RESET_LOCATION_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, -1, -1, -1, -1, 0x33,
    0xC9, 0x0F, 0x57, 0xC0, 0x89, 0x4B, 0x08,
};

inline constexpr std::array<int, 23> SET_LOCATION_RESOURCE_PATTERN = {
    0x48, 0x8B, 0x82, 0x08, 0x01, 0x00, 0x00, 0x48, 0x89, 0x51, 0x10, 0x48, 0x89, 0x41, 0x48,
    0x48, 0x8D, 0x42, 0x30, 0x4C, 0x8B, 0x42, 0x28,
};

inline constexpr std::array<pattern_scan::ByteCheck, 12> ALLOCATE_TEXTURE_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x27u, .bytes = "\x48\x8B\x01"sv},  // pool object
    pattern_scan::ByteCheck{.offset = 0x46u, .bytes = "\x4C\x8B\x60\x20"sv},  // pool adapter
    pattern_scan::ByteCheck{.offset = 0x119u, .bytes = "\x48\x8B\x48\x18"sv},  // adapter device
    pattern_scan::ByteCheck{.offset = 0x12Au, .bytes = "\x48\x8D\x43\x10"sv},  // pool allocator
    pattern_scan::ByteCheck{.offset = 0x1ABu, .bytes = "\x48\x89\x57\x58"sv},  // location size
    pattern_scan::ByteCheck{.offset = 0x1B3u, .bytes = "\x44\x89\x67\x28"sv},  // location heap offset
    pattern_scan::ByteCheck{.offset = 0x1B7u, .bytes = "\xC7\x47\x08\x02\x00\x00\x00"sv},  // location type placed
    pattern_scan::ByteCheck{.offset = 0x1BEu, .bytes = "\x48\x89\x47\x20"sv},  // location allocator
    pattern_scan::ByteCheck{.offset = 0x1C2u, .bytes = "\xC6\x47\x61\x01"sv},  // location transient flag
    pattern_scan::ByteCheck{.offset = 0x1C6u, .bytes = "\x4C\x89\x67\x50"sv},  // location offset in resource
    pattern_scan::ByteCheck{.offset = 0x1D4u, .bytes = "\xF0\x0F\xC1\x73\x08"sv},  // heap reference count
    pattern_scan::ByteCheck{.offset = 0x1E7u, .bytes = "\xFF\x10"sv},  // heap vtable destructor slot
};

inline void __fastcall HookCreateLayerTextureA(void* layer, const void* dimensions) {
  const bool previous = creating_layer_texture;
  creating_layer_texture = true;
  state.create_layer_texture_a(layer, dimensions);
  creating_layer_texture = previous;
}

inline void __fastcall HookCreateLayerTextureB(void* layer, const void* dimensions) {
  const bool previous = creating_layer_texture;
  creating_layer_texture = true;
  state.create_layer_texture_b(layer, dimensions);
  creating_layer_texture = previous;
}

inline HRESULT __fastcall HookAllocateTexture(
    uint8_t* pool, D3D12_RESOURCE_DESC* desc, const D3D12_CLEAR_VALUE* clear_value,
    uint8_t format, uint8_t* location, D3D12_RESOURCE_STATES initial_state, const wchar_t* name) {
  bool pooled = false;
  bool alignment_changed = false;
  bool disable = false;
  HRESULT hr = E_FAIL;
  uint8_t* heap = nullptr;

  if (options::pool_lighting_textures != 0.f
      && creating_layer_texture
      && !state.disabled
      && pool != nullptr
      && desc != nullptr
      && location != nullptr
      && desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D
      && desc->Flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
      && desc->SampleDesc.Count == 1u
      && clear_value == nullptr) {
    uint8_t* pool_object = nullptr;
    std::memcpy(&pool_object, pool, sizeof(pool_object));
    uint8_t* adapter = nullptr;
    if (pool_object != nullptr) {
      std::memcpy(&adapter, pool_object + 0x20, sizeof(adapter));
    }
    ID3D12Device* device = nullptr;
    if (adapter != nullptr) {
      std::memcpy(&device, adapter + 0x18, sizeof(device));
    }
    if (device != nullptr) {
      uint8_t* const allocator = pool + 0x10;
      state.reset_location(location);
      desc->Alignment = 0x10000;
      alignment_changed = true;
      const D3D12_RESOURCE_ALLOCATION_INFO info = device->GetResourceAllocationInfo(0u, 1u, desc);
      if (info.SizeInBytes == UINT64_MAX) {
        disable = true;
      } else {
        const uint32_t offset = state.pool_allocate(
            allocator, info.SizeInBytes, info.Alignment, &heap);
        if (offset != 0xFFFFFFFFu) {
          uint8_t* resource = nullptr;
          hr = state.create_placed(
              adapter, desc, heap, offset, initial_state, 0, -1, nullptr, &resource, name, false);
          if (SUCCEEDED(hr)) {
            // The textures are filled from initial data or by copying bricks before use, and
            // unused bricks are never addressed, so memory that is not zeroed is fine.
            const uint64_t size = info.SizeInBytes;
            const uint64_t offset64 = offset;
            const uint32_t location_type = 2u;
            const uint8_t location_flag = 1u;
            std::memcpy(location + 0x58, &size, sizeof(size));
            std::memcpy(location + 0x28, &offset, sizeof(offset));
            std::memcpy(location + 0x08, &location_type, sizeof(location_type));
            std::memcpy(location + 0x20, &allocator, sizeof(allocator));
            std::memcpy(location + 0x61, &location_flag, sizeof(location_flag));
            std::memcpy(location + 0x50, &offset64, sizeof(offset64));
            state.set_location_resource(location, resource);
            pooled = true;
          } else {
            disable = true;
          }
        }
      }
    }
  }

  if (heap != nullptr) {
    if (std::atomic_ref<int32_t>(*reinterpret_cast<int32_t*>(heap + 0x08))
            .fetch_sub(1, std::memory_order_acq_rel)
        == 1) {
      void* vtable = nullptr;
      std::memcpy(&vtable, heap, sizeof(vtable));
      reinterpret_cast<void(__fastcall*)(uint8_t*, int32_t)>(
          reinterpret_cast<void**>(vtable)[0])(heap, 1);
    }
  }

  if (pooled) {
    return hr;
  }

  if (alignment_changed) {
    desc->Alignment = 0;
  }
  if (disable && !state.disabled) {
    state.disabled = true;
    renodx::utils::log::w(
        "fate-extra lighting_textures: texture pool allocation failed; Pool Lighting Textures disabled.");
  }
  return state.allocate_texture(pool, desc, clear_value, format, location, initial_state, name);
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
          "fate-extra lighting_textures: main module .text section is unavailable; Pool Lighting Textures unavailable.");
      return;
    }
    const uint8_t* const create_layer_texture_a =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_LAYER_TEXTURE_A_PATTERN);
    const uint8_t* const create_layer_texture_b =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_LAYER_TEXTURE_B_PATTERN);
    const uint8_t* const allocate_texture =
        pattern_scan::FindUniquePattern(text.begin, text.size, ALLOCATE_TEXTURE_PATTERN);
    const uint8_t* const pool_allocate =
        pattern_scan::FindUniquePattern(text.begin, text.size, POOL_ALLOCATE_PATTERN);
    const uint8_t* const create_placed =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_PLACED_RESOURCE_PATTERN);
    const uint8_t* const reset_location =
        pattern_scan::FindUniquePattern(text.begin, text.size, RESET_LOCATION_PATTERN);
    const uint8_t* const set_location_resource =
        pattern_scan::FindUniquePattern(text.begin, text.size, SET_LOCATION_RESOURCE_PATTERN);
    if (create_layer_texture_a == nullptr
        || create_layer_texture_b == nullptr
        || allocate_texture == nullptr
        || pool_allocate == nullptr
        || create_placed == nullptr
        || reset_location == nullptr
        || set_location_resource == nullptr) {
      renodx::utils::log::w(
          "fate-extra lighting_textures: one or more patterns were not found; Pool Lighting Textures unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, allocate_texture, ALLOCATE_TEXTURE_CHECKS)
        || pattern_scan::ResolveCall(text, allocate_texture + 0x56) != reset_location
        || pattern_scan::ResolveCall(text, allocate_texture + 0x145) != pool_allocate
        || pattern_scan::ResolveCall(text, allocate_texture + 0x194) != create_placed
        || pattern_scan::ResolveCall(text, allocate_texture + 0x1CA) != set_location_resource) {
      renodx::utils::log::w(
          "fate-extra lighting_textures: texture allocation fields or calls do not match; Pool Lighting Textures unavailable.");
      return;
    }
    state.create_layer_texture_a =
        reinterpret_cast<CreateLayerTexture>(const_cast<uint8_t*>(create_layer_texture_a));
    state.create_layer_texture_b =
        reinterpret_cast<CreateLayerTexture>(const_cast<uint8_t*>(create_layer_texture_b));
    state.allocate_texture =
        reinterpret_cast<AllocateTexture>(const_cast<uint8_t*>(allocate_texture));
    state.pool_allocate =
        reinterpret_cast<PoolAllocate>(const_cast<uint8_t*>(pool_allocate));
    state.create_placed =
        reinterpret_cast<CreatePlacedResource>(const_cast<uint8_t*>(create_placed));
    state.reset_location =
        reinterpret_cast<ResetLocation>(const_cast<uint8_t*>(reset_location));
    state.set_location_resource =
        reinterpret_cast<SetLocationResource>(const_cast<uint8_t*>(set_location_resource));
  }

  if (state.allocate_texture == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(
            &state.create_layer_texture_a, &HookCreateLayerTextureA),
        renodx::utils::detour::Function(
            &state.create_layer_texture_b, &HookCreateLayerTextureB),
        renodx::utils::detour::Function(&state.allocate_texture, &HookAllocateTexture),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.create_layer_texture_a = nullptr;
    state.create_layer_texture_b = nullptr;
    state.allocate_texture = nullptr;
    state.pool_allocate = nullptr;
    state.create_placed = nullptr;
    state.reset_location = nullptr;
    state.set_location_resource = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra lighting_textures: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.allocate_texture != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(
              &state.create_layer_texture_a, &HookCreateLayerTextureA),
          renodx::utils::detour::Function(
              &state.create_layer_texture_b, &HookCreateLayerTextureB),
          renodx::utils::detour::Function(&state.allocate_texture, &HookAllocateTexture),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra lighting_textures: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::lighting_textures
