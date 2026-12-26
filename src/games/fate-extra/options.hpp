#pragma once

#include <cstdint>

namespace fate_extra::options {

enum class Upscaler : uint8_t {
  TAAU,
  FSR,
  DLSS,
};

enum class FrameGeneration : uint8_t {
  OFF,
  FSR,
  DLSS,
};

enum class InternalResolution : uint8_t {
  GAME,
  NATIVE,
  QUALITY,
  BALANCED,
  PERFORMANCE,
};

enum class LodDistance : uint8_t {
  GAME,
  HIGH,
  VERY_HIGH,
  EPIC,
};

enum class ViewDistance : uint8_t {
  GAME,
  X2,
  X3,
};

enum class WalkKey : uint8_t {
  OFF,
  LEFT_ALT,
  CAPS_LOCK,
  C,
  X,
};

enum class TurboKey : uint8_t {
  OFF,
  CAPS_LOCK,
  TAB,
};

enum class TurboButton : uint8_t {
  OFF,
  SELECT,
};

inline float upscaler = static_cast<float>(Upscaler::TAAU);
inline float dlss_preset = 0.f;
inline float internal_resolution = static_cast<float>(InternalResolution::GAME);
inline float smooth_portraits = 1.f;
inline float fade_outlines = 1.f;
inline float lod_distance = static_cast<float>(LodDistance::GAME);
inline float view_distance = static_cast<float>(ViewDistance::GAME);
inline float custom_fov = 0.f;
inline float camera_fov = 70.f;
inline float raw_mouse = 1.f;
inline float mouse_sensitivity = 100.f;
inline float turbo_battle = 0.f;
inline float battle_speed = 4.f;
inline float enemy_turn_speed = 4.f;
inline float turbo_key = static_cast<float>(TurboKey::OFF);
inline float turbo_button = static_cast<float>(TurboButton::OFF);
inline float chromatic_aberration = 1.f;
inline float film_grain = 1.f;
inline float hdr_fade_fix = 1.f;
inline float smooth_movement = 1.f;
inline float walk_key = static_cast<float>(WalkKey::LEFT_ALT);
inline float left_stick_dead_zone = 10.f;
inline float right_stick_dead_zone = 10.f;
inline float skip_intro_logos = 1.f;
inline float fast_bone_upload = 1.f;
inline float skip_render_target_wait = 1.f;
inline float fast_light_interactions = 1.f;
inline float fast_material_updates = 1.f;
inline float parallel_material_updates = 1.f;
inline float fast_material_copies = 1.f;
inline float fast_buffer_updates = 1.f;
inline float skip_unchanged_objects = 1.f;
inline float reuse_feedback_buffer = 1.f;
inline float skip_render_thread_stop = 1.f;
inline float large_upload_pool = 1.f;
inline float skip_hidden_skeletons = 1.f;
inline float keep_scene_texture_size = 1.f;
inline float keep_atlas_room = 1.f;
inline float size_object_list_once = 1.f;
inline float pool_lighting_textures = 1.f;
inline float split_object_setup = 1.f;
inline float spread_loading = 1.f;
inline float add_lighting_part_first = 1.f;
inline float delay_battle_start = 1.f;
inline float batch_lighting_updates = 1.f;
inline float rebuild_only_changed_lighting = 1.f;
inline float remove_hidden_objects_early = 1.f;
inline float spread_memory_cleanup = 1.f;
inline float restore_field_objects_one_by_one = 1.f;
inline float create_textures_early = 1.f;
inline float create_light_textures_early = 1.f;
inline float keep_render_textures = 1.f;
inline float keep_upload_memory = 1.f;
inline float load_files_early = 1.f;
inline float build_menus_early = 1.f;
inline float check_reflections_first = 1.f;
inline float keep_screen_textures = 1.f;
inline float skip_hidden_reflections = 1.f;
inline float skip_hidden_shadows = 1.f;
inline float character_shadows = 1.f;
inline float reuse_overlap_results = 1.f;
inline float size_scene_textures_early = 1.f;
inline float build_only_last_text = 1.f;
inline float prepare_fonts_once = 1.f;
inline float update_visible_characters_first = 1.f;
inline float reuse_subtitle_letters = 1.f;
inline float skip_unchanged_animation_values = 1.f;
inline float split_subtitle_work = 1.f;
inline float unpack_textures_on_one_core = 1.f;
inline float hold_memory_cleanup = 1.f;
inline float slow_event_scripts = 1.f;
inline float loading_settings = 1.f;
inline float texture_streaming_settings = 1.f;
inline float memory_cleanup_settings = 1.f;
inline float shader_precompile_settings = 1.f;
inline float file_reading_settings = 1.f;
inline float cpu_gpu_settings = 1.f;
inline float motion_blur_settings = 1.f;
inline float sky_settings = 1.f;
inline float scene_color_settings = 1.f;
#ifdef FATE_EXTRA_TRACY
inline float test_video_memory = 0.f;
inline float smooth_cutscenes = 1.f;
inline float loop_cutscene = 0.f;
#else
inline float cpu_optimizations = 1.f;
#endif
inline float frame_generation = static_cast<float>(FrameGeneration::OFF);
inline float startup_frame_generation = static_cast<float>(FrameGeneration::OFF);
inline float dlss_frame_multiplier = 2.f;
// Filled by the DLSS-G milestone from DLSSGState::numFramesToGenerateMax. Zero hides the multiplier.
inline uint32_t dlss_frames_to_generate_max = 0u;

}  // namespace fate_extra::options
