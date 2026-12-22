#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::distance_field_atlas {

using namespace std::string_view_literals;

using UpdateAllocations = void(__fastcall*)(void* atlas, void* command_list, int32_t feature_level);
using CreateTexture3D = void*(__fastcall*)(
    void* rhi, void* result, void* command_list, uint32_t size_x, uint32_t size_y, uint32_t size_z,
    uint8_t format, uint32_t mip_count, uint32_t flags, uint32_t access, void* create_info);

struct State {
  UpdateAllocations update_allocations = nullptr;
  CreateTexture3D create_texture = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline thread_local void* active_atlas = nullptr;

inline constexpr std::array<int, 54> UPDATE_ALLOCATIONS_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x8D, 0xAC, 0x24, 0x20, 0xFE, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xE0, 0x02, 0x00, 0x00, 0x48,
    0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x85, 0xD0, 0x01, 0x00, 0x00,
    0x48, 0x8B, 0x81, 0xB0, 0x00, 0x00,
};

inline constexpr std::array<int, 66> CREATE_TEXTURE_3D_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8B, 0x84, 0x24, 0xB0, 0x00,
    0x00, 0x00, 0x45, 0x8B, 0xD9, 0x44, 0x0F, 0xB6, 0x94, 0x24, 0x90, 0x00, 0x00, 0x00, 0x49, 0x8B,
    0xD8, 0x44, 0x8B, 0x8C, 0x24, 0x80, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xFA, 0x48, 0x89, 0x44, 0x24,
    0x40, 0x45, 0x8B, 0xC3, 0x8B, 0x84, 0x24, 0xA0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD3, 0x89, 0x44,
    0x24, 0x38,
};

inline constexpr std::array<pattern_scan::ByteCheck, 4> UPDATE_ALLOCATIONS_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x30u, .bytes = "\x48\x8B\x81\xB0\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x3Eu, .bytes = "\x48\x83\xC1\x38"sv},
    pattern_scan::ByteCheck{.offset = 0x5Au, .bytes = "\x0F\xB7\x51\x12"sv},
    pattern_scan::ByteCheck{.offset = 0xB5Bu, .bytes = "\x41\xFF\x92\xA8\x05\x00\x00"sv},
};

inline void __fastcall HookUpdateAllocations(void* atlas, void* command_list, int32_t feature_level) {
#ifdef FATE_EXTRA_TRACY
  const auto* const bytes = static_cast<const uint8_t*>(atlas);
  int32_t new_meshes = 0;
  int32_t existing = 0;
  void* old_texture = nullptr;
  std::array<uint32_t, 3> contents_before = {};
  if (bytes != nullptr) {
    std::memcpy(&new_meshes, bytes + 0xC8, sizeof(new_meshes));
    std::memcpy(&existing, bytes + 0xD8, sizeof(existing));
    std::memcpy(&old_texture, bytes + 0x18, sizeof(old_texture));
    std::memcpy(contents_before.data(), bytes + 0x28, sizeof(contents_before));
  }
  const auto call_and_report = [&]() {
    active_atlas = atlas;
    state.update_allocations(atlas, command_list, feature_level);
    active_atlas = nullptr;
    if (bytes == nullptr) return;
    void* new_texture = nullptr;
    std::memcpy(&new_texture, bytes + 0x18, sizeof(new_texture));
    if (new_texture == old_texture) return;
    std::array<uint32_t, 3> contents_after = {};
    std::memcpy(contents_after.data(), bytes + 0x28, sizeof(contents_after));
    const auto texture_size = [](const void* texture) -> std::string {
      if (texture == nullptr) return "none";
      std::array<uint32_t, 3> size = {};
      std::memcpy(size.data(), static_cast<const uint8_t*>(texture) + 0x80, sizeof(size));
      return std::format("{}x{}x{}", size[0], size[1], size[2]);
    };
    const std::string message = std::format(
        "Distance field atlas remade: texture {} -> {}, contents before {}x{}x{}, after {}x{}x{}, "
        "{} new meshes, {} existing",
        texture_size(old_texture), texture_size(new_texture),
        contents_before[0], contents_before[1], contents_before[2],
        contents_after[0], contents_after[1], contents_after[2],
        new_meshes, existing);
    TracyMessage(message.data(), message.size());
  };
  if (new_meshes > 0) {
    ZoneScopedN("Update distance field atlas");
    call_and_report();
    return;
  }
  call_and_report();
#else
  active_atlas = atlas;
  state.update_allocations(atlas, command_list, feature_level);
  active_atlas = nullptr;
#endif
}

inline void* __fastcall HookCreateTexture3D(
    void* rhi, void* result, void* command_list, uint32_t size_x, uint32_t size_y, uint32_t size_z,
    uint8_t format, uint32_t mip_count, uint32_t flags, uint32_t access, void* create_info) {
  uint32_t depth = size_z;
  if (active_atlas != nullptr && options::keep_atlas_room != 0.f) {
    const auto* const atlas = static_cast<const uint8_t*>(active_atlas);
    const void* layout = nullptr;
    std::memcpy(&layout, atlas + 0xB0, sizeof(layout));
    const auto* const layout_bytes =
        (layout != nullptr) ? static_cast<const uint8_t*>(layout) : (atlas + 0x38);
    uint16_t max_depth = 0;
    std::memcpy(&max_depth, layout_bytes + 0x12, sizeof(max_depth));
    depth = std::max(std::min(size_z + 64u, static_cast<uint32_t>(max_depth)), size_z);
  }
  return state.create_texture(
      rhi, result, command_list, size_x, size_y, depth, format, mip_count, flags, access, create_info);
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
          "fate-extra distance_field_atlas: main module .text section is unavailable; Distance Field Atlas Room unavailable.");
      return;
    }
    const uint8_t* const update_allocations =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_ALLOCATIONS_PATTERN);
    const uint8_t* const create_texture =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_TEXTURE_3D_PATTERN);
    if (update_allocations == nullptr || create_texture == nullptr) {
      renodx::utils::log::w(
          "fate-extra distance_field_atlas: one or more patterns were not found; Distance Field Atlas Room unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, update_allocations, UPDATE_ALLOCATIONS_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra distance_field_atlas: update allocations checks do not match; Distance Field Atlas Room unavailable.");
      return;
    }
    state.update_allocations =
        reinterpret_cast<UpdateAllocations>(const_cast<uint8_t*>(update_allocations));
    state.create_texture =
        reinterpret_cast<CreateTexture3D>(const_cast<uint8_t*>(create_texture));
  }

  if (state.update_allocations == nullptr || state.create_texture == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.update_allocations, &HookUpdateAllocations),
        renodx::utils::detour::Function(&state.create_texture, &HookCreateTexture3D),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.update_allocations = nullptr;
    state.create_texture = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra distance_field_atlas: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.update_allocations != nullptr && state.create_texture != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.update_allocations, &HookUpdateAllocations),
          renodx::utils::detour::Function(&state.create_texture, &HookCreateTexture3D),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra distance_field_atlas: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::distance_field_atlas
