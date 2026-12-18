/*
 * Copyright (C) 2026 Toru77
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#define DEBUG_LEVEL_0

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "../../utils/settings.hpp"
#include "./options.hpp"

namespace {

namespace options = fate_extra::options;

renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "Upscaler",
        .binding = &options::upscaler,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Upscaler",
        .section = "Upscaling",
        .tooltip = "Replaces Unreal's temporal upsampling. Requires r.TemporalAA.Upsampling=1 in Engine.ini.",
        .labels = {"TAAU (UE)", "FSR", "DLSS"},
    },
    new renodx::utils::settings::Setting{
        .key = "DlssPreset",
        .binding = &options::dlss_preset,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "DLSS Preset",
        .section = "Upscaling",
        .labels = {"Default", "E", "F", "K", "L", "M"},
        .is_visible = []() { return options::upscaler == static_cast<float>(options::Upscaler::DLSS); },
    },
    new renodx::utils::settings::Setting{
        .key = "FrameGeneration",
        .binding = &options::frame_generation,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Frame Generation",
        .section = "Frame Generation",
        .tooltip = "Takes effect after restarting the game.",
        .labels = {"Off", "FSR", "DLSS"},
    },
    new renodx::utils::settings::Setting{
        .key = "DlssFrameMultiplier",
        .binding = &options::dlss_frame_multiplier,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 2.f,
        .can_reset = true,
        .label = "Frame Multiplier",
        .section = "Frame Generation",
        .min = 2.f,
        .max = 4.f,
        .format = "%dx",
        .is_visible = []() { return options::frame_generation == static_cast<float>(options::FrameGeneration::DLSS) && options::dlss_frames_to_generate_max > 1u; },
    },
};

void OnPresetOff() {
  renodx::utils::settings::UpdateSetting("Upscaler", 0.f);
  renodx::utils::settings::UpdateSetting("FrameGeneration", 0.f);
}

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX Fate/EXTRA Record";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX DLSS and FSR upscaling and frame generation for Fate/EXTRA Record";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID lpv_reserved) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(h_module)) return FALSE;
      renodx::utils::settings::global_name = "renodx-fate-extra";
      renodx::utils::settings::use_presets = false;
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_addon(h_module);
      break;
  }

  renodx::utils::settings::Use(fdw_reason, &settings, &OnPresetOff);
  return TRUE;
}
