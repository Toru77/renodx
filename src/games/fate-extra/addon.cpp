/*
 * Copyright (C) 2026 Toru77
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#define DEBUG_LEVEL_0

#include <atomic>

#include <embed/0xB5740866.h>
#include <embed/0xCFB19DC1.h>
#include <embed/0xDC3991AB.h>
#include <embed/0xFFE9E42C.h>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "../../mods/shader.hpp"
#include "../../utils/descriptor.hpp"
#include "../../utils/platform.hpp"
#include "../../utils/resource.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/state.hpp"
#include "./animation_values.hpp"
#include "./bone_upload.hpp"
#include "./buffer_updates.hpp"
#include "./character_movement.hpp"
#include "./character_shadows.hpp"
#include "./check_reflections.hpp"
#include "./chromatic_aberration.hpp"
#include "./custom_fov.hpp"
#include "./cutscene_state.hpp"
#include "./delay_battle_start.hpp"
#include "./descriptor_tracking.hpp"
#include "./distance_field_atlas.hpp"
#include "./distance_field_objects.hpp"
#include "./early_files.hpp"
#include "./early_light_textures.hpp"
#include "./early_menus.hpp"
#include "./early_textures.hpp"
#include "./engine_settings.hpp"
#include "./event_scripts.hpp"
#include "./feedback_buffer.hpp"
#include "./field_objects.hpp"
#include "./film_grain.hpp"
#include "./font_setup.hpp"
#include "./game_tick.hpp"
#include "./hidden_objects.hpp"
#include "./keep_screen_textures.hpp"
#include "./last_text_only.hpp"
#include "./letter_reuse.hpp"
#include "./light_interactions.hpp"
#include "./lighting_textures.hpp"
#include "./lighting_updates.hpp"
#include "./lod_distance.hpp"
#include "./material_copies.hpp"
#include "./material_updates.hpp"
#include "./memory_cleanup.hpp"
#include "./object_updates.hpp"
#include "./options.hpp"
#include "./outline_fade.hpp"
#include "./outline_poses.hpp"
#include "./overlap_cache.hpp"
#include "./portraits.hpp"
#include "./presentation.hpp"
#include "./raw_mouse.hpp"
#include "./render_scale.hpp"
#include "./render_target_wait.hpp"
#include "./render_texture_pool.hpp"
#include "./render_thread_stop.hpp"
#include "./resource_tracking.hpp"
#include "./scene_texture_early.hpp"
#include "./scene_texture_size.hpp"
#include "./shader_rules.hpp"
#include "./skeleton_updates.hpp"
#include "./skip_hidden_reflections.hpp"
#include "./skip_hidden_shadows.hpp"
#include "./skip_intro_logos.hpp"
#include "./split_object_setup.hpp"
#include "./spread_loading.hpp"
#include "./streamline.hpp"
#include "./texture_loading.hpp"
#include "./texture_unpacking.hpp"
#include "./turbo_battle.hpp"
#include "./upload_pages.hpp"
#include "./upload_pool.hpp"
#include "./upscaling/upscaling.hpp"
#include "./view_distance.hpp"
#include "./visible_characters.hpp"
#include "./frame_generation/inputs.hpp"
#include "./frame_generation/dlssg.hpp"
#include "./frame_generation/fsrfg.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./character_file_stats.hpp"
#include "./cleanup_stats.hpp"
#include "./crowd_move_stats.hpp"
#include "./frame_images.hpp"
#include "./map_part_stats.hpp"
#include "./material_rebuild_stats.hpp"
#include "./profiling.hpp"
#include "./scene_stats.hpp"
#include "./script_stats.hpp"
#include "./slow_work_stats.hpp"
#include "./smooth_cutscenes.hpp"
#include "./update_stats.hpp"
#endif

namespace {

namespace options = fate_extra::options;
namespace shader_rules = fate_extra::shader_rules;

std::atomic<bool> hdr10_swapchain{false};

bool ShouldReplaceHdrFade(reshade::api::command_list* /*cmd_list*/) {
  return hdr10_swapchain.load(std::memory_order_acquire)
         && (options::hdr_fade_fix != 0.f);
}

#ifndef FATE_EXTRA_TRACY
void ApplyCpuOptimizations(float value) {
  options::fast_bone_upload = value;
  options::skip_render_target_wait = value;
  options::fast_light_interactions = value;
  options::fast_material_updates = value;
  options::parallel_material_updates = value;
  options::fast_material_copies = value;
  options::fast_buffer_updates = value;
  options::skip_unchanged_objects = value;
  options::reuse_feedback_buffer = value;
  options::skip_render_thread_stop = value;
  options::large_upload_pool = value;
  options::skip_hidden_skeletons = value;
  options::keep_scene_texture_size = value;
  options::pool_lighting_textures = value;
  options::keep_atlas_room = value;
  options::size_object_list_once = value;
  options::split_object_setup = value;
  options::spread_loading = value;
  options::add_lighting_part_first = value;
  options::delay_battle_start = value;
  options::batch_lighting_updates = value;
  options::rebuild_only_changed_lighting = value;
  options::remove_hidden_objects_early = value;
  options::spread_memory_cleanup = value;
  options::hold_memory_cleanup = value;
  options::restore_field_objects_one_by_one = value;
  options::create_textures_early = value;
  options::create_light_textures_early = value;
  options::keep_render_textures = value;
  options::keep_upload_memory = value;
  options::load_files_early = value;
  options::build_menus_early = value;
  options::check_reflections_first = value;
  options::keep_screen_textures = value;
  options::skip_hidden_reflections = value;
  options::skip_hidden_shadows = value;
  options::character_shadows = value;
  options::reuse_overlap_results = value;
  options::size_scene_textures_early = value;
  options::build_only_last_text = value;
  options::prepare_fonts_once = value;
  options::update_visible_characters_first = value;
  options::reuse_subtitle_letters = value;
  options::skip_unchanged_animation_values = value;
  options::split_subtitle_work = value;
  options::slow_event_scripts = value;
  options::unpack_textures_on_one_core = value;
  options::loading_settings = value;
  options::texture_streaming_settings = value;
  options::memory_cleanup_settings = value;
  options::shader_precompile_settings = value;
  options::file_reading_settings = value;
  options::cpu_gpu_settings = value;
  options::motion_blur_settings = value;
  options::sky_settings = value;
  options::scene_color_settings = value;
}
#endif

renodx::mods::shader::CustomShaders custom_shaders = {
    {shader_rules::UPSCALING_HASHES[0],
     {.crc32 = shader_rules::UPSCALING_HASHES[0], .on_drawn = fate_extra::upscaling::OnTaauDispatched}},
    {shader_rules::UPSCALING_HASHES[1],
     {.crc32 = shader_rules::UPSCALING_HASHES[1], .on_drawn = fate_extra::upscaling::OnTaauDispatched}},
    {shader_rules::FINAL_ENCODE_HASH,
     {.crc32 = shader_rules::FINAL_ENCODE_HASH, .on_drawn = fate_extra::frame_generation::OnFinalEncodeDrawn}},
    {shader_rules::DEPTH_HASH, {.crc32 = shader_rules::DEPTH_HASH, .code = __0xDC3991AB}},
    {shader_rules::ARENA_FADE_HASH, {.crc32 = shader_rules::ARENA_FADE_HASH, .code = __0xB5740866, .on_replace = ShouldReplaceHdrFade}},
    {shader_rules::RADIAL_FADE_HASH, {.crc32 = shader_rules::RADIAL_FADE_HASH, .code = __0xCFB19DC1, .on_replace = ShouldReplaceHdrFade}},
    {shader_rules::MASK_FADE_HASH, {.crc32 = shader_rules::MASK_FADE_HASH, .code = __0xFFE9E42C, .on_replace = ShouldReplaceHdrFade}},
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
        .tooltip = "Replaces Unreal's temporal upsampling.",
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
        .key = "InternalResolution",
        .binding = &options::internal_resolution,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Internal Resolution",
        .section = "Upscaling",
        .labels = {"Game Setting", "Native (100%)", "Quality (67%)", "Balanced (58%)", "Performance (50%)"},
        .is_visible = []() { return fate_extra::render_scale::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SmoothPortraits",
        .binding = &options::smooth_portraits,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Smooth Portraits",
        .section = "Characters",
        .tooltip = "Draws dialogue portraits at higher resolution and smooths their edges. Uses about 32 MB of video memory at 2x and 73 MB at 3x at the usual portrait size.",
        .labels = {"Off", "2x", "3x"},
    },
    new renodx::utils::settings::Setting{
        .key = "FadeCharacterOutlines",
        .binding = &options::fade_outlines,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Fade Character Outlines",
        .section = "Characters",
        .tooltip = "Character outlines shrink away smoothly near the distance where the game removes them, instead of popping. The distance itself does not change.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::outline_fade::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SmoothCharacterMovement",
        .binding = &options::smooth_movement,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Smooth Character Movement",
        .section = "Movement",
        .tooltip = "Your character walks when you push the stick lightly and speeds up smoothly to a run. Starting, stopping, U-turns and jumps are smoother. Works for both main characters.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::game_objects::state.initialized
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "WalkKey",
        .binding = &options::walk_key,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Walk Key",
        .section = "Movement",
        .tooltip = "Hold this key to walk with the keyboard. Release it to run again.",
        .labels = {"Off", "Left Alt", "Caps Lock", "C", "X"},
        .is_enabled = []() { return options::smooth_movement != 0.f; },
        .is_visible = []() {
          return fate_extra::game_objects::state.initialized
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "LeftStickDeadZone",
        .binding = &options::left_stick_dead_zone,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 10.f,
        .can_reset = true,
        .label = "Left Stick Dead Zone",
        .section = "Movement",
        .tooltip = "How far you must push the left stick before your character moves. 25% is the game's own value. If your character moves by itself, raise it.",
        .min = 0.f,
        .max = 25.f,
        .format = "%d%%",
        .is_visible = []() {
          return fate_extra::game_objects::state.initialized
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "RightStickDeadZone",
        .binding = &options::right_stick_dead_zone,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 10.f,
        .can_reset = true,
        .label = "Right Stick Dead Zone",
        .section = "Movement",
        .tooltip = "How far you must push the right stick before the camera moves. 25% is the game's own value. If the camera moves by itself, raise it.",
        .min = 0.f,
        .max = 25.f,
        .format = "%d%%",
        .is_visible = []() {
          return fate_extra::game_objects::state.initialized
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "LodDistance",
        .binding = &options::lod_distance,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "LOD Distance",
        .section = "Level of Detail",
        .tooltip = "Keeps detailed models and plants visible further away. Game leaves the game's own setting unchanged. Higher options cost more performance.",
        .labels = {"Game", "High", "Very High", "Epic"},
        .is_visible = []() {
          return fate_extra::lod_distance::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "ViewDistance",
        .binding = &options::view_distance,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "View Distance",
        .section = "Level of Detail",
        .tooltip = "How far away objects and plants are still drawn. Game leaves the game's own setting unchanged. Higher options cost more performance.",
        .labels = {"Game", "x2", "x3"},
        .is_visible = []() {
          return fate_extra::view_distance::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "CustomFOV",
        .binding = &options::custom_fov,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Custom FOV",
        .section = "Camera",
        .tooltip = "Normal play only; cutscenes, talks and battles keep the game's own. On uses Camera FOV; Off returns to the game's view.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::custom_fov::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "CameraFOV",
        .binding = &options::camera_fov,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 70.f,
        .can_reset = true,
        .label = "Camera FOV",
        .section = "Camera",
        .tooltip = "Horizontal field of view in degrees in normal play only; cutscenes, talks and battles keep the game's own.",
        .min = 40.f,
        .max = 110.f,
        .format = "%.0f",
        .is_visible = []() {
          return fate_extra::custom_fov::state.installed
                 && fate_extra::game_tick::state.installed
                 && options::custom_fov != 0.f;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "RawMouseInput",
        .binding = &options::raw_mouse,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Raw Mouse Input",
        .section = "Camera",
        .tooltip = "The camera turns exactly as far as you move the mouse, without the game's speed limit, dead zone, acceleration and mouse smoothing. Does not change controllers.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::raw_mouse::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "MouseSensitivity",
        .binding = &options::mouse_sensitivity,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 100.f,
        .can_reset = true,
        .label = "Mouse Sensitivity",
        .section = "Camera",
        .tooltip = "Works together with the game's own mouse sensitivity.",
        .min = 10.f,
        .max = 400.f,
        .format = "%d%%",
        .is_visible = []() {
          return fate_extra::raw_mouse::state.installed
                 && fate_extra::game_tick::state.installed
                 && options::raw_mouse != 0.f;
        },
    },
#ifdef FATE_EXTRA_TRACY
    new renodx::utils::settings::Setting{
        .key = "SmoothCutscenes",
        .binding = &options::smooth_cutscenes,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Smooth Cutscenes",
        .section = "Camera",
        .tooltip = "Interpolates stepped Sequencer camera/transform keys and skeletal animation holds in cutscenes.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::smooth_cutscenes::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "LoopCutscene",
        .binding = &options::loop_cutscene,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Loop Cutscene",
        .section = "Camera",
        .tooltip = "Loops the active Level Sequence cutscene for A/B testing.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::smooth_cutscenes::state.installed; },
    },
#endif
    new renodx::utils::settings::Setting{
        .key = "TurboBattle",
        .binding = &options::turbo_battle,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Turbo Battle",
        .section = "Battle",
        .tooltip = "Speeds up battles with Battle Speed and Enemy Turn Speed. Music, voices and sound effects keep their normal speed; voice lines can be cut off.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::turbo_battle::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "BattleSpeed",
        .binding = &options::battle_speed,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 4.f,
        .can_reset = true,
        .label = "Battle Speed",
        .section = "Battle",
        .tooltip = "Speed of the battle outside enemy turns. 1x speeds up only enemy turns.",
        .labels = {"1x", "1.25x", "1.5x", "1.75x", "2x", "2.25x", "2.5x", "2.75x", "3x"},
        .is_visible = []() {
          return fate_extra::turbo_battle::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "EnemyTurnSpeed",
        .binding = &options::enemy_turn_speed,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 4.f,
        .can_reset = true,
        .label = "Enemy Turn Speed",
        .section = "Battle",
        .tooltip = "Speed while enemies act.",
        .labels = {"1x", "1.25x", "1.5x", "1.75x", "2x", "2.25x", "2.5x", "2.75x", "3x"},
        .is_visible = []() {
          return fate_extra::turbo_battle::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "TurboKey",
        .binding = &options::turbo_key,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Turbo Key",
        .section = "Battle",
        .tooltip = "Press in battle to turn Turbo Battle on or off.",
        .labels = {"Off", "Caps Lock", "Tab"},
        .is_visible = []() {
          return fate_extra::turbo_battle::state.installed
                 && fate_extra::game_tick::state.installed
                 && fate_extra::turbo_battle::state.is_pressed != nullptr;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "TurboButton",
        .binding = &options::turbo_button,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Turbo Button",
        .section = "Battle",
        .tooltip = "Press on the gamepad in battle to turn Turbo Battle on or off.",
        .labels = {"Off", "Select"},
        .is_visible = []() {
          return fate_extra::turbo_battle::state.installed
                 && fate_extra::game_tick::state.installed
                 && fate_extra::turbo_battle::state.is_pressed != nullptr;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "ChromaticAberration",
        .binding = &options::chromatic_aberration,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Chromatic Aberration",
        .section = "Post Processing",
        .tooltip = "Color fringes at the edges of the picture. On leaves the game's own setting unchanged; Off removes them.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::chromatic_aberration::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "FilmGrain",
        .binding = &options::film_grain,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Film Grain",
        .section = "Post Processing",
        .tooltip = "The game's static noise over the picture. On leaves the game's own setting unchanged; Off removes it.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::film_grain::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
#ifdef FATE_EXTRA_TRACY
    new renodx::utils::settings::Setting{
        .key = "HdrFadeFix",
        .binding = &options::hdr_fade_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "HDR Fade Fix",
        .section = "Post Processing",
        .tooltip = "Caps the post-process screen fade to 100 nits in HDR10 instead of blasting full peak brightness.",
        .labels = {"Off", "On"},
    },
#endif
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
        .key = "SkipIntroLogos",
        .binding = &options::skip_intro_logos,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Skip Intro Logos",
        .section = "Startup",
        .tooltip = "Skips the intro logos when the game starts.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::skip_intro_logos::state.installed; },
    },
#ifdef FATE_EXTRA_TRACY
    new renodx::utils::settings::Setting{
        .key = "FastBoneUpload",
        .binding = &options::fast_bone_upload,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Fast Bone Upload",
        .section = "Performance",
        .tooltip = "Replaces the game's bone upload copy with a faster one.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::bone_upload::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SkipRenderTargetWait",
        .binding = &options::skip_render_target_wait,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Skip Render Target Wait",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::render_target_wait::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "FastLightInteractions",
        .binding = &options::fast_light_interactions,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Fast Light Interactions",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::light_interactions::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "FastMaterialUpdates",
        .binding = &options::fast_material_updates,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Fast Material Updates",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::material_updates::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "ParallelMaterialUpdates",
        .binding = &options::parallel_material_updates,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Parallel Material Updates",
        .section = "Performance",
        .tooltip = "Evaluates material values on several CPU cores, which shortens the stutter when materials change, such as at a battle start or a cutscene camera cut.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::material_updates::state.parallel_available; },
    },
    new renodx::utils::settings::Setting{
        .key = "FastMaterialCopies",
        .binding = &options::fast_material_copies,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Fast Material Copies",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::material_copies::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "FastBufferUpdates",
        .binding = &options::fast_buffer_updates,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Fast Buffer Updates",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::buffer_updates::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SkipUnchangedObjects",
        .binding = &options::skip_unchanged_objects,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Skip Unchanged Objects",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::object_updates::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "ReuseFeedbackBuffer",
        .binding = &options::reuse_feedback_buffer,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Reuse Feedback Buffer",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::feedback_buffer::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SkipRenderThreadStop",
        .binding = &options::skip_render_thread_stop,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Skip Render Thread Stop",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::render_thread_stop::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "LargeUploadPool",
        .binding = &options::large_upload_pool,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Large Upload Pool",
        .section = "Performance",
        .tooltip = "Uses one large 64 MB upload pool instead of several 8 MB pools. A change fully applies after a game restart.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::upload_pool::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SkipHiddenSkeletons",
        .binding = &options::skip_hidden_skeletons,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Skip Hidden Skeletons",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::skeleton_updates::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "KeepSceneTextureSize",
        .binding = &options::keep_scene_texture_size,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Keep Scene Texture Size",
        .section = "Performance",
        .tooltip = "Keeps the game's render textures at the largest size used, which avoids a stutter when dialogue portraits appear and disappear. Uses more video memory.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::scene_texture_size::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "PoolLightingTextures",
        .binding = &options::pool_lighting_textures,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Pool Lighting Textures",
        .section = "Performance",
        .tooltip = "Creates a new map's lighting textures in the game's own texture pool, which shortens the stutter when a battle or area loads.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::lighting_textures::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "KeepAtlasRoom",
        .binding = &options::keep_atlas_room,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Keep Atlas Room",
        .section = "Performance",
        .tooltip = "Keeps spare room in the distance field atlas, which avoids rebuilding it when it fills up. Uses 32 MB more video memory.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::distance_field_atlas::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SizeObjectListOnce",
        .binding = &options::size_object_list_once,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Size Object List Once",
        .section = "Performance",
        .tooltip = "Gives the distance field object list its full size at once, instead of growing and copying it many times.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::distance_field_objects::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SplitObjectSetup",
        .binding = &options::split_object_setup,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Split Object Setup",
        .section = "Performance",
        .tooltip = "Shares the work of adding new objects to the scene between more CPU cores, which shortens the stutter when a battle or a new area starts.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::split_object_setup::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SpreadBattleLoading",
        .binding = &options::spread_loading,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Spread Battle Loading",
        .section = "Performance",
        .tooltip = "Spreads the heavy steps of a battle start or area load over a few frames, which shortens the stutter. The map can appear a few frames later.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::spread_loading::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "AddLightingPartFirst",
        .binding = &options::add_lighting_part_first,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Add Lighting Part First",
        .section = "Performance",
        .tooltip = "Adds the map part with the baked lighting before the other parts, so the game does not build them twice.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::spread_loading::state.installed
                 && fate_extra::lighting_part_first::state.available;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "DelayBattleStart",
        .binding = &options::delay_battle_start,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Delay Battle Start",
        .section = "Performance",
        .tooltip = "Starts a battle one frame after its last character is loaded, which shortens the stutter.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::delay_battle_start::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "BatchLightingUpdates",
        .binding = &options::batch_lighting_updates,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Batch Lighting Updates",
        .section = "Performance",
        .tooltip = "Updates all objects at once, and only once per frame, when the game switches maps.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::lighting_updates::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "RebuildOnlyChangedLighting",
        .binding = &options::rebuild_only_changed_lighting,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Rebuild Only Changed Lighting",
        .section = "Performance",
        .tooltip = "When the game switches maps, only rebuilds objects whose lighting changed. Needs Batch Lighting Updates.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::lighting_updates::state.installed
                 && fate_extra::lighting_updates::state.keep_unchanged_available;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "RemoveHiddenObjectsEarly",
        .binding = &options::remove_hidden_objects_early,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Remove Hidden Objects Early",
        .section = "Performance",
        .tooltip = "Takes hidden map objects out of the scene as soon as the map switches, so the next frame does not have to wait for it.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::hidden_objects::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SpreadMemoryCleanup",
        .binding = &options::spread_memory_cleanup,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Spread Memory Cleanup",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::memory_cleanup::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "HoldMemoryCleanup",
        .binding = &options::hold_memory_cleanup,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Hold Memory Cleanup In Cutscenes",
        .section = "Performance",
        .tooltip = "Moves the game's timed memory cleanup to the end of a cutscene.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::memory_cleanup::state.hold_available; },
    },
    new renodx::utils::settings::Setting{
        .key = "RestoreFieldObjectsOneByOne",
        .binding = &options::restore_field_objects_one_by_one,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Restore Field Objects One By One",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::field_objects::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "CreateTexturesEarly",
        .binding = &options::create_textures_early,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Create Textures Early",
        .section = "Performance",
        .tooltip = "Creates the textures a battle needs ahead of time, which shortens the battle start stutter. Learns them in the first battle. Uses a little more video memory.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::early_textures::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "CreateLightTexturesEarly",
        .binding = &options::create_light_textures_early,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Create Light Textures Early",
        .section = "Performance",
        .tooltip = "Creates the light textures of a loaded map while it waits hidden, instead of when it is shown.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::spread_loading::state.installed
                 && fate_extra::early_light_textures::state.available;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "KeepRenderTextures",
        .binding = &options::keep_render_textures,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Keep Render Textures",
        .section = "Performance",
        .tooltip = "Keeps up to 384 MB of screen textures the game stopped using a moment ago, instead of deleting and creating them again. Shortens stutters when cutscene cameras switch. Steps aside when video memory runs low.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::render_texture_pool::state.available; },
    },
    new renodx::utils::settings::Setting{
        .key = "KeepUploadMemory",
        .binding = &options::keep_upload_memory,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Keep Upload Memory",
        .section = "Performance",
        .tooltip = "Keeps more of the memory used for loading textures instead of freeing it, which avoids stutters while textures load. Uses up to 44 MB more system memory.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::upload_pages::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "LoadFilesEarly",
        .binding = &options::load_files_early,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Load Files Early",
        .section = "Performance",
        .tooltip = "Loads the files of pop-ups, notifications and menus in the background before they are needed, which shortens the stutter when they appear. Uses more memory.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::early_files::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "BuildMenusEarly",
        .binding = &options::build_menus_early,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Build Menus Early",
        .section = "Performance",
        .tooltip = "Builds slow menu parts, such as the battle buttons, a few at a time before they are needed, which shortens the stutter when the menu appears.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::early_menus::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "CheckReflectionsFirst",
        .binding = &options::check_reflections_first,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Check Reflections First",
        .section = "Performance",
        .tooltip = "Waits up to a few frames for the visibility check before drawing a mirror or floor reflection that just came into view. Hidden reflections are then never drawn. A visible one can appear slightly later.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::check_reflections::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "KeepScreenTextures",
        .binding = &options::keep_screen_textures,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Keep Screen Textures",
        .section = "Performance",
        .tooltip = "Keeps the game's screen and shadow textures when a new part of the map loads. The game frees and recreates all of them each time, which causes a stutter. The engine still removes unused textures when memory goes over its limit.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::keep_screen_textures::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SkipHiddenReflections",
        .binding = &options::skip_hidden_reflections,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Skip Hidden Reflection Objects",
        .section = "Performance",
        .tooltip = "Prepares only the objects and shadows that a mirror can actually show. The game prepares everything in the whole view for each mirror, even for a small one. Floor reflections are not changed.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::skip_hidden_reflections::state.installed && fate_extra::check_reflections::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SkipHiddenShadows",
        .binding = &options::skip_hidden_shadows,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Skip Hidden Shadows",
        .section = "Performance",
        .tooltip = "Skips per-object dynamic shadow setup for objects not visible in the camera view.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::skip_hidden_shadows::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "CreateCharacterShadowsWhenNeeded",
        .binding = &options::character_shadows,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Create Character Shadows When Needed",
        .section = "Performance",
        .tooltip = "Creates a character's shadow texture when the character is first needed (unpacked) instead of when it appears, which shortens the stutter when characters appear.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::character_shadows::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "ReuseOverlapResults",
        .binding = &options::reuse_overlap_results,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Reuse Overlap Results",
        .section = "Performance",
        .tooltip = "Reuses the answer when a game script asks which characters are inside the same area several times in one update. Shortens stutters when cutscene cameras switch.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::overlap_cache::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SizeSceneTexturesEarly",
        .binding = &options::size_scene_textures_early,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Size Scene Textures Early",
        .section = "Performance",
        .tooltip = "Creates the game's render textures at the largest size used before (for example by dialogue portraits) when the game starts, so the first portrait does not stutter. Remembers the size per screen resolution. Uses the same video memory as after the first portrait.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::scene_texture_early::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "BuildOnlyLastText",
        .binding = &options::build_only_last_text,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Build Only Last Text",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::last_text_only::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "PrepareFontsOnce",
        .binding = &options::prepare_fonts_once,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Prepare Fonts Once",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::font_setup::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "UpdateVisibleCharactersFirst",
        .binding = &options::update_visible_characters_first,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Update Visible Characters First",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::visible_characters::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "ReuseSubtitleLetters",
        .binding = &options::reuse_subtitle_letters,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Reuse Subtitle Letters",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::letter_reuse::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SkipUnchangedAnimationValues",
        .binding = &options::skip_unchanged_animation_values,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Skip Unchanged Animation Values",
        .section = "Performance",
        .tooltip = "Skips sending animation values to material slots that already hold the same value.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::animation_values::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SplitSubtitleWork",
        .binding = &options::split_subtitle_work,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Split Subtitle Work",
        .section = "Performance",
        .tooltip = "Builds subtitle lines after the layout tick, spreading their work over two frames.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::last_text_only::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "SlowEventScripts",
        .binding = &options::slow_event_scripts,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Slow Event Scripts In Cutscenes",
        .section = "Performance",
        .tooltip = "Runs the interact and look-at scripts of characters on every 8th frame while a cutscene plays.",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::event_scripts::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "UnpackTexturesOnOneCore",
        .binding = &options::unpack_textures_on_one_core,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Unpack Textures On One Core",
        .section = "Performance",
        .labels = {"Off", "On"},
        .is_visible = []() { return fate_extra::texture_unpacking::state.installed; },
    },
    new renodx::utils::settings::Setting{
        .key = "TestVideoMemory",
        .binding = &options::test_video_memory,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Test Video Memory",
        .section = "Performance",
        .tooltip = "Makes our memory limits act as if the graphics card had less memory. For testing.",
        .labels = {"Off", "8 GB", "6 GB"},
    },
    new renodx::utils::settings::Setting{
        .key = "LoadingSettings",
        .binding = &options::loading_settings,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Loading Settings",
        .section = "Performance",
        .tooltip = "Sets how much time per frame the game may spend on loading and on adding and removing map parts.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::engine_settings::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "TextureStreamingSettings",
        .binding = &options::texture_streaming_settings,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Texture Streaming Settings",
        .section = "Performance",
        .tooltip = "Spreads texture loading over more frames and keeps the texture pool within video memory.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::engine_settings::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "MemoryCleanupSettings",
        .binding = &options::memory_cleanup_settings,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Memory Cleanup Settings",
        .section = "Performance",
        .tooltip = "Sets how often the game cleans up memory, how long each step may take and when it cleans up sooner because memory is low.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::engine_settings::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "ShaderPrecompileSettings",
        .binding = &options::shader_precompile_settings,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Shader Precompile Settings",
        .section = "Performance",
        .tooltip = "Sets how many shader pipelines from the game's cache file are prepared per frame.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::engine_settings::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "FileReadingSettings",
        .binding = &options::file_reading_settings,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "File Reading Settings",
        .section = "Performance",
        .tooltip = "Lets the game read files in larger and more parallel requests and keep more read-ahead data.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::engine_settings::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "CpuGpuSettings",
        .binding = &options::cpu_gpu_settings,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "CPU And GPU Settings",
        .section = "Performance",
        .tooltip = "Updates animations on worker threads, tests visibility at half resolution, fills command lists longer and gives the skin cache more memory.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::engine_settings::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "MotionBlurSettings",
        .binding = &options::motion_blur_settings,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Motion Blur Settings",
        .section = "Performance",
        .tooltip = "Limits motion blur length and sets how it is calculated.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::engine_settings::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "SkySettings",
        .binding = &options::sky_settings,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Sky Settings",
        .section = "Performance",
        .tooltip = "Uses the full quality sky at the highest effects quality, with more samples.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::engine_settings::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "SceneColorSettings",
        .binding = &options::scene_color_settings,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Scene Color Settings",
        .section = "Performance",
        .tooltip = "Uses 16-bit scene color for less banding. Needs more video memory.",
        .labels = {"Off", "On"},
        .is_visible = []() {
          return fate_extra::engine_settings::state.installed
                 && fate_extra::game_tick::state.installed;
        },
    },
#else
    new renodx::utils::settings::Setting{
        .key = "CpuOptimizations",
        .binding = &options::cpu_optimizations,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .can_reset = true,
        .label = "CPU Optimizations",
        .section = "Performance",
        .tooltip = "Enables all CPU and frame-pacing optimizations.",
        .labels = {"Off", "On"},
        .on_change_value = [](float /*previous*/, float current) {
          ApplyCpuOptimizations(current);
        },
    },
#endif
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BULLET,
        .label = "Select TAA in the game options.",
        .section = "Setup",
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BULLET,
        .label = "Add r.TemporalAA.Upsampling=1 to Engine.ini.",
        .section = "Setup",
        .is_visible = []() { return !fate_extra::render_scale::state.installed || fate_extra::render_scale::state.temporal_aa_upsampling == nullptr; },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BULLET,
        .label = "Set the internal resolution in the game options.",
        .section = "Setup",
        .is_visible = []() { return !fate_extra::render_scale::state.installed; },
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
  renodx::utils::settings::UpdateSetting("InternalResolution", 0.f);
  renodx::utils::settings::UpdateSetting("FrameGeneration", 0.f);
}

void OnInitSwapchain(reshade::api::swapchain* swapchain, bool resize) {
  hdr10_swapchain.store(
      swapchain != nullptr
          && swapchain->get_color_space() == reshade::api::color_space::hdr10_st2084,
      std::memory_order_release);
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
      renodx::utils::settings::default_open_sections = {"Upscaling", "Characters", "Movement", "Frame Generation", "Performance", "Setup", "About"};
      renodx::utils::state::use_snapshot = true;
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::last_text_only::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::letter_reuse::OnInitDevice);
#ifdef FATE_EXTRA_TRACY
      reshade::register_event<reshade::addon_event::create_pipeline>(fate_extra::profiling::OnCreatePipeline);
      reshade::register_event<reshade::addon_event::create_resource>(fate_extra::profiling::OnCreateResource);
      reshade::register_event<reshade::addon_event::init_swapchain>(fate_extra::profiling::OnInitSwapchain);
      reshade::register_event<reshade::addon_event::init_command_list>(fate_extra::profiling::OnInitCommandList);
      reshade::register_event<reshade::addon_event::destroy_command_list>(fate_extra::profiling::OnDestroyCommandList);
      reshade::register_event<reshade::addon_event::reset_command_list>(fate_extra::profiling::OnResetCommandList);
      reshade::register_event<reshade::addon_event::close_command_list>(fate_extra::profiling::OnCloseCommandList);
      reshade::register_event<reshade::addon_event::execute_command_list>(fate_extra::profiling::OnExecuteCommandList);
      reshade::register_event<reshade::addon_event::barrier>(fate_extra::profiling::OnBarrier);
      reshade::register_event<reshade::addon_event::begin_render_pass>(fate_extra::profiling::OnBeginRenderPass);
      reshade::register_event<reshade::addon_event::end_render_pass>(fate_extra::profiling::OnEndRenderPass);
      reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(fate_extra::profiling::OnBindRenderTargets);
      reshade::register_event<reshade::addon_event::draw>(fate_extra::profiling::OnDraw);
      reshade::register_event<reshade::addon_event::draw_indexed>(fate_extra::profiling::OnDrawIndexed);
      reshade::register_event<reshade::addon_event::dispatch>(fate_extra::profiling::OnDispatch);
      reshade::register_event<reshade::addon_event::dispatch_mesh>(fate_extra::profiling::OnDispatch);
      reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(fate_extra::profiling::OnDrawOrDispatchIndirect);
      reshade::register_event<reshade::addon_event::copy_resource>(fate_extra::profiling::OnCopyResource);
      reshade::register_event<reshade::addon_event::copy_buffer_region>(fate_extra::profiling::OnCopyBufferRegion);
      reshade::register_event<reshade::addon_event::copy_buffer_to_texture>(fate_extra::profiling::OnCopyBufferToTexture);
      reshade::register_event<reshade::addon_event::copy_texture_region>(fate_extra::profiling::OnCopyTextureRegion);
      reshade::register_event<reshade::addon_event::copy_texture_to_buffer>(fate_extra::profiling::OnCopyTextureToBuffer);
      reshade::register_event<reshade::addon_event::resolve_texture_region>(fate_extra::profiling::OnResolveTextureRegion);
      reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(fate_extra::profiling::OnClearDepthStencilView);
      reshade::register_event<reshade::addon_event::clear_render_target_view>(fate_extra::profiling::OnClearRenderTargetView);
      reshade::register_event<reshade::addon_event::clear_unordered_access_view_uint>(fate_extra::profiling::OnClearUnorderedAccessViewUint);
      reshade::register_event<reshade::addon_event::clear_unordered_access_view_float>(fate_extra::profiling::OnClearUnorderedAccessViewFloat);
      reshade::register_event<reshade::addon_event::present>(fate_extra::profiling::OnPresent);
      reshade::register_event<reshade::addon_event::finish_present>(fate_extra::profiling::OnFinishPresent);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::profiling::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::material_rebuild_stats::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::material_rebuild_stats::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::slow_work_stats::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::slow_work_stats::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::update_stats::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::update_stats::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::script_stats::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::script_stats::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::map_part_stats::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::map_part_stats::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::scene_stats::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::scene_stats::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::character_file_stats::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::character_file_stats::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::cleanup_stats::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::cleanup_stats::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::crowd_move_stats::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::crowd_move_stats::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::smooth_cutscenes::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::smooth_cutscenes::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::frame_images::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_swapchain>(fate_extra::frame_images::OnDestroySwapchain);
#endif
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::early_files::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::texture_loading::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::engine_settings::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::lod_distance::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::view_distance::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::outline_poses::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::chromatic_aberration::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::early_menus::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::visible_characters::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::outline_fade::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::film_grain::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::character_movement::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::turbo_battle::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::raw_mouse::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::turbo_battle::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::game_tick::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::character_movement::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::film_grain::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::outline_fade::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::visible_characters::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::early_menus::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::early_files::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::texture_loading::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::engine_settings::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::lod_distance::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::view_distance::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::outline_poses::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::chromatic_aberration::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::create_resource_view>(fate_extra::buffer_updates::OnCreateResourceView);
      reshade::register_event<reshade::addon_event::init_resource_view>(fate_extra::buffer_updates::OnInitResourceView);
      reshade::register_event<reshade::addon_event::destroy_resource>(fate_extra::buffer_updates::OnDestroyResource);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::buffer_updates::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::buffer_updates::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::feedback_buffer::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::feedback_buffer::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::object_updates::OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::object_updates::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::bone_upload::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::light_interactions::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::lighting_textures::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::distance_field_atlas::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::distance_field_objects::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::animation_values::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::split_object_setup::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::check_reflections::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::keep_screen_textures::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::skip_hidden_reflections::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::skip_hidden_shadows::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::skip_intro_logos::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::character_shadows::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::spread_loading::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::early_light_textures::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::delay_battle_start::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::cutscene_state::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::custom_fov::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::raw_mouse::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::game_tick::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::memory_cleanup::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::event_scripts::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::field_objects::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::lighting_updates::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::hidden_objects::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::early_textures::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::material_copies::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::material_updates::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::presentation::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::render_scale::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::render_target_wait::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::render_thread_stop::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::scene_texture_size::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::overlap_cache::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::font_setup::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::texture_unpacking::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::scene_texture_early::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::upload_pages::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::skeleton_updates::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_device>(fate_extra::upload_pool::OnInitDevice);
      reshade::register_event<reshade::addon_event::init_pipeline>(fate_extra::render_thread_stop::OnInitPipeline);
      reshade::register_event<reshade::addon_event::update_descriptor_tables>(fate_extra::descriptor_tracking::OnUpdateDescriptorTables);
      reshade::register_event<reshade::addon_event::copy_descriptor_tables>(fate_extra::descriptor_tracking::OnCopyDescriptorTables);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::descriptor_tracking::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_resource_view>(fate_extra::resource_tracking::OnInitResourceView);
      reshade::register_event<reshade::addon_event::init_swapchain>(fate_extra::frame_generation::OnInitSwapchain);
      reshade::register_event<reshade::addon_event::init_swapchain>(fate_extra::scene_texture_early::OnInitSwapchain);
      reshade::register_event<reshade::addon_event::destroy_swapchain>(fate_extra::frame_generation::fsrfg::OnDestroySwapchain);
      reshade::register_event<reshade::addon_event::destroy_swapchain>(fate_extra::frame_generation::OnDestroySwapchain);
      reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::register_event<reshade::addon_event::execute_command_list>(fate_extra::upscaling::OnExecute);
      reshade::register_event<reshade::addon_event::destroy_command_queue>(fate_extra::upscaling::OnDestroyQueue);
      reshade::register_event<reshade::addon_event::present>(fate_extra::frame_generation::OnPresent);
      reshade::register_event<reshade::addon_event::present>(fate_extra::frame_generation::dlssg::OnPresent);
      reshade::register_event<reshade::addon_event::present>(fate_extra::frame_generation::fsrfg::OnPresent);
      reshade::register_event<reshade::addon_event::present>(fate_extra::scene_texture_size::OnPresent);
      reshade::register_event<reshade::addon_event::present>(fate_extra::scene_texture_early::OnPresent);
      reshade::register_event<reshade::addon_event::present>(fate_extra::upload_pages::OnPresent);
      reshade::register_event<reshade::addon_event::present>(fate_extra::skeleton_updates::OnPresent);
      reshade::register_event<reshade::addon_event::present>(fate_extra::upscaling::OnPresent);
      reshade::register_event<reshade::addon_event::reshade_present>(fate_extra::frame_generation::OnReshadePresent);
      reshade::register_event<reshade::addon_event::finish_present>(fate_extra::frame_generation::dlssg::OnFinishPresent);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::upscaling::Destroy);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::dlssg::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::fsrfg::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::presentation::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::render_scale::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::bone_upload::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::light_interactions::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::lighting_textures::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::distance_field_atlas::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::distance_field_objects::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::animation_values::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::split_object_setup::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::check_reflections::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::keep_screen_textures::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::skip_hidden_reflections::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::skip_hidden_shadows::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::skip_intro_logos::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::character_shadows::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::spread_loading::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::delay_battle_start::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::custom_fov::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::cutscene_state::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::memory_cleanup::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::event_scripts::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::field_objects::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::early_textures::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::hidden_objects::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::lighting_updates::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::material_copies::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::material_updates::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::render_thread_stop::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::render_target_wait::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::scene_texture_size::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::overlap_cache::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::font_setup::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::texture_unpacking::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::letter_reuse::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::last_text_only::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::scene_texture_early::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::upload_pages::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::skeleton_updates::OnDestroyDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(fate_extra::upload_pool::OnDestroyDevice);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::bone_upload::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::light_interactions::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::lighting_textures::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::distance_field_atlas::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::distance_field_objects::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::animation_values::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::split_object_setup::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::check_reflections::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::keep_screen_textures::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::skip_hidden_reflections::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::skip_hidden_shadows::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::skip_intro_logos::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::character_shadows::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::spread_loading::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::early_light_textures::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::delay_battle_start::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::cutscene_state::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::custom_fov::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::raw_mouse::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::game_tick::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::memory_cleanup::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::event_scripts::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::field_objects::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::lighting_updates::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::hidden_objects::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::early_textures::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::material_copies::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::material_updates::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::presentation::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::render_scale::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::render_target_wait::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::render_thread_stop::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::scene_texture_size::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::overlap_cache::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::font_setup::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::texture_unpacking::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::scene_texture_early::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::upload_pages::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::skeleton_updates::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::upload_pool::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_pipeline>(fate_extra::render_thread_stop::OnInitPipeline);
      reshade::unregister_event<reshade::addon_event::update_descriptor_tables>(fate_extra::descriptor_tracking::OnUpdateDescriptorTables);
      reshade::unregister_event<reshade::addon_event::copy_descriptor_tables>(fate_extra::descriptor_tracking::OnCopyDescriptorTables);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::descriptor_tracking::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_resource_view>(fate_extra::resource_tracking::OnInitResourceView);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(fate_extra::frame_generation::OnInitSwapchain);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(fate_extra::scene_texture_early::OnInitSwapchain);
      reshade::unregister_event<reshade::addon_event::destroy_swapchain>(fate_extra::frame_generation::fsrfg::OnDestroySwapchain);
      reshade::unregister_event<reshade::addon_event::destroy_swapchain>(fate_extra::frame_generation::OnDestroySwapchain);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::unregister_event<reshade::addon_event::execute_command_list>(fate_extra::upscaling::OnExecute);
      reshade::unregister_event<reshade::addon_event::destroy_command_queue>(fate_extra::upscaling::OnDestroyQueue);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::frame_generation::OnPresent);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::frame_generation::dlssg::OnPresent);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::frame_generation::fsrfg::OnPresent);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::scene_texture_size::OnPresent);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::scene_texture_early::OnPresent);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::upload_pages::OnPresent);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::skeleton_updates::OnPresent);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::upscaling::OnPresent);
      reshade::unregister_event<reshade::addon_event::reshade_present>(fate_extra::frame_generation::OnReshadePresent);
      reshade::unregister_event<reshade::addon_event::finish_present>(fate_extra::frame_generation::dlssg::OnFinishPresent);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::upscaling::Destroy);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::dlssg::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::frame_generation::fsrfg::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::presentation::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::render_scale::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::bone_upload::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::light_interactions::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::lighting_textures::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::distance_field_atlas::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::distance_field_objects::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::animation_values::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::split_object_setup::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::check_reflections::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::keep_screen_textures::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::skip_hidden_reflections::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::skip_hidden_shadows::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::skip_intro_logos::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::character_shadows::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::spread_loading::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::delay_battle_start::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::custom_fov::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::cutscene_state::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::memory_cleanup::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::event_scripts::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::field_objects::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::early_textures::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::hidden_objects::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::lighting_updates::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::material_copies::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::material_updates::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::render_thread_stop::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::render_target_wait::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::scene_texture_size::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::overlap_cache::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::font_setup::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::texture_unpacking::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::letter_reuse::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::last_text_only::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::scene_texture_early::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::upload_pages::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::skeleton_updates::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::upload_pool::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::create_resource_view>(fate_extra::buffer_updates::OnCreateResourceView);
      reshade::unregister_event<reshade::addon_event::init_resource_view>(fate_extra::buffer_updates::OnInitResourceView);
      reshade::unregister_event<reshade::addon_event::destroy_resource>(fate_extra::buffer_updates::OnDestroyResource);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::buffer_updates::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::buffer_updates::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::feedback_buffer::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::feedback_buffer::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::object_updates::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::object_updates::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::early_files::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::texture_loading::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::engine_settings::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::lod_distance::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::view_distance::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::outline_poses::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::chromatic_aberration::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::early_menus::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::visible_characters::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::outline_fade::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::film_grain::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::character_movement::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::turbo_battle::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::raw_mouse::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::turbo_battle::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::game_tick::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::character_movement::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::film_grain::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::outline_fade::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::visible_characters::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::early_menus::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::early_files::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::texture_loading::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::engine_settings::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::lod_distance::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::view_distance::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::outline_poses::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::chromatic_aberration::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::last_text_only::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::letter_reuse::OnInitDevice);
#ifdef FATE_EXTRA_TRACY
      reshade::unregister_event<reshade::addon_event::create_pipeline>(fate_extra::profiling::OnCreatePipeline);
      reshade::unregister_event<reshade::addon_event::create_resource>(fate_extra::profiling::OnCreateResource);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(fate_extra::profiling::OnInitSwapchain);
      reshade::unregister_event<reshade::addon_event::init_command_list>(fate_extra::profiling::OnInitCommandList);
      reshade::unregister_event<reshade::addon_event::destroy_command_list>(fate_extra::profiling::OnDestroyCommandList);
      reshade::unregister_event<reshade::addon_event::reset_command_list>(fate_extra::profiling::OnResetCommandList);
      reshade::unregister_event<reshade::addon_event::close_command_list>(fate_extra::profiling::OnCloseCommandList);
      reshade::unregister_event<reshade::addon_event::execute_command_list>(fate_extra::profiling::OnExecuteCommandList);
      reshade::unregister_event<reshade::addon_event::barrier>(fate_extra::profiling::OnBarrier);
      reshade::unregister_event<reshade::addon_event::begin_render_pass>(fate_extra::profiling::OnBeginRenderPass);
      reshade::unregister_event<reshade::addon_event::end_render_pass>(fate_extra::profiling::OnEndRenderPass);
      reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(fate_extra::profiling::OnBindRenderTargets);
      reshade::unregister_event<reshade::addon_event::draw>(fate_extra::profiling::OnDraw);
      reshade::unregister_event<reshade::addon_event::draw_indexed>(fate_extra::profiling::OnDrawIndexed);
      reshade::unregister_event<reshade::addon_event::dispatch>(fate_extra::profiling::OnDispatch);
      reshade::unregister_event<reshade::addon_event::dispatch_mesh>(fate_extra::profiling::OnDispatch);
      reshade::unregister_event<reshade::addon_event::draw_or_dispatch_indirect>(fate_extra::profiling::OnDrawOrDispatchIndirect);
      reshade::unregister_event<reshade::addon_event::copy_resource>(fate_extra::profiling::OnCopyResource);
      reshade::unregister_event<reshade::addon_event::copy_buffer_region>(fate_extra::profiling::OnCopyBufferRegion);
      reshade::unregister_event<reshade::addon_event::copy_buffer_to_texture>(fate_extra::profiling::OnCopyBufferToTexture);
      reshade::unregister_event<reshade::addon_event::copy_texture_region>(fate_extra::profiling::OnCopyTextureRegion);
      reshade::unregister_event<reshade::addon_event::copy_texture_to_buffer>(fate_extra::profiling::OnCopyTextureToBuffer);
      reshade::unregister_event<reshade::addon_event::resolve_texture_region>(fate_extra::profiling::OnResolveTextureRegion);
      reshade::unregister_event<reshade::addon_event::clear_depth_stencil_view>(fate_extra::profiling::OnClearDepthStencilView);
      reshade::unregister_event<reshade::addon_event::clear_render_target_view>(fate_extra::profiling::OnClearRenderTargetView);
      reshade::unregister_event<reshade::addon_event::clear_unordered_access_view_uint>(fate_extra::profiling::OnClearUnorderedAccessViewUint);
      reshade::unregister_event<reshade::addon_event::clear_unordered_access_view_float>(fate_extra::profiling::OnClearUnorderedAccessViewFloat);
      reshade::unregister_event<reshade::addon_event::present>(fate_extra::profiling::OnPresent);
      reshade::unregister_event<reshade::addon_event::finish_present>(fate_extra::profiling::OnFinishPresent);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::profiling::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::material_rebuild_stats::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::material_rebuild_stats::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::slow_work_stats::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::slow_work_stats::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::update_stats::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::update_stats::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::script_stats::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::script_stats::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::map_part_stats::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::map_part_stats::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::scene_stats::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::scene_stats::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::character_file_stats::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::character_file_stats::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::cleanup_stats::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::cleanup_stats::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::crowd_move_stats::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::crowd_move_stats::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(fate_extra::smooth_cutscenes::OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::smooth_cutscenes::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(fate_extra::frame_images::OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::destroy_swapchain>(fate_extra::frame_images::OnDestroySwapchain);
      reshade::unregister_event<reshade::addon_event::init_resource>(fate_extra::profiling::OnInitResource);
      reshade::unregister_event<reshade::addon_event::init_pipeline>(fate_extra::profiling::OnInitPipeline);
#endif
      fate_extra::frame_generation::OnDestroyDevice(nullptr);
      fate_extra::upscaling::Destroy(nullptr);
      fate_extra::portraits::Use(DLL_PROCESS_DETACH);
      reshade::unregister_addon(h_module);
      break;
  }

  renodx::utils::settings::Use(fdw_reason, &settings, &OnPresetOff);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    options::startup_frame_generation = options::frame_generation;
#ifndef FATE_EXTRA_TRACY
    ApplyCpuOptimizations(options::cpu_optimizations);
#endif
  }
  renodx::utils::resource::Use(fdw_reason);
  shader_rules::Use(fdw_reason, {
      .depth_code = __0xDC3991AB,
      .arena_fade_code = __0xB5740866,
      .radial_fade_code = __0xCFB19DC1,
      .mask_fade_code = __0xFFE9E42C,
      .upscaling_drawn = fate_extra::upscaling::OnTaauDispatched,
      .frame_generation_drawn = fate_extra::frame_generation::OnFinalEncodeDrawn,
      .hdr_fade_should_replace = ShouldReplaceHdrFade,
  });
  renodx::mods::shader::Use(fdw_reason, custom_shaders);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    // The TAAU snapshot is compute-only and frame generation reads render targets, never input assembler state.
    renodx::utils::state::shared.UnregisterEvent<reshade::addon_event::bind_vertex_buffers>(renodx::utils::state::OnBindVertexBuffers);
    renodx::utils::state::shared.UnregisterEvent<reshade::addon_event::bind_index_buffer>(renodx::utils::state::OnBindIndexBuffer);
    fate_extra::portraits::Use(DLL_PROCESS_ATTACH);
  }
#ifdef FATE_EXTRA_TRACY
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    reshade::register_event<reshade::addon_event::init_resource>(fate_extra::profiling::OnInitResource);
    reshade::register_event<reshade::addon_event::init_pipeline>(fate_extra::profiling::OnInitPipeline);
  } else if (fdw_reason == DLL_PROCESS_DETACH) {
    fate_extra::profiling::Shutdown();
  }
#endif
  return TRUE;
}
