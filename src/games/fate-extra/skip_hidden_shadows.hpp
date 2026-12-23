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
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::skip_hidden_shadows {

using SetupInteractionShadows = void(__fastcall*)(
    uint8_t* renderer, void* rhi_cmd_list, uint8_t* interaction, void* a4, uint8_t a5, void* a6, void* a7);

struct State {
  SetupInteractionShadows setup_interaction_shadows = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 48> SETUP_INTERACTION_SHADOWS_PATTERN = {
    0x48, 0x89, 0x74, 0x24, 0x20, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x4D,
    0x8B, 0x70, 0x08, 0x49, 0x8B, 0xF0, 0x4C, 0x8B, 0xE2, 0x4C, 0x8B, 0xF9, 0x4D, 0x63, 0x56, 0x20,
    0x45, 0x85, 0xD2, 0x74, 0x7D, 0x4C, 0x8B, 0x49, 0x08, 0x41, 0x8B, 0x81, 0x80, 0x26, 0x00, 0x00,
};

inline void __fastcall HookSetupInteractionShadows(
    uint8_t* renderer, void* rhi_cmd_list, uint8_t* interaction, void* a4, uint8_t a5, void* a6, void* a7) {
  if (options::skip_hidden_shadows != 0.f && renderer != nullptr && interaction != nullptr) {
    uint8_t* primitive_scene_info = nullptr;
    std::memcpy(&primitive_scene_info, interaction + 0x08, sizeof(primitive_scene_info));
    int32_t packed_index = -1;
    if (primitive_scene_info != nullptr) {
      std::memcpy(&packed_index, primitive_scene_info + 0x118, sizeof(packed_index));
    }
    uint8_t* views_data = nullptr;
    int32_t views_num = 0;
    std::memcpy(&views_data, renderer + 0xE0, sizeof(views_data));
    std::memcpy(&views_num, renderer + 0xE8, sizeof(views_num));
    if (packed_index >= 0 && views_data != nullptr && views_num > 0 && views_num <= 16) {
      bool visible = false;
      for (int32_t view_index = 0; view_index < views_num; ++view_index) {
        const uint8_t* const view = views_data + static_cast<std::size_t>(view_index) * 0x6860u;
        uint8_t* relevance_data = nullptr;
        int32_t relevance_num = 0;
        std::memcpy(&relevance_data, view + 0x1810, sizeof(relevance_data));
        std::memcpy(&relevance_num, view + 0x1818, sizeof(relevance_num));
        if (relevance_data == nullptr || packed_index >= relevance_num) {
          visible = true;
          break;
        }
        uint32_t flags = 0u;
        std::memcpy(
            &flags, relevance_data + static_cast<std::size_t>(packed_index) * 16u + 8u, sizeof(flags));
        if ((flags & 0x4000u) != 0u) {
          visible = true;
          break;
        }
      }
      if (!visible) return;
    }
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    ZoneScopedN("DynShadow: 3_26977c0");
    state.setup_interaction_shadows(renderer, rhi_cmd_list, interaction, a4, a5, a6, a7);
    return;
  }
#endif
  state.setup_interaction_shadows(renderer, rhi_cmd_list, interaction, a4, a5, a6, a7);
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
          "fate-extra skip_hidden_shadows: main module .text section is unavailable; Skip Hidden Shadows unavailable.");
      return;
    }
    const uint8_t* const setup_interaction_shadows =
        pattern_scan::FindUniquePattern(text.begin, text.size, SETUP_INTERACTION_SHADOWS_PATTERN);
    if (setup_interaction_shadows == nullptr) {
      renodx::utils::log::w(
          "fate-extra skip_hidden_shadows: setup interaction shadows pattern was not found; Skip Hidden Shadows unavailable.");
      return;
    }
    state.setup_interaction_shadows =
        reinterpret_cast<SetupInteractionShadows>(const_cast<uint8_t*>(setup_interaction_shadows));
  }

  if (state.setup_interaction_shadows == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.setup_interaction_shadows, &HookSetupInteractionShadows),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.setup_interaction_shadows = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra skip_hidden_shadows: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.setup_interaction_shadows != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.setup_interaction_shadows, &HookSetupInteractionShadows),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra skip_hidden_shadows: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::skip_hidden_shadows
