#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./profiling.hpp"
#endif

namespace fate_extra::upload_pool {

using CreatePool = void*(__fastcall*)(uint8_t* allocator, uint32_t minimum_size);

struct State {
  CreatePool create_pool = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool logged_enlarged = false;
};
inline State state;

inline constexpr std::array<int, 29> CREATE_POOL_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x6C, 0x24, 0x20, 0x41, 0x56, 0x48, 0x83, 0xEC,
    0x20, 0x8B, 0xA9, 0x80, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9, 0x3B, 0xD5, 0x76, 0x33,
};

inline void* __fastcall HookCreatePool(uint8_t* allocator, uint32_t minimum_size) {
  bool enlarged = false;
  if (allocator != nullptr) {
    uint32_t heap_type = 0u;
    uint32_t largest_allocation = 0u;
    uint32_t smallest_block = 0u;
    uint32_t pool_size = 0u;
    std::memcpy(&heap_type, allocator + 0x10, sizeof(heap_type));
    std::memcpy(&largest_allocation, allocator + 0x34, sizeof(largest_allocation));
    std::memcpy(&smallest_block, allocator + 0x7C, sizeof(smallest_block));
    std::memcpy(&pool_size, allocator + 0x80, sizeof(pool_size));
    if (heap_type == 2u
        && largest_allocation == 0x400000u
        && smallest_block == 0x100u
        && (pool_size == 0x800000u || pool_size == 0x4000000u)) {
      enlarged = options::large_upload_pool != 0.f;
      const uint32_t wanted_pool_size = (enlarged ? 0x4000000u : 0x800000u);
      std::memcpy(allocator + 0x80, &wanted_pool_size, sizeof(wanted_pool_size));
#ifdef FATE_EXTRA_TRACY
      {
        const std::unique_lock lock(profiling::frame_stats.mutex);
        profiling::frame_stats.values.upload_pools_created += 1u;
      }
#endif
    }
  }
  void* const result = state.create_pool(allocator, minimum_size);
  if (enlarged && !state.logged_enlarged) {
    state.logged_enlarged = true;
    renodx::utils::log::i("fate-extra upload_pool: first pool created with a 64 MB pool size.");
  }
  return result;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra upload_pool: main module .text section is unavailable; Large Upload Pool unavailable.");
      return;
    }
    const uint8_t* const match = pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_POOL_PATTERN);
    if (match == nullptr) {
      renodx::utils::log::w("fate-extra upload_pool: create pool pattern not found; Large Upload Pool unavailable.");
      return;
    }
    state.create_pool = reinterpret_cast<CreatePool>(const_cast<uint8_t*>(match));
  }

  if (state.create_pool == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.create_pool, &HookCreatePool),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.create_pool = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra upload_pool: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.create_pool != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.create_pool, &HookCreatePool),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra upload_pool: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::upload_pool
