/*
 * Copyright (C) 2026 Toru77
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#define DEBUG_LEVEL_0

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "../../mods/shader.hpp"
#include "../../utils/descriptor.hpp"
#include "../../utils/platform.hpp"
#include "../../utils/resource.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/state.hpp"
#include "./options.hpp"
#include "./presentation.hpp"
#include "./streamline.hpp"
#include "./upscaling/upscaling.hpp"
#include "./frame_generation/inputs.hpp"
#include "./frame_generation/dlssg.hpp"
#include "./frame_generation/fsrfg.hpp"

namespace {

namespace options = fate_extra::options;

renodx::mods::shader::CustomShaders custom_shaders = {
    {0xB391BE5E, {.crc32 = 0xB391BE5E, .on_drawn = fate_extra::upscaling::OnTaauDispatched}},
    {0x12301DF1, {.crc32 = 0x12301DF1, .on_drawn = fate_extra::upscaling::OnTaauDispatched}},
    {0x2AB94508, {.crc32 = 0x2AB94508, .on_drawn = fate_extra::frame_generation::OnFinalEncodeDrawn}},
};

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
        .key = "GhostingMarkedPixels",
        .binding = &options::ghosting_marked_pixels,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Anti-Ghosting: Marked Pixels",
        .section = "Upscaling",
        .tooltip = "Less history on pixels the game marks.",
        .is_visible = []() {
          return options::upscaler == static_cast<float>(options::Upscaler::FSR)
                 || options::upscaler == static_cast<float>(options::Upscaler::DLSS);
        },
    },
    new renodx::utils::settings::Setting{
        .key = "GhostingLostMotion",
        .binding = &options::ghosting_lost_motion,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Anti-Ghosting: Lost Motion",
        .section = "Upscaling",
        .tooltip = "Drops history where movement data disappears.",
        .is_visible = []() {
          return options::upscaler == static_cast<float>(options::Upscaler::FSR)
                 || options::upscaler == static_cast<float>(options::Upscaler::DLSS);
        },
    },
    new renodx::utils::settings::Setting{
        .key = "GhostingClamp",
        .binding = &options::ghosting_clamp,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Anti-Ghosting: Moving Objects",
        .section = "Upscaling",
        .tooltip = "Removes old colors from faces and moving objects.",
        .is_visible = []() {
          return options::upscaler == static_cast<float>(options::Upscaler::FSR)
                 || options::upscaler == static_cast<float>(options::Upscaler::DLSS);
        },
    },
    new renodx::utils::settings::Setting{
        .key = "GhostingStrength",
        .binding = &options::ghosting_strength,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 90.f,
        .can_reset = true,
        .label = "Anti-Ghosting Strength",
        .section = "Upscaling",
        .min = 0.f,
        .max = 100.f,
        .is_visible = []() {
          return options::upscaler == static_cast<float>(options::Upscaler::FSR)
                 || options::upscaler == static_cast<float>(options::Upscaler::DLSS);
        },
    },
    new renodx::utils::settings::Setting{
        .key = "GhostingStability",
        .binding = &options::ghosting_stability,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 80.f,
        .can_reset = true,
        .label = "Anti-Ghosting Stability",
        .section = "Upscaling",
        .tooltip = "Higher: steadier thin lines. Lower: less ghosting.",
        .min = 0.f,
        .max = 95.f,
        .is_visible = []() {
          return (options::upscaler == static_cast<float>(options::Upscaler::FSR)
                  || options::upscaler == static_cast<float>(options::Upscaler::DLSS))
                 && options::ghosting_clamp != 0.f;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "GhostingShowMask",
        .binding = &options::ghosting_show_mask,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Show Anti-Ghosting Mask",
        .section = "Upscaling",
        .tooltip = "Red: marked. Green: lost motion. Blue: has movement data.",
        .is_visible = []() {
          return options::upscaler == static_cast<float>(options::Upscaler::FSR)
                 || options::upscaler == static_cast<float>(options::Upscaler::DLSS);
        },
    },
    new renodx::utils::settings::Setting{
        .key = "FrameGeneration",
        .binding = &options::frame_generation,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Frame Generation",
        .section = "Frame Generation",
        .labels = {"Off", "FSR", "DLSS"},
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::TEXT,
        .label = "Needs Game Restart.",
        .section = "Frame Generation",
        .tint = 0xFF4040,
        .is_visible = []() {
          return options::frame_generation != static_cast<float>(options::FrameGeneration::OFF)
                 && options::frame_generation != options::startup_frame_generation;
        },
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
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BULLET,
        .label = "Select TAA in the game options.",
        .section = "Setup",
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BULLET,
        .label = "Add r.TemporalAA.Upsampling=1 to Engine.ini.",
        .section = "Setup",
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BULLET,
        .label = "Set the internal resolution in the game options or Engine.ini.",
        .section = "Setup",
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BULLET,
        .label = "Put the required files next to the game's .exe.",
        .section = "Setup",
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .label = "Required Files",
        .section = "Required Files",
        .on_draw = []() {
          struct RequiredFiles {
            const char* name;
            const char* files;
          };
          static constexpr RequiredFiles required_files[] = {
              {"DLSS", "sl.interposer.dll\nsl.common.dll\nsl.dlss.dll\nnvngx_dlss.dll"},
              {"+ Frame Generation", "sl.dlss_g.dll\nsl.reflex.dll\nsl.pcl.dll\nnvngx_dlssg.dll"},
              {"FSR", "amd_fidelityfx_loader_dx12.dll\namd_fidelityfx_upscaler_dx12.dll"},
              {"+ Frame Generation", "amd_fidelityfx_framegeneration_dx12.dll"},
          };
          if (ImGui::BeginTable("RequiredFiles", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_NoSavedSettings)) {
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
            for (const auto& [name, files] : required_files) {
              ImGui::TableNextRow();
              ImGui::TableSetColumnIndex(0);
              ImGui::TextUnformatted(name);
              ImGui::TableSetColumnIndex(1);
              ImGui::TextUnformatted(files);
            }
            ImGui::EndTable();
          }
          return false;
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Discord",
        .section = "About",
        .group = "button-line-1",
        .on_click = []() {
          renodx::utils::platform::LaunchURL("https://discord.com/invite/renodx");
          return false;
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Patreon",
        .section = "About",
        .group = "button-line-1",
        .on_click = []() {
          renodx::utils::platform::LaunchURL("https://www.patreon.com/c/Toru77");
          return false;
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::TEXT,
        .label = "Addon built by Toru.",
        .section = "About",
    },
};

void OnPresetOff() {
  renodx::utils::settings::UpdateSetting("Upscaler", 0.f);
  renodx::utils::settings::UpdateSetting("FrameGeneration", 0.f);
}

void OnInitSwapchain(reshade::api::swapchain* swapchain, bool resize) {
  if (resize) return;
  if (fate_extra::streamline::state.dlss_supported) return;
  auto* upscaler = renodx::utils::settings::FindSetting("Upscaler");
  if (upscaler != nullptr && upscaler->labels.back() == "DLSS") upscaler->labels.pop_back();
  if (options::upscaler == static_cast<float>(options::Upscaler::DLSS)) {
    renodx::utils::settings::UpdateSetting("Upscaler", static_cast<float>(options::Upscaler::TAAU));
  }
}

void OnDestroyDevice(reshade::api::device* device) {
  if (device == fate_extra::streamline::state.device) {
    fate_extra::streamline::Shutdown();
  }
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
      renodx::utils::settings::open_sections_by_default = false;
      renodx::utils::settings::default_open_sections = {"Upscaling", "Frame Generation", "Setup", "About"};
      renodx::utils::state::use_snapshot = true;
      renodx::utils::descriptor::trace_descriptor_tables = true;
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::presentation::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_swapchain>(fate_extra::frame_generation::OnInitSwapchain);
      reshade::register_event<reshade::addon_event::destroy_swapchain>(fate_extra::frame_generation::fsrfg::OnDestroySwapchain);
      reshade::register_event<reshade::addon_event::destroy_swapchain>(fate_extra::frame_generation::OnDestroySwapchain);
      reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::register_event<reshade::addon_event::execute_command_list>(fate_extra::upscaling::OnExecute);
      reshade::register_event<reshade::addon_event::destroy_command_queue>(fate_extra::upscaling::OnDestroyQueue);
      reshade::register_event<reshade::addon_event::present>(fate_extra::frame_generation::OnPresent);
      reshade::register_event<reshade::addon_event::present>(fate_extra::frame_generation::dlssg::OnPresent);
      reshade::register_event<reshade::addon_event::present>(fate_extra::frame_generation::fsrfg::OnPresent);
      reshade::register_event<reshade::addon_event::present>(fate_extra::upscaling::OnPresent);
      reshade::register_event<reshade::addon_event::finish_present>(fate_extra::frame_generation::dlssg::OnFinishPresent);
      reshade::register_event<reshade::addon_event::barrier>(fate_extra::frame_generation::OnBarrier);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::upscaling::Destroy);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::dlssg::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::fsrfg::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::presentation::OnDestroyDevice);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::presentation::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(fate_extra::frame_generation::OnInitSwapchain);
      reshade::unregister_event<reshade::addon_event::destroy_swapchain>(fate_extra::frame_generation::fsrfg::OnDestroySwapchain);
      reshade::unregister_event<reshade::addon_event::destroy_swapchain>(fate_extra::frame_generation::OnDestroySwapchain);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::unregister_event<reshade::addon_event::execute_command_list>(fate_extra::upscaling::OnExecute);
      reshade::unregister_event<reshade::addon_event::destroy_command_queue>(fate_extra::upscaling::OnDestroyQueue);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::frame_generation::OnPresent);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::frame_generation::dlssg::OnPresent);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::frame_generation::fsrfg::OnPresent);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::upscaling::OnPresent);
      reshade::unregister_event<reshade::addon_event::finish_present>(fate_extra::frame_generation::dlssg::OnFinishPresent);
      reshade::unregister_event<reshade::addon_event::barrier>(fate_extra::frame_generation::OnBarrier);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::upscaling::Destroy);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::dlssg::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::fsrfg::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::presentation::OnDestroyDevice);
      fate_extra::frame_generation::OnDestroyDevice(nullptr);
      fate_extra::upscaling::Destroy(nullptr);
      reshade::unregister_addon(h_module);
      break;
  }

  renodx::utils::settings::Use(fdw_reason, &settings, &OnPresetOff);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    options::startup_frame_generation = options::frame_generation;
  }
  renodx::utils::resource::Use(fdw_reason);
  renodx::mods::shader::Use(fdw_reason, custom_shaders);
  return TRUE;
}
