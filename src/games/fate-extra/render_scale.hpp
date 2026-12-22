#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <exception>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::render_scale {

using GetResolutionFraction = float(__fastcall*)();

struct State {
  GetResolutionFraction get_resolution_fraction = nullptr;
  reshade::api::device* device = nullptr;
  int32_t** temporal_aa_upsampling = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 99> RESOLUTION_FRACTION_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58,
    0x00, 0x00, 0x00, 0x33, 0xDB, 0x8B, 0x0D, -1, -1, -1, -1, 0x41, 0xB8, -1, -1, -1,
    -1, 0x48, 0x8B, 0x14, 0xC8, 0x41, 0x8B, 0x04, 0x10, 0x39, 0x05, -1, -1, -1, -1, 0x7F,
    -1, 0x38, 0x1D, -1, -1, -1, -1, 0x48, 0x8B, 0x3D, -1, -1, -1, -1, 0x74, -1,
    0xFF, 0x15, -1, -1, -1, -1, 0x3B, 0x05, -1, -1, -1, -1, 0x0F, 0x95, 0xC3, 0xF3,
    0x0F, 0x10, 0x0C, 0x9F, 0x0F, 0x57, 0xC0, 0xF3, 0x0F, 0x59, 0x0D, -1, -1, -1, -1, 0x0F,
    0x2F, 0xC8, 0x77,
};

inline constexpr std::array<int, 58> TEMPORAL_AA_UPSAMPLING_PATTERN = {
    0x83, 0xBB, -1, -1, -1, -1, 0x02, 0x75, -1, 0x40, 0x38, 0x3D, -1, -1, -1, -1,
    0x48, 0x8B, 0x35, -1, -1, -1, -1, 0x74, -1, 0xFF, 0x15, -1, -1, -1, -1, 0x3B,
    0x05, -1, -1, -1, -1, 0x40, 0x0F, 0x95, 0xC7, 0x83, 0x3C, 0xBE, 0x00, 0x75, -1, 0x48,
    0x8B, 0x03, 0x48, 0x85, 0xC0, 0x74, -1, 0x48, 0x83, 0xB8,
};

inline float __fastcall HookGetResolutionFraction() {
  if (state.temporal_aa_upsampling != nullptr) {
    int32_t* const shadow_values = *state.temporal_aa_upsampling;
    if (shadow_values != nullptr) {
      int32_t* const shadows[] = {&shadow_values[0], &shadow_values[1]};
      for (int32_t* shadow : shadows) {
        std::atomic_ref<int32_t> value(*shadow);
        if (value.load(std::memory_order_relaxed) != 1) {
          value.store(1, std::memory_order_relaxed);
        }
      }
    }
  }
  switch (static_cast<int>(options::internal_resolution)) {
    case static_cast<int>(options::InternalResolution::NATIVE):
      return 1.f;
    case static_cast<int>(options::InternalResolution::QUALITY):
      return 2.f / 3.f;
    case static_cast<int>(options::InternalResolution::BALANCED):
      return 0.58f;
    case static_cast<int>(options::InternalResolution::PERFORMANCE):
      return 0.5f;
    default:
      return state.get_resolution_fraction();
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    switch (text.status) {
      case pattern_scan::MainModuleTextStatus::OK:
        break;
      case pattern_scan::MainModuleTextStatus::MODULE_UNAVAILABLE:
        renodx::utils::log::e("fate-extra render_scale: main module is unavailable; Internal Resolution unavailable.");
        return;
      case pattern_scan::MainModuleTextStatus::INVALID_HEADERS:
        renodx::utils::log::e("fate-extra render_scale: invalid main module headers; Internal Resolution unavailable.");
        return;
      case pattern_scan::MainModuleTextStatus::TEXT_UNAVAILABLE:
        renodx::utils::log::e("fate-extra render_scale: main module .text section is unavailable; Internal Resolution unavailable.");
        return;
    }

    const uint8_t* const resolution_fraction =
        pattern_scan::FindUniquePattern(text.begin, text.size, RESOLUTION_FRACTION_PATTERN);
    if (resolution_fraction == nullptr) {
      renodx::utils::log::w("fate-extra render_scale: resolution fraction pattern not found; Internal Resolution unavailable.");
    } else {
      state.get_resolution_fraction = reinterpret_cast<GetResolutionFraction>(const_cast<uint8_t*>(resolution_fraction));
    }

    const uint8_t* const upsampling_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, TEMPORAL_AA_UPSAMPLING_PATTERN);
    if (upsampling_match == nullptr) {
      renodx::utils::log::w("fate-extra render_scale: TemporalAA upsampling pattern not found; set r.TemporalAA.Upsampling=1 in Engine.ini.");
    } else {
      const uint8_t* const variable = pattern_scan::ResolveRelative(upsampling_match + 19);
      if (variable == nullptr) {
        renodx::utils::log::w("fate-extra render_scale: TemporalAA upsampling variable is outside the main module; automatic upsampling unavailable.");
      } else {
        state.temporal_aa_upsampling = reinterpret_cast<int32_t**>(const_cast<uint8_t*>(variable));
      }
    }
  }

  if (state.get_resolution_fraction == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.get_resolution_fraction, &HookGetResolutionFraction),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.get_resolution_fraction = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra render_scale: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.get_resolution_fraction != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.get_resolution_fraction, &HookGetResolutionFraction),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra render_scale: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target and upsampling address for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::render_scale
