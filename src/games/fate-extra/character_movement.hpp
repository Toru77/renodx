#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./arm_blend.hpp"
#include "./cutscene_state.hpp"
#include "./game_objects.hpp"
#include "./options.hpp"
#include "./walk_key.hpp"

namespace fate_extra::character_movement {

inline constexpr std::size_t OBJECT_CLASS_OFFSET = 0x10u;
inline constexpr std::size_t OBJECT_NAME_OFFSET = 0x18u;
inline constexpr std::size_t OBJECT_INDEX_OFFSET = 0x0Cu;
inline constexpr std::size_t USTRUCT_SUPER_OFFSET = 0x40u;
inline constexpr std::size_t USTRUCT_CHILDREN_OFFSET = 0x48u;
inline constexpr std::size_t USTRUCT_PROPERTIES_OFFSET = 0x50u;
inline constexpr std::size_t USTRUCT_SIZE_OFFSET = 0x58u;
inline constexpr std::size_t UFUNCTION_SCRIPT_OFFSET = 0x60u;
inline constexpr std::size_t UFIELD_NEXT_OFFSET = 0x28u;
inline constexpr std::size_t FFIELD_CLASS_OFFSET = 0x08u;
inline constexpr std::size_t FFIELD_NEXT_OFFSET = 0x20u;
inline constexpr std::size_t FFIELD_NAME_OFFSET = 0x28u;
inline constexpr std::size_t FPROPERTY_OFFSET_OFFSET = 0x4Cu;
inline constexpr std::size_t FPROPERTY_STRUCT_OFFSET = 0x78u;
inline constexpr std::size_t FPROPERTY_ARRAY_INNER_OFFSET = 0x78u;
inline constexpr std::size_t FPROPERTY_BOOL_BYTES_OFFSET = 0x78u;

inline constexpr std::size_t ANIM_NODE_BLEND_WEIGHT_OFFSET = 0x1Cu;
inline constexpr std::size_t ANIM_NODE_CURRENT_TIME_OFFSET = 0x20u;
inline constexpr std::size_t STATE_MACHINE_CURRENT_STATE_OFFSET = 0x1Cu;
inline constexpr std::size_t STATE_MACHINE_TRANSITIONS_OFFSET = 0x30u;
inline constexpr std::size_t STATE_MACHINE_TRANSITION_COUNT_OFFSET = 0x38u;
inline constexpr int32_t MAX_ARRAY_LOOKUP = 4096;
inline constexpr int32_t MAX_CHAIN_OBJECTS = 64;
inline constexpr int32_t MAX_LINKED_INSTANCES = 64;
inline constexpr int32_t MAX_LOCAL_PLAYERS = 64;
inline constexpr int32_t MAX_NODES = 256;
inline constexpr int32_t MAX_STATES = 32;
inline constexpr int32_t MAX_BLEND_SAMPLES = 256;
inline constexpr int32_t MAX_LANDING_CANDIDATES = 16;
inline constexpr int32_t MAX_LIVE_MODIFIERS = 32;
inline constexpr int32_t MAX_CACHED_NAMES = 256;
inline constexpr int32_t MAX_ACTIVE_TRANSITION_FLOATS = 48;
inline constexpr int32_t MAX_PATCHES = 64;
inline constexpr int32_t MAX_DEAD_ZONE_PATCHES = 64;
inline constexpr int32_t MAX_TRANSITIONS = 256;
inline constexpr std::size_t MAX_PATCH_BYTES = 12;
inline constexpr std::size_t NO_PATCH = static_cast<std::size_t>(-1);
inline constexpr float WALK_LEVEL = 1.25f;
inline constexpr float RUN_LEVEL = 2.5f;
inline constexpr float LIGHT_STICK = 0.2f;
inline constexpr float WALK_LOOP_LENGTH = 1.1667f;
inline constexpr float RUN_LOOP_LENGTH = 0.6667f;
inline constexpr float GAME_DEAD_ZONE = 0.25f;
inline constexpr float RUN_START_POSITION = 0.6f;
inline constexpr float TURN_START_POSITION = 0.76f;
inline constexpr float HANDOVER_TIME = 0.12f;
inline constexpr float RUN_START_INTERP = 4.f;
inline constexpr float STANDING_SPEED = 60.f;
inline constexpr float STOP_SHORT_LEVEL = 1.7f;
inline constexpr double STOP_SHORT_TIME = 0.3;
inline constexpr double STOP_MAX_TIME = 0.45;
inline constexpr float STOP_MIN_SCALE = 0.35f;
inline constexpr float WALK_KEY_STICK = 0.25f;
inline constexpr float GAME_TURN_SPEED = 6.f;
inline constexpr float WALK_TURN_RATE = 320.f;
inline constexpr float RUN_START_TURN_RATE = 500.f;
inline constexpr float STOP_LEFT_MAX_PHASE = 0.12f;
inline constexpr float STOP_RIGHT_MIN_PHASE = 0.5f;
inline constexpr float STOP_RIGHT_MAX_PHASE = 0.62f;
inline constexpr float RUN_TURN_CONTACT = 0.766f;
inline constexpr float SPRINT_TURN_CONTACT = 0.65f;
inline constexpr float TURN_END_PHASE_LEFT = 0.f;
inline constexpr float TURN_END_PHASE_RIGHT = 0.5f;
inline constexpr float TURN_PHASE_OFFSET = 0.03f;

struct MovementProfile {
  const wchar_t* walk_loop_anim_name = nullptr;
  float walk_speed = 0.f;
  float walk_extra = 0.f;
  float walk_step = 0.f;
  float walk_step_extra = 0.f;
  std::array<float, 4> marker_old = {};
  float walk_start_hold = 0.f;
  float walk_start_contact = 0.f;
  float stop_left_speed = 0.f;
  float stop_right_speed = 0.f;
  float stop_short_speed = 0.f;
  float run_stop_level = 0.f;
  float stop_long_level = 0.f;
  double stop_long_time = 0.0;
  bool walk_stop_run_clips = false;
  float arm_calm = 0.f;
  bool run_only = false;
};

inline constexpr std::array<MovementProfile, 3> MOVEMENT_PROFILES = {{
    {.walk_loop_anim_name = L"A_MaWma00_Fl_Walk_L",
     .walk_speed = 134.f,
     .walk_extra = 448.f,
     .walk_step = 156.f,
     .walk_step_extra = 181.f,
     .marker_old = {0.003f, 0.349f, 0.615f, 0.988f},
     .walk_start_hold = 0.3f,
     .walk_start_contact = 0.398f,
     .stop_left_speed = 260.f,
     .stop_right_speed = 431.f,
     .stop_short_speed = 230.f,
     .run_stop_level = WALK_LEVEL,
     .stop_long_level = 2.08f,
     .stop_long_time = 0.2,
     .walk_stop_run_clips = false,
     .arm_calm = 0.f},
    {.walk_loop_anim_name = L"A_MaMan00_Fl_Walk_L",
     .walk_speed = 128.f,
     .walk_extra = 463.f,
     .walk_step = 150.f,
     .walk_step_extra = 193.f,
     .marker_old = {0.00035f, 0.34685f, 0.61198f, 0.98463f},
     .walk_start_hold = 0.25f,
     .walk_start_contact = 0.348f,
     .stop_left_speed = 235.f,
     .stop_right_speed = 240.f,
     .stop_short_speed = 230.f,
     .run_stop_level = 1.75f,
     .stop_long_level = 2.2f,
     .stop_long_time = 0.1,
     .walk_stop_run_clips = true,
     .arm_calm = 0.75f},
    {.walk_loop_anim_name = L"A_NpMan00_Fl_Walk_L",
     .stop_left_speed = 390.f,
     .stop_right_speed = 390.f,
     .stop_short_speed = 390.f,
     .run_stop_level = 1.75f,
     .run_only = true},
}};

struct Names {
  bool ready = false;
  uint64_t anim_node_base = 0u;
  uint64_t anim_node_state_machine = 0u;
  uint64_t anim_node_sequence_player = 0u;
  uint64_t anim_node_blend_space_player = 0u;
  uint64_t anim_node_rotation_offset_blend_space = 0u;
  uint64_t anim_node_blend_list_by_bool = 0u;
  uint64_t baked_animation_state_machine = 0u;
  uint64_t baked_animation_state = 0u;
  uint64_t animation_transition_between_states = 0u;
  uint64_t blend_sample = 0u;
  uint64_t anim_sync_marker = 0u;
  uint64_t enhanced_action_key_mapping = 0u;
  uint64_t input_modifier_dead_zone = 0u;
  uint64_t function_class = 0u;
  uint64_t abp_rec_locomo_c = 0u;
  std::array<uint64_t, MOVEMENT_PROFILES.size()> walk_loop_anim_names{};
  uint64_t game_engine = 0u;
  uint64_t float_property = 0u;
  uint64_t bool_property = 0u;
  uint64_t int_property = 0u;
  uint64_t object_property = 0u;
  uint64_t name_property = 0u;
  uint64_t struct_property = 0u;
  uint64_t array_property = 0u;
  uint64_t byte_property = 0u;
  uint64_t enum_property = 0u;
  uint64_t game_instance = 0u;
  uint64_t local_players = 0u;
  uint64_t player_controller = 0u;
  uint64_t pawn = 0u;
  uint64_t player_input = 0u;
  uint64_t mesh = 0u;
  uint64_t character_movement = 0u;
  uint64_t anim_root_motion_translation_scale = 0u;
  uint64_t linked_instances = 0u;
  uint64_t anim_script_instance = 0u;
  uint64_t movement_mode = 0u;
  uint64_t max_walk_speed = 0u;
  uint64_t enhanced_action_mappings = 0u;
  uint64_t baked_state_machines = 0u;
  uint64_t machine_name = 0u;
  uint64_t initial_state = 0u;
  uint64_t states = 0u;
  uint64_t transitions = 0u;
  uint64_t state_name = 0u;
  uint64_t player_node_indices = 0u;
  uint64_t previous_state = 0u;
  uint64_t next_state = 0u;
  uint64_t crossfade_duration = 0u;
  uint64_t state_machine_index_in_class = 0u;
  uint64_t blend_pose = 0u;
  uint64_t blend_time = 0u;
  uint64_t sequence = 0u;
  uint64_t base_pose = 0u;
  uint64_t start_position = 0u;
  uint64_t group_name = 0u;
  uint64_t move_loop_bs = 0u;
  uint64_t move_start_bs = 0u;
  uint64_t run_jump_land = 0u;
  uint64_t walk_loop_anim = 0u;
  uint64_t walk_end_anim = 0u;
  uint64_t flip_turn = 0u;
  uint64_t can_blend_into_run_stop = 0u;
  uint64_t flip_anima = 0u;
  uint64_t run_stop_anima = 0u;
  uint64_t run_fwd_stop_left = 0u;
  uint64_t run_fwd_stop_left2 = 0u;
  uint64_t run_fwd_stop_right = 0u;
  uint64_t run_fwd_stop_right2 = 0u;
  uint64_t run_flip_left = 0u;
  uint64_t run_flip_right = 0u;
  uint64_t sprint_flip_left = 0u;
  uint64_t sprint_flip_right = 0u;
  uint64_t actual_horizontal_speed = 0u;
  uint64_t movement_input_strength = 0u;
  uint64_t has_movement_input = 0u;
  uint64_t desired_walk_speed_level = 0u;
  uint64_t delta_angle_control_and_capsule = 0u;
  uint64_t owner_rec_locomo_comp = 0u;
  uint64_t actual_speed = 0u;
  uint64_t max_walk_speed_level_while_walking = 0u;
  uint64_t walk_speed_level_interp_speed_walking = 0u;
  uint64_t proxy = 0u;
  uint64_t b_walk_only = 0u;
  uint64_t sample_data = 0u;
  uint64_t animation = 0u;
  uint64_t sample_value = 0u;
  uint64_t rate_scale = 0u;
  uint64_t x = 0u;
  uint64_t y = 0u;
  uint64_t authored_sync_markers = 0u;
  uint64_t marker_name = 0u;
  uint64_t time = 0u;
  uint64_t sequence_length = 0u;
  uint64_t target_weight_interpolation_speed_per_sec = 0u;
  uint64_t execute_ubergraph = 0u;
  uint64_t correct_mesh_rotation = 0u;
  uint64_t get_delta_angles = 0u;
  uint64_t control_input_dir = 0u;
  uint64_t action = 0u;
  uint64_t key = 0u;
  uint64_t key_name = 0u;
  uint64_t modifiers = 0u;
  uint64_t lower_threshold = 0u;
  uint64_t machine_on_land = 0u;
  uint64_t machine_walk = 0u;
  uint64_t machine_base_layer = 0u;
  uint64_t state_run = 0u;
  uint64_t state_runstop = 0u;
  uint64_t state_runbegin = 0u;
  uint64_t state_flip = 0u;
  uint64_t state_entry_conduit = 0u;
  uint64_t state_idle = 0u;
  uint64_t state_walk_start = 0u;
  uint64_t state_walk_loop = 0u;
  uint64_t state_walk_end = 0u;
  uint64_t state_landing = 0u;
  uint64_t marker_r = 0u;
  uint64_t marker_lf = 0u;
  uint64_t marker_l = 0u;
  uint64_t marker_rf = 0u;
};

struct ObjectRef {
  const uint8_t* ptr = nullptr;
  int32_t index = 0;
  int32_t serial = 0;
};

inline bool SameRef(const ObjectRef& left, const ObjectRef& right) {
  return left.ptr == right.ptr && left.index == right.index && left.serial == right.serial;
}

struct ObjectKey {
  ObjectRef pawn{};
  ObjectRef locomo{};
  ObjectRef anim_instance{};
};

inline bool SameKey(const ObjectKey& left, const ObjectKey& right) {
  return SameRef(left.pawn, right.pawn) && SameRef(left.locomo, right.locomo)
         && SameRef(left.anim_instance, right.anim_instance);
}

struct Patch {
  ObjectRef owner{};
  uint8_t* address = nullptr;
  uint8_t size = 0;
  std::array<uint8_t, MAX_PATCH_BYTES> original{};
  std::array<uint8_t, MAX_PATCH_BYTES> ours{};
};

template <std::size_t N>
struct PatchTable {
  std::array<Patch, N> entries{};
  std::size_t count = 0;
};

enum class ChainField : uint8_t {
  GAME_ENGINE_GAME_INSTANCE,
  GAME_INSTANCE_LOCAL_PLAYERS,
  LOCAL_PLAYER_PLAYER_CONTROLLER,
  CONTROLLER_PAWN,
  CONTROLLER_PLAYER_INPUT,
  PAWN_MESH,
  PAWN_CHARACTER_MOVEMENT,
  PAWN_ANIM_ROOT_MOTION_SCALE,
  MESH_LINKED_INSTANCES,
  MESH_ANIM_SCRIPT_INSTANCE,
  MOVEMENT_MODE,
  MOVEMENT_MAX_WALK_SPEED,
  COUNT,
};

struct PropertySpec {
  uint64_t name = 0u;
  uint64_t type = 0u;
  uint64_t type2 = 0u;
  const char* label = "";
};

struct ChainFieldCache {
  const uint8_t* cls = nullptr;
  int32_t offset = -1;
  bool attempted = false;
};

struct PropertyInfo {
  const uint8_t* property = nullptr;
  int32_t offset = -1;
  int32_t size = 0;
  const uint8_t* struct_object = nullptr;
  uint8_t byte_offset = 0;
  uint8_t byte_mask = 0;
  uint8_t field_mask = 0;
};

struct ArrayView {
  const uint8_t* data = nullptr;
  int32_t count = 0;
};

struct LiveModifier {
  ObjectRef owner{};
  uint8_t* address = nullptr;
};

struct ActionDecision {
  uint64_t value = 0u;
  uint8_t sticks = 0u;
};

struct NameDecision {
  uint64_t value = 0u;
  bool match = false;
};

inline constexpr std::size_t DEAD_ZONE_STICK_COUNT = 2;
inline constexpr std::size_t LEFT_STICK_INDEX = 0;
inline constexpr std::size_t RIGHT_STICK_INDEX = 1;

struct DeadZoneShared {
  const uint8_t* input_class = nullptr;
  bool layout_attempted = false;
  bool layout_valid = false;
  int32_t mappings_offset = -1;
  const uint8_t* mapping_struct = nullptr;
  int32_t mapping_size = 0;
  int32_t action_offset = -1;
  int32_t key_offset = -1;
  const uint8_t* fkey_struct = nullptr;
  int32_t key_name_offset = -1;
  int32_t modifiers_offset = -1;
  const uint8_t* modifier_class = nullptr;
  bool modifier_attempted = false;
  bool modifier_valid = false;
  int32_t lower_threshold_offset = -1;
  const uint8_t* key_input = nullptr;
  const uint8_t* key_data = nullptr;
  int32_t key_count = 0;
  const uint8_t* key_first_modifier = nullptr;
  bool key_valid = false;
  std::array<ActionDecision, MAX_CACHED_NAMES> action_names{};
  std::size_t action_name_count = 0;
  std::array<NameDecision, MAX_CACHED_NAMES> key_names{};
  std::size_t key_name_count = 0;
};

struct DeadZoneStick {
  const char* action_prefix = nullptr;
  const float* option = nullptr;
  float last_slider = -1.f;
  bool force_scan = true;
  std::array<LiveModifier, MAX_LIVE_MODIFIERS> live_modifiers{};
  std::size_t live_modifier_count = 0;
  PatchTable<MAX_DEAD_ZONE_PATCHES> patches{};
};

struct DeadZoneState {
  DeadZoneShared shared{};
  std::array<DeadZoneStick, DEAD_ZONE_STICK_COUNT> sticks{};
};

struct Binding {
  const MovementProfile* profile = nullptr;
  ObjectRef locomo{};
  ObjectRef anim_instance{};
  ObjectRef pawn{};
  ObjectRef locomo_class{};
  ObjectRef anim_class{};
  ObjectRef pawn_class{};
  ObjectRef owner_component{};
  ObjectRef character_movement{};
  ObjectRef move_loop_bs{};
  ObjectRef move_start_bs{};
  ObjectRef run_jump_land{};
  ObjectRef walk_loop_anim{};
  std::array<ObjectRef, 4> flip_animations{};
  int32_t onland_node_offset = -1;
  int32_t walk_node_offset = -1;
  int32_t run_player_offset = -1;
  int32_t runbegin_player_offset = -1;
  int32_t runstop_player_offset = -1;
  int32_t flip_player_offset = -1;
  int32_t walk_start_offset = -1;
  int32_t walk_loop_offset = -1;
  int32_t walk_end_offset = -1;
  int32_t landing_player_offset = -1;
  int32_t landing_candidate_count = 0;
  std::array<int32_t, MAX_LANDING_CANDIDATES> landing_candidates{};
  int32_t onland_state_count = 0;
  int32_t walk_state_count = 0;
  int32_t onland_run_state = -1;
  int32_t onland_runstop_state = -1;
  int32_t onland_runbegin_state = -1;
  int32_t onland_flip_state = -1;
  int32_t onland_idle_state = -1;
  int32_t walk_idle_state = -1;
  int32_t walk_start_state = -1;
  int32_t walk_loop_state = -1;
  int32_t walk_end_state = -1;
  int32_t sequence_property_offset = -1;
  int32_t sequence_start_offset = -1;
  int32_t blend_space_start_offset = -1;
  int32_t sequence_group_offset = -1;
  int32_t blend_space_group_offset = -1;
  int32_t actual_horizontal_speed_offset = -1;
  int32_t movement_input_strength_offset = -1;
  int32_t has_movement_input_offset = -1;
  int32_t desired_walk_speed_level_offset = -1;
  int32_t delta_angle_offset = -1;
  int32_t flip_anima_offset = -1;
  int32_t run_stop_anima_offset = -1;
  int32_t run_fwd_stop_left_offset = -1;
  int32_t run_fwd_stop_left2_offset = -1;
  int32_t run_fwd_stop_right_offset = -1;
  int32_t run_fwd_stop_right2_offset = -1;
  int32_t flip_turn_offset = -1;
  int32_t can_blend_offset = -1;
  int32_t level_offset = -1;
  int32_t interp_offset = -1;
  int32_t control_input_dir_offset = -1;
  int32_t movement_mode_offset = -1;
  int32_t max_walk_speed_offset = -1;
  int32_t root_motion_offset = -1;
  int32_t bwalk_offset = -1;
  uint8_t bwalk_mask = 0;
  uint8_t flip_turn_mask = 0;
  uint8_t can_blend_mask = 0;
  uint8_t has_movement_input_mask = 0;
  std::size_t p_run_start_pos = NO_PATCH;
  std::size_t p_init_walk = NO_PATCH;
  std::size_t p_init_onland = NO_PATCH;
  std::size_t p_walk_loop_pos = NO_PATCH;
  std::size_t p_walk_end_pos = NO_PATCH;
  std::size_t p_walk_end_anim = NO_PATCH;
  std::array<std::size_t, 2> p_blend_time = {NO_PATCH, NO_PATCH};
  std::size_t p_level = NO_PATCH;
  std::size_t p_interp = NO_PATCH;
  std::size_t p_walk_rate = NO_PATCH;
  std::array<std::size_t, 5> p_run_rates = {NO_PATCH, NO_PATCH, NO_PATCH, NO_PATCH, NO_PATCH};
  std::size_t p_walk_only = NO_PATCH;
  std::size_t p_max_walk_speed = NO_PATCH;
  std::size_t p_root_motion = NO_PATCH;
  std::size_t p_target_weight = NO_PATCH;
  std::size_t p_turn_speed = NO_PATCH;
  std::size_t p_release_dir = NO_PATCH;
  bool control_held = false;
  bool walk = false;
  bool moving = false;
  double moving_time = 0.0;
  double last_action_time = 0.0;
  bool has_rest = false;
  double rest_time = 0.0;
  bool rested = false;
  bool run_start = false;
  bool has_stuck = false;
  double stuck_time = 0.0;
  int32_t uturn_phase = 0;
  double uturn_time = 0.0;
  const uint8_t* hold_flip = nullptr;
  float turn_start_position = TURN_START_POSITION;
  bool has_rel = false;
  double rel_time = 0.0;
  bool run_stop = false;
  bool owed = false;
  bool tseen = false;
  bool target_weight_held = false;
  double target_weight_hold_time = 0.0;
  bool has_rate_c = false;
  float last_rate_c = 0.f;
  bool has_last_level = false;
  float last_level = 0.f;
  bool has_last_interp = false;
  float last_interp = 0.f;
  bool original_max_walk_captured = false;
  float original_max_walk_speed = 0.f;
  float last_max_walk_written = 0.f;
  bool air_active = false;
  double last_air_time = 0.0;
  float landing_k = 0.f;
  double landing_advance_time = 0.0;
  float landing_last_time = 0.f;
  int32_t prev_onland_state = -1;
  int32_t prev_walk_state = -1;
  float stop_scale = 1.f;
  float walk_stop_scale = 1.f;
  bool walk_stop_run_clip = false;
  bool walk_stop_right = false;
  float last_root_motion_written = 1.f;
  float last_turn_speed_written = GAME_TURN_SPEED;
  std::array<uint8_t, MAX_PATCH_BYTES> release_dir_bytes{};
  std::array<uint8_t, MAX_PATCH_BYTES> last_input_dir{};
  float release_dir_strength = 0.f;
  double release_dir_time = 0.0;
  float last_input_angle = 0.f;
  bool has_release_dir = false;
  bool prev_has_input = false;
  bool release_turn_active = false;
  double release_turn_end = 0.0;
  float arm_strength = 0.f;
  double arm_tick_time = 0.0;
};

struct RetryState {
  ObjectKey key{};
  bool has_key = false;
  double first_failure_time = 0.0;
  double next_try_time = 0.0;
  bool stopped = false;
  const char* first_failure_name = nullptr;
};

struct State {
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool warned_init = false;
  bool warned_movement = false;
  bool warned_dead_zone = false;
  Names names{};
  std::array<PropertySpec, static_cast<std::size_t>(ChainField::COUNT)> chain_specs{};
  std::array<ChainFieldCache, static_cast<std::size_t>(ChainField::COUNT)> chain_cache{};
  ObjectRef engine{};
  double next_engine_scan = 0.0;
  PatchTable<MAX_PATCHES> patches{};
  DeadZoneState dead{};
  Binding binding{};
  bool binding_active = false;
  RetryState retry{};
};

inline State state;

inline double NowSeconds() {
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

inline bool FNameEntryText(const void* name_value, const uint8_t** chars_out, uint32_t* length_out,
                           bool* wide_out) {
  if (name_value == nullptr || game_objects::state.get_name_entry == nullptr) return false;
  uint32_t name_id = 0u;
  std::memcpy(&name_id, name_value, sizeof(name_id));
  const uint8_t* const entry = game_objects::state.get_name_entry(&name_id);
  if (entry == nullptr) return false;
  uint16_t header = 0u;
  std::memcpy(&header, entry, sizeof(header));
  *chars_out = entry + 2;
  *length_out = static_cast<uint32_t>(header >> 6);
  *wide_out = (header & 1u) != 0u;
  return true;
}

inline bool FNameCharacterEquals(const uint8_t* chars, uint32_t index, bool wide, char wanted) {
  if (wanted < 0x20 || wanted > 0x7E) return false;
  if (wide) {
    uint16_t character = 0u;
    std::memcpy(&character, chars + static_cast<std::size_t>(index) * 2u, sizeof(character));
    return character == static_cast<uint8_t>(wanted);
  }
  return chars[index] == static_cast<uint8_t>(wanted);
}

inline bool FNameStartsWithAscii(const void* name_value, const char* prefix) {
  const uint8_t* chars = nullptr;
  uint32_t length = 0u;
  bool wide = false;
  if (!FNameEntryText(name_value, &chars, &length, &wide)) return false;
  const std::size_t prefix_length = std::strlen(prefix);
  if (length < prefix_length) return false;
  for (std::size_t i = 0; i < prefix_length; ++i) {
    if (!FNameCharacterEquals(chars, static_cast<uint32_t>(i), wide, prefix[i])) return false;
  }
  return true;
}

inline bool FNameContainsAscii(const void* name_value, const char* needle) {
  const uint8_t* chars = nullptr;
  uint32_t length = 0u;
  bool wide = false;
  if (!FNameEntryText(name_value, &chars, &length, &wide)) return false;
  const std::size_t needle_length = std::strlen(needle);
  if (needle_length == 0u) return true;
  if (length < needle_length) return false;
  for (std::size_t start = 0; start + needle_length <= length; ++start) {
    bool equal = true;
    for (std::size_t i = 0; i < needle_length; ++i) {
      if (!FNameCharacterEquals(chars, static_cast<uint32_t>(start + i), wide, needle[i])) {
        equal = false;
        break;
      }
    }
    if (equal) return true;
  }
  return false;
}

template <typename T>
inline T ReadAt(const void* base, std::size_t offset) {
  T value{};
  std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(T));
  return value;
}

template <typename T>
inline void WriteAt(void* base, std::size_t offset, const T& value) {
  std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(T));
}

inline std::array<uint8_t, MAX_PATCH_BYTES> BytesOf(const void* data, std::size_t size) {
  std::array<uint8_t, MAX_PATCH_BYTES> bytes{};
  std::memcpy(bytes.data(), data, size);
  return bytes;
}

template <typename T>
inline std::array<uint8_t, MAX_PATCH_BYTES> BytesOfValue(const T& value) {
  return BytesOf(&value, sizeof(T));
}

inline std::array<uint8_t, MAX_PATCH_BYTES> FloatBytes(float value) {
  return BytesOfValue(value);
}

inline std::array<uint8_t, MAX_PATCH_BYTES> IntBytes(int32_t value) {
  return BytesOfValue(value);
}

inline bool BytesEqualArray(const std::array<uint8_t, MAX_PATCH_BYTES>& left,
                            const std::array<uint8_t, MAX_PATCH_BYTES>& right, uint8_t size) {
  return std::memcmp(left.data(), right.data(), size) == 0;
}

inline void ReadBytes(const uint8_t* address, uint8_t* out, uint8_t size) {
  std::memcpy(out, address, size);
}

inline void WriteBytes(uint8_t* address, const uint8_t* data, uint8_t size) {
  std::memcpy(address, data, size);
}

inline bool IdentifyObject(const uint8_t* object, ObjectRef* ref) {
  if (object == nullptr || ref == nullptr) return false;
  int32_t index = 0;
  std::memcpy(&index, object + OBJECT_INDEX_OFFSET, sizeof(index));
  uint8_t* const item = game_objects::GetItemByIndex(index);
  if (item == nullptr) return false;
  const uint8_t* current = nullptr;
  std::memcpy(&current, item, sizeof(current));
  if (current != object) return false;
  int32_t serial = 0;
  std::memcpy(&serial, item + 0x10, sizeof(serial));
  if (!game_objects::IsAlive(object, index, serial)) return false;
  ref->ptr = object;
  ref->index = index;
  ref->serial = serial;
  return true;
}

inline bool IsAliveRef(const ObjectRef& ref) {
  return ref.ptr != nullptr && game_objects::IsAlive(ref.ptr, ref.index, ref.serial);
}

template <std::size_t N>
inline std::size_t FindPatchIndex(const PatchTable<N>& table, const ObjectRef& owner,
                                  const uint8_t* address) {
  for (std::size_t i = 0; i < table.count; ++i) {
    const Patch& patch = table.entries[i];
    if (SameRef(patch.owner, owner) && patch.address == address) return i;
  }
  return N;
}

inline void RestorePatch(Patch& patch) {
  if (patch.address == nullptr || patch.size == 0 || patch.size > MAX_PATCH_BYTES) return;
  if (!IsAliveRef(patch.owner)) return;
  std::array<uint8_t, MAX_PATCH_BYTES> current{};
  ReadBytes(patch.address, current.data(), patch.size);
  if (!BytesEqualArray(current, patch.ours, patch.size)) return;
  if (!BytesEqualArray(patch.ours, patch.original, patch.size)) {
    WriteBytes(patch.address, patch.original.data(), patch.size);
  }
}

template <std::size_t N>
inline void RestoreAllPatches(PatchTable<N>& table) {
  for (std::size_t i = table.count; i > 0; --i) {
    RestorePatch(table.entries[i - 1u]);
  }
  table.count = 0;
}

template <std::size_t N>
inline bool ApplyPatch(PatchTable<N>& table, const ObjectRef& owner, uint8_t* address,
                       uint8_t size, const std::array<uint8_t, MAX_PATCH_BYTES>& expected_original,
                       const std::array<uint8_t, MAX_PATCH_BYTES>& desired,
                       std::size_t* index_out = nullptr) {
  if (owner.ptr == nullptr || address == nullptr || size == 0 || size > MAX_PATCH_BYTES) {
    return false;
  }
  if (!IsAliveRef(owner)) return false;
  std::array<uint8_t, MAX_PATCH_BYTES> current{};
  ReadBytes(address, current.data(), size);
  const std::size_t existing = FindPatchIndex(table, owner, address);
  if (existing < N) {
    Patch& patch = table.entries[existing];
    if (!BytesEqualArray(current, patch.original, size)
        && !BytesEqualArray(current, patch.ours, size)) {
      return false;
    }
    if (!BytesEqualArray(current, desired, size)) {
      WriteBytes(address, desired.data(), size);
    }
    patch.ours = desired;
    if (index_out != nullptr) *index_out = existing;
    return true;
  }
  if (!BytesEqualArray(current, expected_original, size)
      && !BytesEqualArray(current, desired, size)) {
    return false;
  }
  if (table.count >= N) return false;
  Patch& patch = table.entries[table.count];
  patch.owner = owner;
  patch.address = address;
  patch.size = size;
  patch.original = expected_original;
  patch.ours = desired;
  if (!BytesEqualArray(current, desired, size)) {
    WriteBytes(address, desired.data(), size);
  }
  if (index_out != nullptr) *index_out = table.count;
  ++table.count;
  return true;
}

template <std::size_t N>
inline bool UpdatePatch(PatchTable<N>& table, std::size_t index,
                        const std::array<uint8_t, MAX_PATCH_BYTES>& desired) {
  if (index >= table.count) return false;
  Patch& patch = table.entries[index];
  if (patch.address == nullptr || !IsAliveRef(patch.owner)) return false;
  std::array<uint8_t, MAX_PATCH_BYTES> current{};
  ReadBytes(patch.address, current.data(), patch.size);
  if (!BytesEqualArray(current, patch.original, patch.size)
      && !BytesEqualArray(current, patch.ours, patch.size)) {
    return false;
  }
  if (!BytesEqualArray(current, desired, patch.size)) {
    WriteBytes(patch.address, desired.data(), patch.size);
  }
  patch.ours = desired;
  return true;
}

inline void ClearBoolBit(uint8_t* address, uint8_t mask) {
  if (address == nullptr || mask == 0) return;
  uint8_t current = 0;
  ReadBytes(address, &current, 1);
  if ((current & mask) == 0) return;
  current = static_cast<uint8_t>(current & ~mask);
  WriteBytes(address, &current, 1);
}

inline void SetBoolBit(uint8_t* address, uint8_t mask) {
  if (address == nullptr || mask == 0) return;
  uint8_t current = 0;
  ReadBytes(address, &current, 1);
  if ((current & mask) != 0) return;
  current = static_cast<uint8_t>(current | mask);
  WriteBytes(address, &current, 1);
}

inline void RestoreOwedCanBlend(Binding& b) {
  if (!b.owed) return;
  if (b.can_blend_offset >= 0 && IsAliveRef(b.locomo)) {
    SetBoolBit(const_cast<uint8_t*>(b.locomo.ptr) + b.can_blend_offset, b.can_blend_mask);
  }
  b.owed = false;
}

inline bool SetWalkOnlyPatch(std::size_t index, uint8_t mask, bool value) {
  if (index >= state.patches.count) return false;
  Patch& patch = state.patches.entries[index];
  if (patch.address == nullptr || !IsAliveRef(patch.owner)) return false;
  uint8_t current = 0;
  ReadBytes(patch.address, &current, 1);
  if (current != patch.original[0] && current != patch.ours[0]) return false;
  const uint8_t desired = value ? static_cast<uint8_t>(current | mask)
                                : static_cast<uint8_t>(current & ~mask);
  if (desired != current) {
    WriteBytes(patch.address, &desired, 1);
  }
  patch.ours[0] = desired;
  return true;
}

inline uint64_t FieldTypeName(const uint8_t* property) {
  if (property == nullptr) return 0u;
  const uint8_t* field_class = ReadAt<const uint8_t*>(property, FFIELD_CLASS_OFFSET);
  if (field_class == nullptr) return 0u;
  return ReadAt<uint64_t>(field_class, 0u);
}

inline bool ResolveField(const uint8_t* struct_object, uint64_t name_value, uint64_t type_value,
                         uint64_t alternate_type_value, PropertyInfo* out) {
  if (struct_object == nullptr || out == nullptr) return false;
  int32_t struct_size = 0;
  std::memcpy(&struct_size, struct_object + USTRUCT_SIZE_OFFSET, sizeof(struct_size));
  if (struct_size <= 0) return false;
  const uint8_t* const property = game_objects::FindProperty(struct_object, name_value);
  if (property == nullptr) return false;
  const uint64_t actual_type = FieldTypeName(property);
  if (actual_type != type_value
      && (alternate_type_value == 0u || actual_type != alternate_type_value)) {
    return false;
  }
  int32_t offset = 0;
  std::memcpy(&offset, property + FPROPERTY_OFFSET_OFFSET, sizeof(offset));
  if (offset < 0) return false;
  PropertyInfo info{};
  info.property = property;
  info.offset = offset;
  if (actual_type == state.names.struct_property) {
    const uint8_t* const nested = ReadAt<const uint8_t*>(property, FPROPERTY_STRUCT_OFFSET);
    if (nested == nullptr) return false;
    int32_t nested_size = 0;
    std::memcpy(&nested_size, nested + USTRUCT_SIZE_OFFSET, sizeof(nested_size));
    if (nested_size <= 0) return false;
    info.struct_object = nested;
    info.size = nested_size;
    if (offset + info.size > struct_size) return false;
  } else if (actual_type == state.names.bool_property) {
    uint8_t field_size = 0;
    uint8_t byte_offset = 0;
    uint8_t byte_mask = 0;
    uint8_t field_mask = 0;
    std::memcpy(&field_size, property + FPROPERTY_BOOL_BYTES_OFFSET, 1);
    std::memcpy(&byte_offset, property + FPROPERTY_BOOL_BYTES_OFFSET + 1u, 1);
    std::memcpy(&byte_mask, property + FPROPERTY_BOOL_BYTES_OFFSET + 2u, 1);
    std::memcpy(&field_mask, property + FPROPERTY_BOOL_BYTES_OFFSET + 3u, 1);
    if (field_size == 0 || byte_mask == 0 || field_size > 8u) return false;
    info.size = 1;
    info.byte_offset = byte_offset;
    info.byte_mask = byte_mask;
    info.field_mask = field_mask;
    if (offset >= struct_size || byte_offset >= struct_size
        || offset + static_cast<int32_t>(byte_offset) + static_cast<int32_t>(field_size)
               > struct_size) {
      return false;
    }
  } else if (actual_type == state.names.array_property) {
    info.size = 16;
    if (offset + info.size > struct_size) return false;
  } else if (actual_type == state.names.object_property
             || actual_type == state.names.name_property) {
    info.size = 8;
    if (offset + info.size > struct_size) return false;
  } else if (actual_type == state.names.float_property
             || actual_type == state.names.int_property) {
    info.size = 4;
    if (offset + info.size > struct_size) return false;
  } else if (actual_type == state.names.byte_property
             || actual_type == state.names.enum_property) {
    info.size = 1;
    if (offset + info.size > struct_size) return false;
  } else {
    return false;
  }
  *out = info;
  return true;
}

inline bool GetArrayInnerStruct(const uint8_t* array_property, uint64_t expected_struct_name,
                                const uint8_t** struct_out, int32_t* stride_out) {
  if (array_property == nullptr || struct_out == nullptr || stride_out == nullptr) return false;
  if (FieldTypeName(array_property) != state.names.array_property) return false;
  const uint8_t* const inner =
      ReadAt<const uint8_t*>(array_property, FPROPERTY_ARRAY_INNER_OFFSET);
  if (inner == nullptr || FieldTypeName(inner) != state.names.struct_property) return false;
  const uint8_t* const nested = ReadAt<const uint8_t*>(inner, FPROPERTY_STRUCT_OFFSET);
  if (nested == nullptr) return false;
  if (expected_struct_name != 0u
      && ReadAt<uint64_t>(nested, OBJECT_NAME_OFFSET) != expected_struct_name) {
    return false;
  }
  int32_t stride = 0;
  std::memcpy(&stride, nested + USTRUCT_SIZE_OFFSET, sizeof(stride));
  if (stride <= 0 || stride > 0x10000) return false;
  *struct_out = nested;
  *stride_out = stride;
  return true;
}

inline bool ReadArrayAt(const uint8_t* base, int32_t offset, int32_t max_count,
                        ArrayView* out) {
  if (base == nullptr || offset < 0 || max_count < 0 || out == nullptr) return false;
  const uint8_t* data = nullptr;
  std::memcpy(&data, base + offset, sizeof(data));
  int32_t count = 0;
  std::memcpy(&count, base + offset + 8, sizeof(count));
  if (count < 0 || count > max_count) return false;
  if (count > 0 && data == nullptr) return false;
  out->data = data;
  out->count = count;
  return true;
}

inline bool DerivesFromStruct(const uint8_t* struct_object, uint64_t base_name) {
  const uint8_t* current = struct_object;
  for (int32_t depth = 0; current != nullptr && depth < game_objects::MAX_PROPERTY_LOOKUP_DEPTH;
       ++depth) {
    if (ReadAt<uint64_t>(current, OBJECT_NAME_OFFSET) == base_name) return true;
    const uint8_t* const super = ReadAt<const uint8_t*>(current, USTRUCT_SUPER_OFFSET);
    if (super == current) break;
    current = super;
  }
  return false;
}

inline void InitializeNames() {
  if (state.names.ready) return;
  Names& n = state.names;
  n.anim_node_base = game_objects::MakeName(L"AnimNode_Base");
  n.anim_node_state_machine = game_objects::MakeName(L"AnimNode_StateMachine");
  n.anim_node_sequence_player = game_objects::MakeName(L"AnimNode_SequencePlayer");
  n.anim_node_blend_space_player = game_objects::MakeName(L"AnimNode_BlendSpacePlayer");
  n.anim_node_rotation_offset_blend_space =
      game_objects::MakeName(L"AnimNode_RotationOffsetBlendSpace");
  n.anim_node_blend_list_by_bool = game_objects::MakeName(L"AnimNode_BlendListByBool");
  n.baked_animation_state_machine = game_objects::MakeName(L"BakedAnimationStateMachine");
  n.baked_animation_state = game_objects::MakeName(L"BakedAnimationState");
  n.animation_transition_between_states =
      game_objects::MakeName(L"AnimationTransitionBetweenStates");
  n.blend_sample = game_objects::MakeName(L"BlendSample");
  n.anim_sync_marker = game_objects::MakeName(L"AnimSyncMarker");
  n.enhanced_action_key_mapping = game_objects::MakeName(L"EnhancedActionKeyMapping");
  n.input_modifier_dead_zone = game_objects::MakeName(L"InputModifierDeadZone");
  n.function_class = game_objects::MakeName(L"Function");
  n.abp_rec_locomo_c = game_objects::MakeName(L"ABP_RecLocomo_C");
  for (std::size_t i = 0; i < MOVEMENT_PROFILES.size(); ++i) {
    n.walk_loop_anim_names[i] =
        game_objects::MakeName(MOVEMENT_PROFILES[i].walk_loop_anim_name);
  }
  n.game_engine = game_objects::MakeName(L"GameEngine");
  n.float_property = game_objects::MakeName(L"FloatProperty");
  n.bool_property = game_objects::MakeName(L"BoolProperty");
  n.int_property = game_objects::MakeName(L"IntProperty");
  n.object_property = game_objects::MakeName(L"ObjectProperty");
  n.name_property = game_objects::MakeName(L"NameProperty");
  n.struct_property = game_objects::MakeName(L"StructProperty");
  n.array_property = game_objects::MakeName(L"ArrayProperty");
  n.byte_property = game_objects::MakeName(L"ByteProperty");
  n.enum_property = game_objects::MakeName(L"EnumProperty");
  n.game_instance = game_objects::MakeName(L"GameInstance");
  n.local_players = game_objects::MakeName(L"LocalPlayers");
  n.player_controller = game_objects::MakeName(L"PlayerController");
  n.pawn = game_objects::MakeName(L"Pawn");
  n.player_input = game_objects::MakeName(L"PlayerInput");
  n.mesh = game_objects::MakeName(L"Mesh");
  n.character_movement = game_objects::MakeName(L"CharacterMovement");
  n.anim_root_motion_translation_scale =
      game_objects::MakeName(L"AnimRootMotionTranslationScale");
  n.linked_instances = game_objects::MakeName(L"LinkedInstances");
  n.anim_script_instance = game_objects::MakeName(L"AnimScriptInstance");
  n.movement_mode = game_objects::MakeName(L"MovementMode");
  n.max_walk_speed = game_objects::MakeName(L"MaxWalkSpeed");
  n.enhanced_action_mappings = game_objects::MakeName(L"EnhancedActionMappings");
  n.baked_state_machines = game_objects::MakeName(L"BakedStateMachines");
  n.machine_name = game_objects::MakeName(L"MachineName");
  n.initial_state = game_objects::MakeName(L"InitialState");
  n.states = game_objects::MakeName(L"States");
  n.transitions = game_objects::MakeName(L"Transitions");
  n.state_name = game_objects::MakeName(L"StateName");
  n.player_node_indices = game_objects::MakeName(L"PlayerNodeIndices");
  n.previous_state = game_objects::MakeName(L"PreviousState");
  n.next_state = game_objects::MakeName(L"NextState");
  n.crossfade_duration = game_objects::MakeName(L"CrossfadeDuration");
  n.state_machine_index_in_class = game_objects::MakeName(L"StateMachineIndexInClass");
  n.blend_pose = game_objects::MakeName(L"BlendPose");
  n.blend_time = game_objects::MakeName(L"BlendTime");
  n.sequence = game_objects::MakeName(L"Sequence");
  n.base_pose = game_objects::MakeName(L"BasePose");
  n.start_position = game_objects::MakeName(L"StartPosition");
  n.group_name = game_objects::MakeName(L"GroupName");
  n.move_loop_bs = game_objects::MakeName(L"MoveLoopBS");
  n.move_start_bs = game_objects::MakeName(L"MoveStartBS");
  n.run_jump_land = game_objects::MakeName(L"RunJumpLand");
  n.walk_loop_anim = game_objects::MakeName(L"WalkLoopAnim");
  n.walk_end_anim = game_objects::MakeName(L"WalkEndAnim");
  n.flip_turn = game_objects::MakeName(L"FlipTurn");
  n.can_blend_into_run_stop = game_objects::MakeName(L"CanBlendIntoRunStop");
  n.flip_anima = game_objects::MakeName(L"FlipAnima");
  n.run_stop_anima = game_objects::MakeName(L"RunStopAnima");
  n.run_fwd_stop_left = game_objects::MakeName(L"RunFwdStopLeft");
  n.run_fwd_stop_left2 = game_objects::MakeName(L"RunFwdStopLeft2");
  n.run_fwd_stop_right = game_objects::MakeName(L"RunFwdStopRight");
  n.run_fwd_stop_right2 = game_objects::MakeName(L"RunFwdStopRight2");
  n.run_flip_left = game_objects::MakeName(L"RunFlipLeft");
  n.run_flip_right = game_objects::MakeName(L"RunFlipRight");
  n.sprint_flip_left = game_objects::MakeName(L"SprintFlipLeft");
  n.sprint_flip_right = game_objects::MakeName(L"SprintFlipRight");
  n.actual_horizontal_speed = game_objects::MakeName(L"ActualHorizontalSpeed");
  n.movement_input_strength = game_objects::MakeName(L"MovementInputStrength");
  n.has_movement_input = game_objects::MakeName(L"HasMovementInput");
  n.desired_walk_speed_level = game_objects::MakeName(L"DesiredWalkSpeedLevel");
  n.delta_angle_control_and_capsule = game_objects::MakeName(L"DeltaAngleControlAndCapsule");
  n.owner_rec_locomo_comp = game_objects::MakeName(L"OwnerRecLocomoComp");
  n.actual_speed = game_objects::MakeName(L"ActualSpeed");
  n.max_walk_speed_level_while_walking =
      game_objects::MakeName(L"MaxWalkSpeedLevelWhileWalking");
  n.walk_speed_level_interp_speed_walking =
      game_objects::MakeName(L"WalkSpeedLevelInterpSpeedWalking");
  n.proxy = game_objects::MakeName(L"Proxy");
  n.b_walk_only = game_objects::MakeName(L"bWalkOnly");
  n.sample_data = game_objects::MakeName(L"SampleData");
  n.animation = game_objects::MakeName(L"Animation");
  n.sample_value = game_objects::MakeName(L"SampleValue");
  n.rate_scale = game_objects::MakeName(L"RateScale");
  n.x = game_objects::MakeName(L"X");
  n.y = game_objects::MakeName(L"Y");
  n.authored_sync_markers = game_objects::MakeName(L"AuthoredSyncMarkers");
  n.marker_name = game_objects::MakeName(L"MarkerName");
  n.time = game_objects::MakeName(L"Time");
  n.sequence_length = game_objects::MakeName(L"SequenceLength");
  n.target_weight_interpolation_speed_per_sec =
      game_objects::MakeName(L"TargetWeightInterpolationSpeedPerSec");
  n.execute_ubergraph = game_objects::MakeName(L"ExecuteUbergraph_ABP_RecLocomo");
  n.correct_mesh_rotation = game_objects::MakeName(L"CorrectMeshRotation");
  n.get_delta_angles = game_objects::MakeName(L"GetDeltaAngles");
  n.control_input_dir = game_objects::MakeName(L"ControlInputDir");
  n.action = game_objects::MakeName(L"Action");
  n.key = game_objects::MakeName(L"Key");
  n.key_name = game_objects::MakeName(L"KeyName");
  n.modifiers = game_objects::MakeName(L"Modifiers");
  n.lower_threshold = game_objects::MakeName(L"LowerThreshold");
  n.machine_on_land = game_objects::MakeName(L"OnLand");
  n.machine_walk = game_objects::MakeName(L"WalkMachine");
  n.machine_base_layer = game_objects::MakeName(L"RecLocomoBaseLayerStates");
  n.state_run = game_objects::MakeName(L"Run");
  n.state_runstop = game_objects::MakeName(L"runstop");
  n.state_runbegin = game_objects::MakeName(L"runbegin");
  n.state_flip = game_objects::MakeName(L"Flip");
  n.state_entry_conduit = game_objects::MakeName(L"EntryConduit");
  n.state_idle = game_objects::MakeName(L"Idle");
  n.state_walk_start = game_objects::MakeName(L"WalkStart");
  n.state_walk_loop = game_objects::MakeName(L"WalkLoop");
  n.state_walk_end = game_objects::MakeName(L"WalkEnd");
  n.state_landing = game_objects::MakeName(L"Landing");
  n.marker_r = game_objects::MakeName(L"R");
  n.marker_lf = game_objects::MakeName(L"LF");
  n.marker_l = game_objects::MakeName(L"L");
  n.marker_rf = game_objects::MakeName(L"RF");

  auto set_spec = [&](ChainField field, uint64_t name, uint64_t type, uint64_t type2,
                      const char* label) {
    PropertySpec& spec = state.chain_specs[static_cast<std::size_t>(field)];
    spec.name = name;
    spec.type = type;
    spec.type2 = type2;
    spec.label = label;
  };
  set_spec(ChainField::GAME_ENGINE_GAME_INSTANCE, n.game_instance, n.object_property, 0u,
           "GameInstance");
  set_spec(ChainField::GAME_INSTANCE_LOCAL_PLAYERS, n.local_players, n.array_property, 0u,
           "LocalPlayers");
  set_spec(ChainField::LOCAL_PLAYER_PLAYER_CONTROLLER, n.player_controller, n.object_property, 0u,
           "PlayerController");
  set_spec(ChainField::CONTROLLER_PAWN, n.pawn, n.object_property, 0u, "Pawn");
  set_spec(ChainField::CONTROLLER_PLAYER_INPUT, n.player_input, n.object_property, 0u,
           "PlayerInput");
  set_spec(ChainField::PAWN_MESH, n.mesh, n.object_property, 0u, "Mesh");
  set_spec(ChainField::PAWN_CHARACTER_MOVEMENT, n.character_movement, n.object_property, 0u,
           "CharacterMovement");
  set_spec(ChainField::PAWN_ANIM_ROOT_MOTION_SCALE, n.anim_root_motion_translation_scale,
           n.float_property, 0u, "AnimRootMotionTranslationScale");
  set_spec(ChainField::MESH_LINKED_INSTANCES, n.linked_instances, n.array_property, 0u,
           "LinkedInstances");
  set_spec(ChainField::MESH_ANIM_SCRIPT_INSTANCE, n.anim_script_instance, n.object_property, 0u,
           "AnimScriptInstance");
  set_spec(ChainField::MOVEMENT_MODE, n.movement_mode, n.byte_property, n.enum_property,
           "MovementMode");
  set_spec(ChainField::MOVEMENT_MAX_WALK_SPEED, n.max_walk_speed, n.float_property, 0u,
           "MaxWalkSpeed");
  n.ready = true;
}

inline void WarnOnce(bool& warned, const char* feature, const char* name) {
  if (warned) return;
  warned = true;
  renodx::utils::log::w(
      "fate-extra character_movement: ", feature, " unavailable: ", name);
}

inline bool EnsureChainField(ChainField field, const uint8_t* cls, int32_t* offset,
                             const char** failure) {
  if (cls == nullptr || offset == nullptr) return false;
  const std::size_t slot = static_cast<std::size_t>(field);
  ChainFieldCache& cache = state.chain_cache[slot];
  const PropertySpec& spec = state.chain_specs[slot];
  if (cache.cls != cls) {
    cache.cls = cls;
    cache.offset = -1;
    cache.attempted = false;
  }
  if (!cache.attempted) {
    cache.attempted = true;
    PropertyInfo info{};
    if (ResolveField(cls, spec.name, spec.type, spec.type2, &info)) {
      cache.offset = info.offset;
    }
  }
  if (cache.offset < 0) {
    if (failure != nullptr && *failure == nullptr) *failure = spec.label;
    return false;
  }
  *offset = cache.offset;
  return true;
}

inline bool GetObjectClassAlive(const uint8_t* object, const uint8_t** cls_out) {
  if (object == nullptr || cls_out == nullptr) return false;
  const uint8_t* const cls = ReadAt<const uint8_t*>(object, OBJECT_CLASS_OFFSET);
  if (cls == nullptr) return false;
  ObjectRef cls_ref{};
  if (!IdentifyObject(cls, &cls_ref)) return false;
  *cls_out = cls;
  return true;
}

inline bool FollowPointerField(const uint8_t* owner, ChainField field, ObjectRef* out,
                               const char** failure) {
  if (owner == nullptr || out == nullptr) return false;
  const uint8_t* cls = nullptr;
  if (!GetObjectClassAlive(owner, &cls)) return false;
  int32_t offset = -1;
  if (!EnsureChainField(field, cls, &offset, failure)) return false;
  const uint8_t* const pointer = ReadAt<const uint8_t*>(owner, offset);
  if (pointer == nullptr) return false;
  return IdentifyObject(pointer, out);
}

inline bool ReadOwnerArrayField(const uint8_t* owner, ChainField field, int32_t max_count,
                                ArrayView* out, const char** failure) {
  if (owner == nullptr || out == nullptr) return false;
  const uint8_t* cls = nullptr;
  if (!GetObjectClassAlive(owner, &cls)) return false;
  int32_t offset = -1;
  if (!EnsureChainField(field, cls, &offset, failure)) return false;
  if (!ReadArrayAt(owner, offset, max_count, out)) {
    if (failure != nullptr && *failure == nullptr) {
      *failure = state.chain_specs[static_cast<std::size_t>(field)].label;
    }
    return false;
  }
  return true;
}

inline const uint8_t* FindFunctionChild(const uint8_t* class_object, uint64_t name_value) {
  if (class_object == nullptr) return nullptr;
  const uint8_t* child = ReadAt<const uint8_t*>(class_object, USTRUCT_CHILDREN_OFFSET);
  for (int32_t i = 0; child != nullptr && i < game_objects::MAX_PROPERTY_LOOKUP_DEPTH; ++i) {
    ObjectRef child_ref{};
    if (IdentifyObject(child, &child_ref)
        && ReadAt<uint64_t>(child, OBJECT_NAME_OFFSET) == name_value) {
      const uint8_t* const child_class = ReadAt<const uint8_t*>(child, OBJECT_CLASS_OFFSET);
      if (child_class != nullptr
          && ReadAt<uint64_t>(child_class, OBJECT_NAME_OFFSET) == state.names.function_class) {
        return child;
      }
    }
    const uint8_t* const next = ReadAt<const uint8_t*>(child, UFIELD_NEXT_OFFSET);
    if (next == child) break;
    child = next;
  }
  return nullptr;
}

inline bool FindGameEngine(ObjectRef* out) {
  if (out == nullptr || game_objects::state.count_address == nullptr
      || game_objects::state.chunk_table_address == nullptr) {
    return false;
  }
  const int32_t count = ReadAt<int32_t>(game_objects::state.count_address, 0u);
  if (count <= 0 || count > 2000000) return false;
  const uint8_t* const chunks =
      ReadAt<const uint8_t*>(game_objects::state.chunk_table_address, 0u);
  if (chunks == nullptr) return false;
  constexpr int32_t chunk_size = 65536;
  for (int32_t chunk_index = 0; chunk_index * chunk_size < count; ++chunk_index) {
    const uint8_t* const chunk =
        ReadAt<const uint8_t*>(chunks, static_cast<std::size_t>(chunk_index) * sizeof(void*));
    if (chunk == nullptr) continue;
    const int32_t start = chunk_index * chunk_size;
    const int32_t chunk_count = std::min(chunk_size, count - start);
    for (int32_t i = 0; i < chunk_count; ++i) {
      const uint8_t* const item = chunk + static_cast<std::size_t>(i) * 0x18u;
      const uint8_t* object = nullptr;
      std::memcpy(&object, item, sizeof(object));
      if (object == nullptr) continue;
      const int32_t flags = ReadAt<int32_t>(item, 0x8u);
      if ((static_cast<uint32_t>(flags) & 0x30000000u) != 0u) continue;
      const uint8_t* const cls = ReadAt<const uint8_t*>(object, OBJECT_CLASS_OFFSET);
      if (cls == nullptr) continue;
      if (!DerivesFromStruct(cls, state.names.game_engine)) continue;
      const uint8_t* const object_name = object + OBJECT_NAME_OFFSET;
      if (FNameStartsWithAscii(object_name, "Default__")) continue;
      ObjectRef ref{};
      if (!IdentifyObject(object, &ref)) continue;
      *out = ref;
      return true;
    }
  }
  return false;
}

struct PlayerChain {
  ObjectRef game_instance{};
  ObjectRef controller{};
  ObjectRef player_input{};
  ObjectRef pawn{};
  ObjectRef mesh{};
  ObjectRef anim_instance{};
  ObjectRef locomo{};
};

inline bool ResolvePlayerChain(double now, bool include_movement, PlayerChain* chain,
                               const char** dead_zone_failure,
                               const char** movement_failure) {
  if (chain == nullptr) return false;
  *chain = {};
  if (!state.names.ready) InitializeNames();
  if (!IsAliveRef(state.engine)) {
    if (now < state.next_engine_scan) return false;
    if (!FindGameEngine(&state.engine)) {
      state.next_engine_scan = now + 1.0;
      return false;
    }
    state.next_engine_scan = 0.0;
  }
  const char* failure = nullptr;
  if (!FollowPointerField(state.engine.ptr, ChainField::GAME_ENGINE_GAME_INSTANCE,
                          &chain->game_instance, &failure)) {
    if (failure != nullptr) {
      if (dead_zone_failure != nullptr && *dead_zone_failure == nullptr) {
        *dead_zone_failure = failure;
      }
      if (movement_failure != nullptr && *movement_failure == nullptr) {
        *movement_failure = failure;
      }
    }
    return false;
  }
  ArrayView local_players{};
  failure = nullptr;
  if (!ReadOwnerArrayField(chain->game_instance.ptr, ChainField::GAME_INSTANCE_LOCAL_PLAYERS,
                           MAX_LOCAL_PLAYERS, &local_players, &failure)) {
    if (failure != nullptr) {
      if (dead_zone_failure != nullptr && *dead_zone_failure == nullptr) {
        *dead_zone_failure = failure;
      }
      if (movement_failure != nullptr && *movement_failure == nullptr) {
        *movement_failure = failure;
      }
    }
    return false;
  }
  if (local_players.count <= 0) return false;
  const uint8_t* local_player_ptr = nullptr;
  std::memcpy(&local_player_ptr, local_players.data, sizeof(local_player_ptr));
  if (local_player_ptr == nullptr) return false;
  ObjectRef local_player{};
  if (!IdentifyObject(local_player_ptr, &local_player)) return false;

  failure = nullptr;
  if (!FollowPointerField(local_player.ptr, ChainField::LOCAL_PLAYER_PLAYER_CONTROLLER,
                          &chain->controller, &failure)) {
    if (failure != nullptr) {
      if (dead_zone_failure != nullptr && *dead_zone_failure == nullptr) {
        *dead_zone_failure = failure;
      }
      if (movement_failure != nullptr && *movement_failure == nullptr) {
        *movement_failure = failure;
      }
    }
    return false;
  }

  failure = nullptr;
  if (!FollowPointerField(chain->controller.ptr, ChainField::CONTROLLER_PLAYER_INPUT,
                          &chain->player_input, &failure)) {
    if (failure != nullptr && dead_zone_failure != nullptr && *dead_zone_failure == nullptr) {
      *dead_zone_failure = failure;
    }
  }
  if (!include_movement) return true;

  failure = nullptr;
  if (!FollowPointerField(chain->controller.ptr, ChainField::CONTROLLER_PAWN, &chain->pawn,
                          &failure)) {
    if (failure != nullptr && movement_failure != nullptr && *movement_failure == nullptr) {
      *movement_failure = failure;
    }
    return true;
  }

  failure = nullptr;
  if (!FollowPointerField(chain->pawn.ptr, ChainField::PAWN_MESH, &chain->mesh, &failure)) {
    if (failure != nullptr && movement_failure != nullptr && *movement_failure == nullptr) {
      *movement_failure = failure;
    }
    return true;
  }

  ArrayView linked_instances{};
  failure = nullptr;
  if (!ReadOwnerArrayField(chain->mesh.ptr, ChainField::MESH_LINKED_INSTANCES,
                           MAX_LINKED_INSTANCES, &linked_instances, &failure)) {
    if (failure != nullptr && movement_failure != nullptr && *movement_failure == nullptr) {
      *movement_failure = failure;
    }
  } else {
    for (int32_t i = 0; i < linked_instances.count; ++i) {
      const uint8_t* instance_ptr =
          ReadAt<const uint8_t*>(linked_instances.data, static_cast<std::size_t>(i) * sizeof(void*));
      if (instance_ptr == nullptr) continue;
      ObjectRef instance{};
      if (!IdentifyObject(instance_ptr, &instance)) continue;
      const uint8_t* const instance_class =
          ReadAt<const uint8_t*>(instance_ptr, OBJECT_CLASS_OFFSET);
      if (instance_class == nullptr) continue;
      ObjectRef class_ref{};
      if (!IdentifyObject(instance_class, &class_ref)) continue;
      if (ReadAt<uint64_t>(instance_class, OBJECT_NAME_OFFSET) == state.names.abp_rec_locomo_c) {
        chain->locomo = instance;
        break;
      }
    }
  }

  failure = nullptr;
  if (!FollowPointerField(chain->mesh.ptr, ChainField::MESH_ANIM_SCRIPT_INSTANCE,
                          &chain->anim_instance, &failure)) {
    if (failure != nullptr && movement_failure != nullptr && *movement_failure == nullptr) {
      *movement_failure = failure;
    }
  }
  return true;
}

inline void ResetDeadZoneState() {
  state.dead = DeadZoneState{};
  state.dead.sticks[LEFT_STICK_INDEX].action_prefix = "IA_Axis_Left_";
  state.dead.sticks[LEFT_STICK_INDEX].option = &options::left_stick_dead_zone;
  state.dead.sticks[RIGHT_STICK_INDEX].action_prefix = "IA_Axis_Right_";
  state.dead.sticks[RIGHT_STICK_INDEX].option = &options::right_stick_dead_zone;
  for (DeadZoneStick& stick : state.dead.sticks) {
    stick.last_slider = -1.f;
    stick.force_scan = true;
  }
}

inline uint8_t MatchActionSticks(uint64_t name_value) {
  DeadZoneState& dead = state.dead;
  DeadZoneShared& shared = dead.shared;
  for (std::size_t i = 0; i < shared.action_name_count; ++i) {
    if (shared.action_names[i].value == name_value) return shared.action_names[i].sticks;
  }
  uint8_t sticks = 0u;
  for (std::size_t i = 0; i < DEAD_ZONE_STICK_COUNT; ++i) {
    const char* const prefix = dead.sticks[i].action_prefix;
    if (prefix != nullptr && FNameStartsWithAscii(&name_value, prefix)) {
      sticks = static_cast<uint8_t>(sticks | (1u << i));
    }
  }
  if (shared.action_name_count < MAX_CACHED_NAMES) {
    shared.action_names[shared.action_name_count++] = {.value = name_value, .sticks = sticks};
  }
  return sticks;
}

inline bool MatchGamepadKeyName(uint64_t name_value) {
  DeadZoneShared& shared = state.dead.shared;
  for (std::size_t i = 0; i < shared.key_name_count; ++i) {
    if (shared.key_names[i].value == name_value) return shared.key_names[i].match;
  }
  const bool match = FNameContainsAscii(&name_value, "Gamepad");
  if (shared.key_name_count < MAX_CACHED_NAMES) {
    shared.key_names[shared.key_name_count++] = {.value = name_value, .match = match};
  }
  return match;
}

inline bool ResolveDeadZoneLayout(const uint8_t* cls, const char** failure) {
  DeadZoneShared& dead = state.dead.shared;
  if (dead.layout_attempted && dead.input_class == cls) return dead.layout_valid;
  dead.input_class = cls;
  dead.layout_attempted = true;
  dead.layout_valid = false;
  const auto fail = [&](const char* label) {
    if (failure != nullptr && *failure == nullptr) *failure = label;
    return false;
  };
  PropertyInfo mappings{};
  if (!ResolveField(cls, state.names.enhanced_action_mappings, state.names.array_property, 0u,
                    &mappings)) {
    return fail("EnhancedActionMappings");
  }
  const uint8_t* mapping_struct = nullptr;
  int32_t mapping_size = 0;
  if (!GetArrayInnerStruct(mappings.property, state.names.enhanced_action_key_mapping,
                           &mapping_struct, &mapping_size)) {
    return fail("EnhancedActionKeyMapping");
  }
  PropertyInfo action{};
  if (!ResolveField(mapping_struct, state.names.action, state.names.object_property, 0u, &action)) {
    return fail("Action");
  }
  PropertyInfo key{};
  if (!ResolveField(mapping_struct, state.names.key, state.names.struct_property, 0u, &key)) {
    return fail("Key");
  }
  PropertyInfo key_name{};
  if (key.struct_object == nullptr
      || !ResolveField(key.struct_object, state.names.key_name, state.names.name_property, 0u,
                       &key_name)) {
    return fail("KeyName");
  }
  PropertyInfo modifiers{};
  if (!ResolveField(mapping_struct, state.names.modifiers, state.names.array_property, 0u,
                    &modifiers)) {
    return fail("Modifiers");
  }
  dead.mappings_offset = mappings.offset;
  dead.mapping_struct = mapping_struct;
  dead.mapping_size = mapping_size;
  dead.action_offset = action.offset;
  dead.key_offset = key.offset;
  dead.fkey_struct = key.struct_object;
  dead.key_name_offset = key_name.offset;
  dead.modifiers_offset = modifiers.offset;
  dead.layout_valid = true;
  return true;
}

inline bool ResolveModifierLayout(const uint8_t* cls, const char** failure) {
  DeadZoneShared& dead = state.dead.shared;
  if (dead.modifier_attempted && dead.modifier_class == cls) return dead.modifier_valid;
  dead.modifier_class = cls;
  dead.modifier_attempted = true;
  dead.modifier_valid = false;
  PropertyInfo lower{};
  if (!ResolveField(cls, state.names.lower_threshold, state.names.float_property, 0u, &lower)) {
    if (failure != nullptr && *failure == nullptr) *failure = "LowerThreshold";
    return false;
  }
  dead.lower_threshold_offset = lower.offset;
  dead.modifier_valid = true;
  return true;
}

inline void AddLiveModifier(DeadZoneStick& stick, const ObjectRef& owner, uint8_t* address) {
  for (std::size_t i = 0; i < stick.live_modifier_count; ++i) {
    if (SameRef(stick.live_modifiers[i].owner, owner)) return;
  }
  if (stick.live_modifier_count >= MAX_LIVE_MODIFIERS) return;
  stick.live_modifiers[stick.live_modifier_count++] = {.owner = owner, .address = address};
}

inline void PruneDeadPatches(DeadZoneStick& stick) {
  PatchTable<MAX_DEAD_ZONE_PATCHES>& table = stick.patches;
  for (std::size_t i = 0; i < table.count;) {
    if (!IsAliveRef(table.entries[i].owner)) {
      table.entries[i] = table.entries[--table.count];
      continue;
    }
    ++i;
  }
}

inline void ScanDeadZoneMappings(const uint8_t* input) {
  DeadZoneState& dead = state.dead;
  DeadZoneShared& shared = dead.shared;
  for (DeadZoneStick& stick : dead.sticks) {
    stick.live_modifier_count = 0;
  }
  ArrayView mappings{};
  if (!ReadArrayAt(input, shared.mappings_offset, MAX_ARRAY_LOOKUP, &mappings)) return;
  for (int32_t i = 0; i < mappings.count; ++i) {
    const uint8_t* const element =
        mappings.data + static_cast<std::size_t>(i) * static_cast<std::size_t>(shared.mapping_size);
    const uint8_t* const action_ptr =
        ReadAt<const uint8_t*>(element, static_cast<std::size_t>(shared.action_offset));
    if (action_ptr == nullptr) continue;
    ObjectRef action_ref{};
    if (!IdentifyObject(action_ptr, &action_ref)) continue;
    const uint64_t action_name = ReadAt<uint64_t>(action_ptr, OBJECT_NAME_OFFSET);
    const uint8_t action_sticks = MatchActionSticks(action_name);
    if (action_sticks == 0u) continue;
    const uint64_t key_name = ReadAt<uint64_t>(
        element, static_cast<std::size_t>(shared.key_offset + shared.key_name_offset));
    if (!MatchGamepadKeyName(key_name)) continue;
    ArrayView modifiers{};
    if (!ReadArrayAt(element, shared.modifiers_offset, MAX_LIVE_MODIFIERS, &modifiers)) continue;
    for (int32_t j = 0; j < modifiers.count; ++j) {
      const uint8_t* const modifier_ptr =
          ReadAt<const uint8_t*>(modifiers.data, static_cast<std::size_t>(j) * sizeof(void*));
      if (modifier_ptr == nullptr) continue;
      ObjectRef modifier_ref{};
      if (!IdentifyObject(modifier_ptr, &modifier_ref)) continue;
      const uint8_t* const modifier_class =
          ReadAt<const uint8_t*>(modifier_ptr, OBJECT_CLASS_OFFSET);
      if (modifier_class == nullptr) continue;
      ObjectRef modifier_class_ref{};
      if (!IdentifyObject(modifier_class, &modifier_class_ref)) continue;
      if (ReadAt<uint64_t>(modifier_class, OBJECT_NAME_OFFSET)
          != state.names.input_modifier_dead_zone) {
        continue;
      }
      const char* modifier_failure = nullptr;
      if (!ResolveModifierLayout(modifier_class, &modifier_failure)) {
        if (modifier_failure != nullptr) {
          WarnOnce(state.warned_dead_zone, "Stick Dead Zone", modifier_failure);
        }
        continue;
      }
      uint8_t* const lower_address =
          const_cast<uint8_t*>(modifier_ptr) + shared.lower_threshold_offset;
      for (std::size_t s = 0; s < DEAD_ZONE_STICK_COUNT; ++s) {
        if ((action_sticks & static_cast<uint8_t>(1u << s)) == 0u) continue;
        DeadZoneStick& stick = dead.sticks[s];
        if (stick.last_slider >= 25.f) continue;
        const float threshold = stick.last_slider * 0.01f;
        AddLiveModifier(stick, modifier_ref, lower_address);
        const std::size_t existing = FindPatchIndex(stick.patches, modifier_ref, lower_address);
        if (existing < MAX_DEAD_ZONE_PATCHES) {
          UpdatePatch(stick.patches, existing, FloatBytes(threshold));
          continue;
        }
        const float current = ReadAt<float>(lower_address, 0u);
        if (current == GAME_DEAD_ZONE) {
          std::size_t index = 0;
          ApplyPatch(stick.patches, modifier_ref, lower_address, 4, FloatBytes(GAME_DEAD_ZONE),
                     FloatBytes(threshold), &index);
        }
      }
    }
  }
}

inline void UpdateDeadZoneSlider(std::size_t stick_index) {
  DeadZoneStick& stick = state.dead.sticks[stick_index];
  float setting = stick.option != nullptr ? *stick.option : 25.f;
  if (!std::isfinite(setting)) setting = 25.f;
  setting = std::clamp(setting, 0.f, 25.f);
  if (setting == stick.last_slider) return;
  if (setting >= 25.f) {
    RestoreAllPatches(stick.patches);
    stick.live_modifier_count = 0;
    stick.force_scan = false;
  } else {
    const float threshold = setting * 0.01f;
    for (std::size_t i = 0; i < stick.patches.count; ++i) {
      UpdatePatch(stick.patches, i, FloatBytes(threshold));
    }
    stick.force_scan = true;
  }
  stick.last_slider = setting;
}

inline void ProcessDeadZone(const uint8_t* input_ptr) {
  UpdateDeadZoneSlider(LEFT_STICK_INDEX);
  UpdateDeadZoneSlider(RIGHT_STICK_INDEX);
  DeadZoneState& dead = state.dead;
  DeadZoneShared& shared = dead.shared;
  bool any_active = false;
  for (DeadZoneStick& stick : dead.sticks) {
    if (stick.last_slider >= 25.f) continue;
    any_active = true;
    PruneDeadPatches(stick);
  }
  if (!any_active) return;
  if (input_ptr == nullptr) {
    shared.key_valid = false;
    for (DeadZoneStick& stick : dead.sticks) {
      stick.live_modifier_count = 0;
    }
    return;
  }
  const uint8_t* const input_class = ReadAt<const uint8_t*>(input_ptr, OBJECT_CLASS_OFFSET);
  if (input_class == nullptr) return;
  ObjectRef input_class_ref{};
  if (!IdentifyObject(input_class, &input_class_ref)) return;
  const char* layout_failure = nullptr;
  if (!ResolveDeadZoneLayout(input_class, &layout_failure)) {
    if (layout_failure != nullptr) {
      WarnOnce(state.warned_dead_zone, "Stick Dead Zone", layout_failure);
    }
    shared.key_valid = false;
    for (DeadZoneStick& stick : dead.sticks) {
      stick.live_modifier_count = 0;
    }
    return;
  }
  ArrayView mappings{};
  if (!ReadArrayAt(input_ptr, shared.mappings_offset, MAX_ARRAY_LOOKUP, &mappings)) {
    shared.key_valid = false;
    return;
  }
  const uint8_t* first_modifier = nullptr;
  if (mappings.count > 0 && mappings.data != nullptr) {
    ArrayView modifiers{};
    if (ReadArrayAt(mappings.data, shared.modifiers_offset, MAX_LIVE_MODIFIERS, &modifiers)
        && modifiers.count > 0) {
      first_modifier = ReadAt<const uint8_t*>(modifiers.data, 0u);
    }
  }
  bool force_scan = false;
  for (const DeadZoneStick& stick : dead.sticks) {
    if (stick.last_slider < 25.f && stick.force_scan) force_scan = true;
  }
  const bool changed = force_scan || !shared.key_valid || shared.key_input != input_ptr
                       || shared.key_data != mappings.data || shared.key_count != mappings.count
                       || shared.key_first_modifier != first_modifier;
  if (changed) {
    ScanDeadZoneMappings(input_ptr);
    for (DeadZoneStick& stick : dead.sticks) {
      if (stick.last_slider < 25.f) stick.force_scan = false;
    }
    shared.key_input = input_ptr;
    shared.key_data = mappings.data;
    shared.key_count = mappings.count;
    shared.key_first_modifier = first_modifier;
    shared.key_valid = true;
  }
}

inline float EffectiveDeadZone() {
  const DeadZoneStick& stick = state.dead.sticks[LEFT_STICK_INDEX];
  float setting = stick.option != nullptr ? *stick.option : 25.f;
  if (!std::isfinite(setting)) setting = 25.f;
  setting = std::clamp(setting, 0.f, 25.f);
  if (setting >= 25.f) return GAME_DEAD_ZONE;
  const float expected = setting * 0.01f;
  for (std::size_t i = 0; i < stick.live_modifier_count; ++i) {
    const LiveModifier& live = stick.live_modifiers[i];
    if (live.address == nullptr || !IsAliveRef(live.owner)) continue;
    const float value = ReadAt<float>(live.address, 0u);
    if (std::isfinite(value) && value == expected) return value;
  }
  return GAME_DEAD_ZONE;
}

enum class BindResult : uint8_t {
  BOUND,
  NOT_READY,
  NOT_APPLICABLE,
  FAILED,
};

inline BindResult BindPlayer(const PlayerChain& chain, Binding* out_binding,
                             const char** failure) {
  const Names& n = state.names;
  const auto fail_bind = [&](const char* label) {
    if (failure != nullptr && *failure == nullptr) *failure = label;
    RestoreAllPatches(state.patches);
    return BindResult::FAILED;
  };
  const uint8_t* const a = chain.locomo.ptr;
  const uint8_t* const m = chain.anim_instance.ptr;
  const uint8_t* const pawn = chain.pawn.ptr;
  if (a == nullptr || m == nullptr || pawn == nullptr) return fail_bind("Pawn");
  Binding b{};
  b.locomo = chain.locomo;
  b.anim_instance = chain.anim_instance;
  b.pawn = chain.pawn;

  const uint8_t* a_cls = ReadAt<const uint8_t*>(a, OBJECT_CLASS_OFFSET);
  if (a_cls == nullptr || !IdentifyObject(a_cls, &b.locomo_class)) {
    return fail_bind("ABP_RecLocomo_C");
  }
  const int32_t a_class_size = ReadAt<int32_t>(a_cls, USTRUCT_SIZE_OFFSET);
  if (a_class_size <= 0) return fail_bind("ABP_RecLocomo_C");

  PropertyInfo walk_loop_prop{};
  if (!ResolveField(a_cls, n.walk_loop_anim, n.object_property, 0u, &walk_loop_prop)) {
    return fail_bind("WalkLoopAnim");
  }
  const uint8_t* const walk_loop_ptr =
      ReadAt<const uint8_t*>(a, static_cast<std::size_t>(walk_loop_prop.offset));
  if (walk_loop_ptr == nullptr || !IdentifyObject(walk_loop_ptr, &b.walk_loop_anim)) {
    return BindResult::NOT_READY;
  }
  const uint64_t walk_loop_name = ReadAt<uint64_t>(walk_loop_ptr, OBJECT_NAME_OFFSET);
  const MovementProfile* profile = nullptr;
  for (std::size_t i = 0; i < MOVEMENT_PROFILES.size(); ++i) {
    if (walk_loop_name != n.walk_loop_anim_names[i]) continue;
    profile = &MOVEMENT_PROFILES[i];
    break;
  }
  if (profile == nullptr) return BindResult::NOT_APPLICABLE;
  b.profile = profile;

  const auto resolve_a = [&](uint64_t name, uint64_t type, const char* label,
                             PropertyInfo* info) -> const char* {
    return ResolveField(a_cls, name, type, 0u, info) ? nullptr : label;
  };
  PropertyInfo flip_turn_prop{};
  PropertyInfo can_blend_prop{};
  PropertyInfo flip_anima_prop{};
  PropertyInfo run_stop_anima_prop{};
  PropertyInfo run_fwd_stop_left_prop{};
  PropertyInfo run_fwd_stop_left2_prop{};
  PropertyInfo run_fwd_stop_right_prop{};
  PropertyInfo run_fwd_stop_right2_prop{};
  PropertyInfo run_flip_left_prop{};
  PropertyInfo run_flip_right_prop{};
  PropertyInfo sprint_flip_left_prop{};
  PropertyInfo sprint_flip_right_prop{};
  PropertyInfo actual_horizontal_speed_prop{};
  PropertyInfo movement_input_strength_prop{};
  PropertyInfo has_movement_input_prop{};
  PropertyInfo desired_walk_speed_level_prop{};
  PropertyInfo delta_angle_prop{};
  PropertyInfo actual_speed_prop{};
  PropertyInfo move_loop_prop{};
  PropertyInfo move_start_prop{};
  PropertyInfo run_jump_land_prop{};
  PropertyInfo walk_end_anim_prop{};
  PropertyInfo owner_component_prop{};
  if (const char* error = resolve_a(n.flip_turn, n.bool_property, "FlipTurn", &flip_turn_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.can_blend_into_run_stop, n.bool_property, "CanBlendIntoRunStop",
                    &can_blend_prop)) {
    return fail_bind(error);
  }
  if (const char* error = resolve_a(n.flip_anima, n.object_property, "FlipAnima", &flip_anima_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.run_stop_anima, n.object_property, "RunStopAnima", &run_stop_anima_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.run_fwd_stop_left, n.object_property, "RunFwdStopLeft",
                    &run_fwd_stop_left_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.run_fwd_stop_left2, n.object_property, "RunFwdStopLeft2",
                    &run_fwd_stop_left2_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.run_fwd_stop_right, n.object_property, "RunFwdStopRight",
                    &run_fwd_stop_right_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.run_fwd_stop_right2, n.object_property, "RunFwdStopRight2",
                    &run_fwd_stop_right2_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.run_flip_left, n.object_property, "RunFlipLeft", &run_flip_left_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.run_flip_right, n.object_property, "RunFlipRight", &run_flip_right_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.sprint_flip_left, n.object_property, "SprintFlipLeft",
                    &sprint_flip_left_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.sprint_flip_right, n.object_property, "SprintFlipRight",
                    &sprint_flip_right_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.actual_horizontal_speed, n.float_property, "ActualHorizontalSpeed",
                    &actual_horizontal_speed_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.movement_input_strength, n.float_property, "MovementInputStrength",
                    &movement_input_strength_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.has_movement_input, n.bool_property, "HasMovementInput",
                    &has_movement_input_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.desired_walk_speed_level, n.float_property, "DesiredWalkSpeedLevel",
                    &desired_walk_speed_level_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.delta_angle_control_and_capsule, n.float_property,
                    "DeltaAngleControlAndCapsule", &delta_angle_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.actual_speed, n.float_property, "ActualSpeed", &actual_speed_prop)) {
    return fail_bind(error);
  }
  if (const char* error = resolve_a(n.move_loop_bs, n.object_property, "MoveLoopBS", &move_loop_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.move_start_bs, n.object_property, "MoveStartBS", &move_start_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.run_jump_land, n.object_property, "RunJumpLand", &run_jump_land_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.walk_end_anim, n.object_property, "WalkEndAnim", &walk_end_anim_prop)) {
    return fail_bind(error);
  }
  if (const char* error =
          resolve_a(n.owner_rec_locomo_comp, n.object_property, "OwnerRecLocomoComp",
                    &owner_component_prop)) {
    return fail_bind(error);
  }
  const uint8_t* const move_loop_ptr =
      ReadAt<const uint8_t*>(a, static_cast<std::size_t>(move_loop_prop.offset));
  if (move_loop_ptr == nullptr || !IdentifyObject(move_loop_ptr, &b.move_loop_bs)) {
    return BindResult::NOT_READY;
  }
  const uint8_t* const move_start_ptr =
      ReadAt<const uint8_t*>(a, static_cast<std::size_t>(move_start_prop.offset));
  if (move_start_ptr == nullptr || !IdentifyObject(move_start_ptr, &b.move_start_bs)) {
    return BindResult::NOT_READY;
  }
  const uint8_t* const run_jump_land_ptr =
      ReadAt<const uint8_t*>(a, static_cast<std::size_t>(run_jump_land_prop.offset));
  if (run_jump_land_ptr == nullptr || !IdentifyObject(run_jump_land_ptr, &b.run_jump_land)) {
    return BindResult::NOT_READY;
  }
  const std::array<const PropertyInfo*, 4> flip_properties = {
      &run_flip_left_prop, &run_flip_right_prop, &sprint_flip_left_prop, &sprint_flip_right_prop};
  for (std::size_t i = 0; i < 4u; ++i) {
    const uint8_t* const flip_ptr =
        ReadAt<const uint8_t*>(a, static_cast<std::size_t>(flip_properties[i]->offset));
    if (flip_ptr == nullptr || !IdentifyObject(flip_ptr, &b.flip_animations[i])) {
      return BindResult::NOT_READY;
    }
  }

  const uint8_t* const owner_component_ptr =
      ReadAt<const uint8_t*>(a, static_cast<std::size_t>(owner_component_prop.offset));
  if (owner_component_ptr == nullptr
      || !IdentifyObject(owner_component_ptr, &b.owner_component)) {
    return BindResult::NOT_READY;
  }
  const uint8_t* owner_component_cls = nullptr;
  if (!GetObjectClassAlive(owner_component_ptr, &owner_component_cls)) {
    return fail_bind("OwnerRecLocomoComp");
  }
  PropertyInfo level_prop{};
  PropertyInfo interp_prop{};
  PropertyInfo control_input_dir_prop{};
  if (!ResolveField(owner_component_cls, n.max_walk_speed_level_while_walking, n.float_property,
                    0u, &level_prop)) {
    return fail_bind("MaxWalkSpeedLevelWhileWalking");
  }
  if (!ResolveField(owner_component_cls, n.walk_speed_level_interp_speed_walking,
                    n.float_property, 0u, &interp_prop)) {
    return fail_bind("WalkSpeedLevelInterpSpeedWalking");
  }
  if (!ResolveField(owner_component_cls, n.control_input_dir, n.struct_property, 0u,
                    &control_input_dir_prop)
      || control_input_dir_prop.size != 12) {
    return fail_bind("ControlInputDir");
  }
  if (ReadAt<float>(owner_component_ptr, static_cast<std::size_t>(level_prop.offset)) != 2.5f) {
    return fail_bind("MaxWalkSpeedLevelWhileWalking");
  }
  if (ReadAt<float>(owner_component_ptr, static_cast<std::size_t>(interp_prop.offset)) != 4.0f) {
    return fail_bind("WalkSpeedLevelInterpSpeedWalking");
  }
  b.level_offset = level_prop.offset;
  b.interp_offset = interp_prop.offset;
  b.control_input_dir_offset = control_input_dir_prop.offset;

  const uint8_t* m_cls = ReadAt<const uint8_t*>(m, OBJECT_CLASS_OFFSET);
  if (m_cls == nullptr || !IdentifyObject(m_cls, &b.anim_class)) {
    return fail_bind("Proxy");
  }
  PropertyInfo proxy_prop{};
  if (!ResolveField(m_cls, n.proxy, n.struct_property, 0u, &proxy_prop)) {
    return fail_bind("Proxy");
  }
  PropertyInfo bwalk_prop{};
  if (proxy_prop.struct_object == nullptr
      || !ResolveField(proxy_prop.struct_object, n.b_walk_only, n.bool_property, 0u,
                       &bwalk_prop)) {
    return fail_bind("bWalkOnly");
  }
  const int32_t m_class_size = ReadAt<int32_t>(m_cls, USTRUCT_SIZE_OFFSET);
  b.bwalk_offset = proxy_prop.offset + bwalk_prop.offset + bwalk_prop.byte_offset;
  if (m_class_size <= 0 || b.bwalk_offset < 0 || b.bwalk_offset >= m_class_size) {
    return fail_bind("bWalkOnly");
  }
  b.bwalk_mask = bwalk_prop.byte_mask;

  const uint8_t* pawn_cls = ReadAt<const uint8_t*>(pawn, OBJECT_CLASS_OFFSET);
  if (pawn_cls == nullptr || !IdentifyObject(pawn_cls, &b.pawn_class)) {
    return fail_bind("Pawn");
  }
  PropertyInfo root_motion_prop{};
  if (!ResolveField(pawn_cls, n.anim_root_motion_translation_scale, n.float_property, 0u,
                    &root_motion_prop)) {
    return fail_bind("AnimRootMotionTranslationScale");
  }
  if (ReadAt<float>(pawn, static_cast<std::size_t>(root_motion_prop.offset)) != 1.0f) {
    return fail_bind("AnimRootMotionTranslationScale");
  }
  PropertyInfo cm_prop{};
  if (!ResolveField(pawn_cls, n.character_movement, n.object_property, 0u, &cm_prop)) {
    return fail_bind("CharacterMovement");
  }
  const uint8_t* const cm_ptr =
      ReadAt<const uint8_t*>(pawn, static_cast<std::size_t>(cm_prop.offset));
  if (cm_ptr == nullptr || !IdentifyObject(cm_ptr, &b.character_movement)) {
    return BindResult::NOT_READY;
  }
  const uint8_t* cm_cls = nullptr;
  if (!GetObjectClassAlive(cm_ptr, &cm_cls)) return fail_bind("CharacterMovement");
  PropertyInfo movement_mode_prop{};
  PropertyInfo max_walk_speed_prop{};
  if (!ResolveField(cm_cls, n.movement_mode, n.byte_property, n.enum_property,
                    &movement_mode_prop)) {
    return fail_bind("MovementMode");
  }
  if (!ResolveField(cm_cls, n.max_walk_speed, n.float_property, 0u, &max_walk_speed_prop)) {
    return fail_bind("MaxWalkSpeed");
  }
  b.movement_mode_offset = movement_mode_prop.offset;
  b.max_walk_speed_offset = max_walk_speed_prop.offset;
  b.root_motion_offset = root_motion_prop.offset;

  struct NodeEntry {
    int32_t offset = -1;
    const uint8_t* struct_object = nullptr;
    uint64_t struct_name = 0u;
  };
  std::array<NodeEntry, MAX_NODES> nodes{};
  std::size_t node_count = 0;
  const uint8_t* property = ReadAt<const uint8_t*>(a_cls, USTRUCT_PROPERTIES_OFFSET);
  for (int32_t i = 0; property != nullptr && i < game_objects::MAX_PROPERTY_LOOKUP_DEPTH; ++i) {
    if (FieldTypeName(property) == n.struct_property) {
      const uint8_t* const nested = ReadAt<const uint8_t*>(property, FPROPERTY_STRUCT_OFFSET);
      if (nested != nullptr && DerivesFromStruct(nested, n.anim_node_base)) {
        if (node_count >= MAX_NODES) return fail_bind("AnimNode_Base");
        const int32_t offset = ReadAt<int32_t>(property, FPROPERTY_OFFSET_OFFSET);
        const int32_t nested_size = ReadAt<int32_t>(nested, USTRUCT_SIZE_OFFSET);
        if (offset < 0 || nested_size <= 0 || offset + nested_size > a_class_size) {
          return fail_bind("AnimNode_Base");
        }
        nodes[node_count++] = {.offset = offset,
                               .struct_object = nested,
                               .struct_name = ReadAt<uint64_t>(nested, OBJECT_NAME_OFFSET)};
      }
    }
    const uint8_t* const next = ReadAt<const uint8_t*>(property, FFIELD_NEXT_OFFSET);
    if (next == property) break;
    property = next;
  }
  if (node_count == 0u) return fail_bind("AnimNode_Base");

  const uint8_t* meta_cls = ReadAt<const uint8_t*>(a_cls, OBJECT_CLASS_OFFSET);
  ObjectRef meta_cls_ref{};
  if (meta_cls == nullptr || !IdentifyObject(meta_cls, &meta_cls_ref)) {
    return fail_bind("BakedStateMachines");
  }
  PropertyInfo baked_prop{};
  if (!ResolveField(meta_cls, n.baked_state_machines, n.array_property, 0u, &baked_prop)) {
    return fail_bind("BakedStateMachines");
  }
  ArrayView machines{};
  if (!ReadArrayAt(a_cls, baked_prop.offset, MAX_CHAIN_OBJECTS, &machines)) {
    return fail_bind("BakedStateMachines");
  }
  const uint8_t* machine_struct = nullptr;
  int32_t machine_stride = 0;
  if (!GetArrayInnerStruct(baked_prop.property, n.baked_animation_state_machine, &machine_struct,
                           &machine_stride)) {
    return fail_bind("BakedStateMachines");
  }
  PropertyInfo machine_name_prop{};
  PropertyInfo initial_state_prop{};
  PropertyInfo states_prop{};
  PropertyInfo transitions_prop{};
  if (!ResolveField(machine_struct, n.machine_name, n.name_property, 0u, &machine_name_prop)) {
    return fail_bind("MachineName");
  }
  if (!ResolveField(machine_struct, n.initial_state, n.int_property, 0u, &initial_state_prop)) {
    return fail_bind("InitialState");
  }
  if (!ResolveField(machine_struct, n.states, n.array_property, 0u, &states_prop)) {
    return fail_bind("States");
  }
  if (!ResolveField(machine_struct, n.transitions, n.array_property, 0u, &transitions_prop)) {
    return fail_bind("Transitions");
  }
  int32_t onland_machine = -1;
  int32_t walk_machine = -1;
  int32_t base_machine = -1;
  for (int32_t i = 0; i < machines.count; ++i) {
    const uint8_t* const entry =
        machines.data + static_cast<std::size_t>(i) * static_cast<std::size_t>(machine_stride);
    const uint64_t machine_name =
        ReadAt<uint64_t>(entry, static_cast<std::size_t>(machine_name_prop.offset));
    if (machine_name == n.machine_on_land) {
      if (onland_machine >= 0) return fail_bind("OnLand");
      onland_machine = i;
    } else if (machine_name == n.machine_walk) {
      if (walk_machine >= 0) return fail_bind("WalkMachine");
      walk_machine = i;
    } else if (machine_name == n.machine_base_layer) {
      if (base_machine >= 0) return fail_bind("RecLocomoBaseLayerStates");
      base_machine = i;
    }
  }
  if (onland_machine < 0) return fail_bind("OnLand");
  if (walk_machine < 0) return fail_bind("WalkMachine");
  if (base_machine < 0) return fail_bind("RecLocomoBaseLayerStates");

  const uint8_t* state_struct = nullptr;
  int32_t state_stride = 0;
  if (!GetArrayInnerStruct(states_prop.property, n.baked_animation_state, &state_struct,
                           &state_stride)) {
    return fail_bind("BakedAnimationState");
  }
  PropertyInfo state_name_prop{};
  PropertyInfo state_players_prop{};
  if (!ResolveField(state_struct, n.state_name, n.name_property, 0u, &state_name_prop)) {
    return fail_bind("StateName");
  }
  if (!ResolveField(state_struct, n.player_node_indices, n.array_property, 0u,
                    &state_players_prop)) {
    return fail_bind("PlayerNodeIndices");
  }
  const uint8_t* transition_struct = nullptr;
  int32_t transition_stride = 0;
  if (!GetArrayInnerStruct(transitions_prop.property, n.animation_transition_between_states,
                           &transition_struct, &transition_stride)) {
    return fail_bind("AnimationTransitionBetweenStates");
  }
  PropertyInfo previous_state_prop{};
  PropertyInfo next_state_prop{};
  PropertyInfo crossfade_prop{};
  if (!ResolveField(transition_struct, n.previous_state, n.int_property, 0u,
                    &previous_state_prop)) {
    return fail_bind("PreviousState");
  }
  if (!ResolveField(transition_struct, n.next_state, n.int_property, 0u, &next_state_prop)) {
    return fail_bind("NextState");
  }
  if (!ResolveField(transition_struct, n.crossfade_duration, n.float_property, 0u,
                    &crossfade_prop)) {
    return fail_bind("CrossfadeDuration");
  }

  const uint8_t* const onland_entry =
      machines.data + static_cast<std::size_t>(onland_machine) * static_cast<std::size_t>(machine_stride);
  const uint8_t* const walk_entry =
      machines.data + static_cast<std::size_t>(walk_machine) * static_cast<std::size_t>(machine_stride);
  const uint8_t* const base_entry =
      machines.data + static_cast<std::size_t>(base_machine) * static_cast<std::size_t>(machine_stride);

  const auto read_states = [&](const uint8_t* machine_entry, int32_t expected_count,
                               const char* label,
                               std::array<uint64_t, MAX_STATES>& state_names_out,
                               std::array<const uint8_t*, MAX_STATES>& state_entries_out,
                               int32_t* count_out) -> const char* {
    ArrayView states{};
    if (!ReadArrayAt(machine_entry, states_prop.offset, MAX_STATES, &states)) return label;
    if (states.count <= 0 || (expected_count >= 0 && states.count != expected_count)) {
      return label;
    }
    for (int32_t i = 0; i < states.count; ++i) {
      const uint8_t* const state_entry =
          states.data + static_cast<std::size_t>(i) * static_cast<std::size_t>(state_stride);
      state_entries_out[static_cast<std::size_t>(i)] = state_entry;
      state_names_out[static_cast<std::size_t>(i)] =
          ReadAt<uint64_t>(state_entry, static_cast<std::size_t>(state_name_prop.offset));
    }
    *count_out = states.count;
    return nullptr;
  };
  const auto find_state = [&](const std::array<uint64_t, MAX_STATES>& state_names,
                              int32_t state_count, uint64_t wanted, int32_t* index_out) {
    int32_t found = -1;
    for (int32_t i = 0; i < state_count; ++i) {
      if (state_names[static_cast<std::size_t>(i)] != wanted) continue;
      if (found >= 0) return false;
      found = i;
    }
    if (found < 0) return false;
    *index_out = found;
    return true;
  };

  std::array<uint64_t, MAX_STATES> onland_names{};
  std::array<const uint8_t*, MAX_STATES> onland_entries{};
  int32_t onland_state_count = 0;
  if (const char* error = read_states(onland_entry, 6, "OnLand", onland_names, onland_entries,
                                      &onland_state_count)) {
    return fail_bind(error);
  }
  int32_t onland_run = -1;
  int32_t onland_runstop = -1;
  int32_t onland_runbegin = -1;
  int32_t onland_flip = -1;
  int32_t onland_entry_conduit = -1;
  int32_t onland_idle = -1;
  if (!find_state(onland_names, onland_state_count, n.state_run, &onland_run)) {
    return fail_bind("Run");
  }
  if (!find_state(onland_names, onland_state_count, n.state_runstop, &onland_runstop)) {
    return fail_bind("runstop");
  }
  if (!find_state(onland_names, onland_state_count, n.state_runbegin, &onland_runbegin)) {
    return fail_bind("runbegin");
  }
  if (!find_state(onland_names, onland_state_count, n.state_flip, &onland_flip)) {
    return fail_bind("Flip");
  }
  if (!find_state(onland_names, onland_state_count, n.state_entry_conduit,
                  &onland_entry_conduit)) {
    return fail_bind("EntryConduit");
  }
  if (!find_state(onland_names, onland_state_count, n.state_idle, &onland_idle)) {
    return fail_bind("Idle");
  }

  std::array<uint64_t, MAX_STATES> walk_names{};
  std::array<const uint8_t*, MAX_STATES> walk_entries{};
  int32_t walk_state_count = 0;
  if (const char* error = read_states(walk_entry, 4, "WalkMachine", walk_names, walk_entries,
                                      &walk_state_count)) {
    return fail_bind(error);
  }
  int32_t walk_idle = -1;
  int32_t walk_start = -1;
  int32_t walk_loop = -1;
  int32_t walk_end = -1;
  if (!find_state(walk_names, walk_state_count, n.state_idle, &walk_idle)) {
    return fail_bind("Idle");
  }
  if (!find_state(walk_names, walk_state_count, n.state_walk_start, &walk_start)) {
    return fail_bind("WalkStart");
  }
  if (!find_state(walk_names, walk_state_count, n.state_walk_loop, &walk_loop)) {
    return fail_bind("WalkLoop");
  }
  if (!find_state(walk_names, walk_state_count, n.state_walk_end, &walk_end)) {
    return fail_bind("WalkEnd");
  }

  std::array<uint64_t, MAX_STATES> base_names{};
  std::array<const uint8_t*, MAX_STATES> base_entries{};
  int32_t base_state_count = 0;
  if (const char* error = read_states(base_entry, -1, "RecLocomoBaseLayerStates", base_names,
                                      base_entries, &base_state_count)) {
    return fail_bind(error);
  }
  int32_t base_landing = -1;
  if (!find_state(base_names, base_state_count, n.state_landing, &base_landing)) {
    return fail_bind("Landing");
  }

  const uint8_t* const state_machine_struct = [&]() -> const uint8_t* {
    for (std::size_t i = 0; i < node_count; ++i) {
      if (nodes[i].struct_name == n.anim_node_state_machine) return nodes[i].struct_object;
    }
    return nullptr;
  }();
  if (state_machine_struct == nullptr) return fail_bind("AnimNode_StateMachine");
  PropertyInfo state_machine_index_prop{};
  if (!ResolveField(state_machine_struct, n.state_machine_index_in_class, n.int_property, 0u,
                    &state_machine_index_prop)
      || state_machine_index_prop.offset != 0x10) {
    return fail_bind("StateMachineIndexInClass");
  }
  const auto find_machine_node = [&](int32_t machine_index, int32_t state_count,
                                     const char* label, int32_t* node_offset_out,
                                     int32_t* l_index_out, bool* not_ready) -> const char* {
    *not_ready = false;
    int32_t found = -1;
    int32_t found_l = -1;
    for (std::size_t i = 0; i < node_count; ++i) {
      if (nodes[i].struct_name != n.anim_node_state_machine) continue;
      const uint8_t* const node_address = a + nodes[i].offset;
      const int32_t value = ReadAt<int32_t>(
          node_address, static_cast<std::size_t>(state_machine_index_prop.offset));
      if (value != machine_index) continue;
      if (found >= 0) return label;
      found = nodes[i].offset;
      found_l = static_cast<int32_t>(i);
    }
    if (found < 0) return label;
    const uint8_t* const node_address = a + found;
    const int32_t current_state = ReadAt<int32_t>(
        node_address, STATE_MACHINE_CURRENT_STATE_OFFSET);
    if (current_state == -1) {
      *not_ready = true;
      return nullptr;
    }
    const int32_t transition_count = ReadAt<int32_t>(
        node_address, STATE_MACHINE_TRANSITION_COUNT_OFFSET);
    if (current_state < 0 || current_state >= state_count || transition_count < 0
        || transition_count > 8) {
      return label;
    }
    if (transition_count > 0
        && ReadAt<const uint8_t*>(node_address, STATE_MACHINE_TRANSITIONS_OFFSET) == nullptr) {
      return label;
    }
    *node_offset_out = found;
    *l_index_out = found_l;
    return nullptr;
  };
  int32_t onland_node_offset = -1;
  int32_t onland_l_index = -1;
  bool onland_not_ready = false;
  if (const char* error =
          find_machine_node(onland_machine, onland_state_count, "AnimNode_StateMachine",
                            &onland_node_offset, &onland_l_index, &onland_not_ready)) {
    return fail_bind(error);
  }
  if (onland_not_ready) return BindResult::NOT_READY;
  int32_t walk_node_offset = -1;
  int32_t walk_l_index = -1;
  bool walk_not_ready = false;
  if (const char* error =
          find_machine_node(walk_machine, walk_state_count, "AnimNode_StateMachine",
                            &walk_node_offset, &walk_l_index, &walk_not_ready)) {
    return fail_bind(error);
  }
  if (walk_not_ready) return BindResult::NOT_READY;
  b.onland_node_offset = onland_node_offset;
  b.walk_node_offset = walk_node_offset;
  b.onland_state_count = onland_state_count;
  b.walk_state_count = walk_state_count;
  b.onland_run_state = onland_run;
  b.onland_runstop_state = onland_runstop;
  b.onland_runbegin_state = onland_runbegin;
  b.onland_flip_state = onland_flip;
  b.onland_idle_state = onland_idle;
  b.walk_idle_state = walk_idle;
  b.walk_start_state = walk_start;
  b.walk_loop_state = walk_loop;
  b.walk_end_state = walk_end;

  const uint8_t* const blend_list_struct = [&]() -> const uint8_t* {
    for (std::size_t i = 0; i < node_count; ++i) {
      if (nodes[i].struct_name == n.anim_node_blend_list_by_bool) return nodes[i].struct_object;
    }
    return nullptr;
  }();
  if (blend_list_struct == nullptr) return fail_bind("AnimNode_BlendListByBool");
  PropertyInfo blend_pose_prop{};
  PropertyInfo blend_time_prop{};
  if (!ResolveField(blend_list_struct, n.blend_pose, n.array_property, 0u, &blend_pose_prop)) {
    return fail_bind("BlendPose");
  }
  if (!ResolveField(blend_list_struct, n.blend_time, n.array_property, 0u, &blend_time_prop)) {
    return fail_bind("BlendTime");
  }
  int32_t blend_list_match_count = 0;
  int32_t blend_node_offset = -1;
  const uint8_t* blend_time_data = nullptr;
  for (std::size_t i = 0; i < node_count; ++i) {
    if (nodes[i].struct_name != n.anim_node_blend_list_by_bool) continue;
    const uint8_t* const node_address = a + nodes[i].offset;
    ArrayView links{};
    if (!ReadArrayAt(node_address, blend_pose_prop.offset, MAX_NODES, &links)) continue;
    if (links.count != 2 || links.data == nullptr) continue;
    const int32_t link0 = ReadAt<int32_t>(links.data, 0u);
    const int32_t link1 = ReadAt<int32_t>(links.data, 16u);
    const bool matches = (link0 == onland_l_index && link1 == walk_l_index)
                         || (link0 == walk_l_index && link1 == onland_l_index);
    if (!matches) continue;
    ArrayView times{};
    if (!ReadArrayAt(node_address, blend_time_prop.offset, 4, &times)) continue;
    if (times.count != 2 || times.data == nullptr) continue;
    ++blend_list_match_count;
    blend_node_offset = nodes[i].offset;
    blend_time_data = times.data;
  }
  if (blend_list_match_count != 1) return fail_bind("AnimNode_BlendListByBool");

  const uint8_t* sequence_struct = nullptr;
  const uint8_t* blend_space_struct = nullptr;
  for (std::size_t i = 0; i < node_count; ++i) {
    if (nodes[i].struct_name == n.anim_node_sequence_player && sequence_struct == nullptr) {
      sequence_struct = nodes[i].struct_object;
    }
    if (nodes[i].struct_name == n.anim_node_blend_space_player && blend_space_struct == nullptr) {
      blend_space_struct = nodes[i].struct_object;
    }
  }
  if (sequence_struct == nullptr) return fail_bind("AnimNode_SequencePlayer");
  if (blend_space_struct == nullptr) return fail_bind("AnimNode_BlendSpacePlayer");
  PropertyInfo sequence_prop{};
  PropertyInfo sequence_start_prop{};
  PropertyInfo sequence_group_prop{};
  PropertyInfo blend_space_start_prop{};
  PropertyInfo blend_space_group_prop{};
  if (!ResolveField(sequence_struct, n.sequence, n.object_property, 0u, &sequence_prop)) {
    return fail_bind("Sequence");
  }
  if (!ResolveField(sequence_struct, n.start_position, n.float_property, 0u,
                    &sequence_start_prop)) {
    return fail_bind("StartPosition");
  }
  if (!ResolveField(sequence_struct, n.group_name, n.name_property, 0u, &sequence_group_prop)) {
    return fail_bind("GroupName");
  }
  if (!ResolveField(blend_space_struct, n.start_position, n.float_property, 0u,
                    &blend_space_start_prop)) {
    return fail_bind("StartPosition");
  }
  if (!ResolveField(blend_space_struct, n.group_name, n.name_property, 0u,
                    &blend_space_group_prop)) {
    return fail_bind("GroupName");
  }
  b.sequence_property_offset = sequence_prop.offset;
  b.sequence_start_offset = sequence_start_prop.offset;
  b.blend_space_start_offset = blend_space_start_prop.offset;
  b.sequence_group_offset = sequence_group_prop.offset;
  b.blend_space_group_offset = blend_space_group_prop.offset;

  struct NodeMatch {
    int32_t offset = -1;
    const uint8_t* struct_object = nullptr;
    uint64_t struct_name = 0u;
  };
  std::array<NodeMatch, MAX_NODES> matches{};
  int32_t match_count = 0;
  const auto collect_state_players = [&](const uint8_t* state_entry) {
    match_count = 0;
    ArrayView indices{};
    if (!ReadArrayAt(state_entry, state_players_prop.offset, MAX_NODES, &indices)) return false;
    for (int32_t i = 0; i < indices.count; ++i) {
      const int32_t value = ReadAt<int32_t>(indices.data, static_cast<std::size_t>(i) * 4u);
      if (value < 0 || value >= static_cast<int32_t>(node_count)) return false;
      const std::size_t index = node_count - 1u - static_cast<std::size_t>(value);
      if (match_count >= MAX_NODES) return false;
      matches[static_cast<std::size_t>(match_count++)] = {
          .offset = nodes[index].offset,
          .struct_object = nodes[index].struct_object,
          .struct_name = nodes[index].struct_name};
    }
    return true;
  };
  const auto node_pointer = [&](const NodeMatch& match, int32_t field_offset) {
    return ReadAt<const uint8_t*>(a + match.offset, static_cast<std::size_t>(field_offset));
  };

  if (!collect_state_players(onland_entries[static_cast<std::size_t>(onland_run)])) {
    return fail_bind("PlayerNodeIndices");
  }
  const NodeMatch* rotation_offset_match = nullptr;
  int32_t rotation_offset_count = 0;
  for (int32_t i = 0; i < match_count; ++i) {
    if (matches[i].struct_name != n.anim_node_rotation_offset_blend_space) continue;
    rotation_offset_match = &matches[i];
    ++rotation_offset_count;
  }
  if (rotation_offset_count != 1) return fail_bind("AnimNode_RotationOffsetBlendSpace");
  PropertyInfo base_pose_prop{};
  if (!ResolveField(rotation_offset_match->struct_object, n.base_pose, n.struct_property, 0u,
                    &base_pose_prop)) {
    return fail_bind("BasePose");
  }
  const int32_t base_pose_link = ReadAt<int32_t>(
      a + rotation_offset_match->offset, static_cast<std::size_t>(base_pose_prop.offset));
  if (base_pose_link < 0 || base_pose_link >= static_cast<int32_t>(node_count)) {
    return fail_bind("BasePose");
  }
  const NodeEntry& run_node = nodes[static_cast<std::size_t>(base_pose_link)];
  if (run_node.struct_name != n.anim_node_blend_space_player) return fail_bind("BasePose");
  bool run_node_in_state = false;
  for (int32_t i = 0; i < match_count; ++i) {
    if (matches[i].offset == run_node.offset) {
      run_node_in_state = true;
      break;
    }
  }
  if (!run_node_in_state) return fail_bind("BasePose");
  b.run_player_offset = run_node.offset;

  if (!collect_state_players(onland_entries[static_cast<std::size_t>(onland_runbegin)])) {
    return fail_bind("PlayerNodeIndices");
  }
  int32_t runbegin_player_offset = -1;
  int32_t runbegin_blend_count = 0;
  for (int32_t i = 0; i < match_count; ++i) {
    if (matches[i].struct_name != n.anim_node_blend_space_player) continue;
    ++runbegin_blend_count;
    runbegin_player_offset = matches[i].offset;
  }
  if (runbegin_blend_count != 1) return fail_bind("MoveStartBS");
  b.runbegin_player_offset = runbegin_player_offset;

  if (!collect_state_players(onland_entries[static_cast<std::size_t>(onland_runstop)])) {
    return fail_bind("PlayerNodeIndices");
  }
  int32_t runstop_player_offset = -1;
  int32_t runstop_matches = 0;
  for (int32_t i = 0; i < match_count; ++i) {
    if (matches[i].struct_name != n.anim_node_sequence_player) continue;
    ++runstop_matches;
    runstop_player_offset = matches[i].offset;
  }
  if (runstop_matches != 1) return fail_bind("runstop");
  b.runstop_player_offset = runstop_player_offset;

  if (!collect_state_players(onland_entries[static_cast<std::size_t>(onland_flip)])) {
    return fail_bind("PlayerNodeIndices");
  }
  int32_t flip_player_offset = -1;
  int32_t flip_matches = 0;
  for (int32_t i = 0; i < match_count; ++i) {
    if (matches[i].struct_name != n.anim_node_sequence_player) continue;
    ++flip_matches;
    flip_player_offset = matches[i].offset;
  }
  if (flip_matches != 1) return fail_bind("Flip");
  b.flip_player_offset = flip_player_offset;

  const auto find_transform_player = [&](const uint8_t* state_entry, const char* label,
                                         int32_t* offset_out) -> const char* {
    if (!collect_state_players(state_entry)) return "PlayerNodeIndices";
    int32_t found = -1;
    int32_t count = 0;
    for (int32_t i = 0; i < match_count; ++i) {
      if (matches[i].struct_name != n.anim_node_sequence_player) continue;
      ++count;
      found = matches[i].offset;
    }
    if (count != 1) return label;
    *offset_out = found;
    return nullptr;
  };
  if (const char* error = find_transform_player(
          walk_entries[static_cast<std::size_t>(walk_start)], "WalkStart", &b.walk_start_offset)) {
    return fail_bind(error);
  }
  if (const char* error = find_transform_player(
          walk_entries[static_cast<std::size_t>(walk_loop)], "WalkLoop", &b.walk_loop_offset)) {
    return fail_bind(error);
  }
  if (const char* error = find_transform_player(
          walk_entries[static_cast<std::size_t>(walk_end)], "WalkEnd", &b.walk_end_offset)) {
    return fail_bind(error);
  }

  if (!collect_state_players(base_entries[static_cast<std::size_t>(base_landing)])) {
    return fail_bind("Landing");
  }
  int32_t landing_candidates = 0;
  int32_t landing_matches = 0;
  int32_t landing_offset = -1;
  for (int32_t i = 0; i < match_count; ++i) {
    if (matches[i].struct_name != n.anim_node_sequence_player) continue;
    if (landing_candidates >= MAX_LANDING_CANDIDATES) return fail_bind("Landing");
    b.landing_candidates[static_cast<std::size_t>(landing_candidates++)] = matches[i].offset;
    if (node_pointer(matches[i], sequence_prop.offset) == run_jump_land_ptr) {
      ++landing_matches;
      landing_offset = matches[i].offset;
    }
  }
  if (landing_candidates == 0 || (landing_matches > 1 && !b.profile->run_only)) {
    return fail_bind("Landing");
  }
  b.landing_candidate_count = landing_candidates;
  b.landing_player_offset = landing_matches == 1 ? landing_offset : -1;

  ArrayView transitions{};
  if (!ReadArrayAt(onland_entry, transitions_prop.offset, MAX_TRANSITIONS, &transitions)) {
    return fail_bind("Transitions");
  }
  std::array<int32_t, 6> transition_counts = {};
  std::array<uint8_t*, 6> transition_addresses = {};
  for (int32_t i = 0; i < transitions.count; ++i) {
    const uint8_t* const transition =
        transitions.data + static_cast<std::size_t>(i) * static_cast<std::size_t>(transition_stride);
    const int32_t previous =
        ReadAt<int32_t>(transition, static_cast<std::size_t>(previous_state_prop.offset));
    const int32_t next =
        ReadAt<int32_t>(transition, static_cast<std::size_t>(next_state_prop.offset));
    if (previous < 0 || previous >= onland_state_count || next < 0 || next >= onland_state_count) {
      return fail_bind("Transitions");
    }
    int32_t role = -1;
    if (previous == onland_runbegin && next == onland_run) {
      if (!(ReadAt<float>(transition, static_cast<std::size_t>(crossfade_prop.offset)) > 0.f)) {
        continue;
      }
      role = 0;
    } else if (previous == onland_run && next == onland_runstop) {
      role = 1;
    } else if (previous == onland_runstop && next == onland_runbegin) {
      role = 2;
    } else if (previous == onland_runbegin && next == onland_runstop) {
      role = 3;
    } else if (previous == onland_run && next == onland_flip) {
      role = 4;
    } else if (previous == onland_flip && next == onland_run) {
      role = 5;
    }
    if (role < 0) continue;
    ++transition_counts[static_cast<std::size_t>(role)];
    transition_addresses[static_cast<std::size_t>(role)] =
        const_cast<uint8_t*>(transition) + crossfade_prop.offset;
  }
  const std::array<const char*, 6> transition_labels = {
      "runbegin->Run", "Run->runstop", "runstop->runbegin",
      "runbegin->runstop", "Run->Flip", "Flip->Run"};
  const std::array<float, 6> transition_desired = {0.4f, 0.15f, 0.12f, 0.10f, 0.12f, 0.20f};
  for (std::size_t i = 0; i < 6u; ++i) {
    if (transition_counts[i] != 1) return fail_bind(transition_labels[i]);
    const float duration = ReadAt<float>(transition_addresses[i], 0u);
    if (i == 0u) {
      if (!(duration > 0.f) || std::fabs(duration - 0.1f) > 1e-6f) {
        return fail_bind(transition_labels[i]);
      }
    } else if (duration != 0.f) {
      return fail_bind(transition_labels[i]);
    }
  }

  const uint8_t* move_loop_class = nullptr;
  if (!GetObjectClassAlive(move_loop_ptr, &move_loop_class)) return fail_bind("MoveLoopBS");
  PropertyInfo sample_data_prop{};
  if (!ResolveField(move_loop_class, n.sample_data, n.array_property, 0u, &sample_data_prop)) {
    return fail_bind("SampleData");
  }
  ArrayView samples{};
  if (!ReadArrayAt(move_loop_ptr, sample_data_prop.offset, MAX_BLEND_SAMPLES, &samples)) {
    return fail_bind("SampleData");
  }
  const uint8_t* sample_struct = nullptr;
  int32_t sample_stride = 0;
  if (!GetArrayInnerStruct(sample_data_prop.property, n.blend_sample, &sample_struct,
                           &sample_stride)) {
    return fail_bind("BlendSample");
  }
  PropertyInfo sample_anim_prop{};
  PropertyInfo sample_value_prop{};
  PropertyInfo sample_rate_prop{};
  if (!ResolveField(sample_struct, n.animation, n.object_property, 0u, &sample_anim_prop)) {
    return fail_bind("Animation");
  }
  if (!ResolveField(sample_struct, n.sample_value, n.struct_property, 0u, &sample_value_prop)) {
    return fail_bind("SampleValue");
  }
  if (!ResolveField(sample_struct, n.rate_scale, n.float_property, 0u, &sample_rate_prop)) {
    return fail_bind("RateScale");
  }
  PropertyInfo sample_x_prop{};
  PropertyInfo sample_y_prop{};
  if (sample_value_prop.struct_object == nullptr
      || !ResolveField(sample_value_prop.struct_object, n.x, n.float_property, 0u,
                       &sample_x_prop)
      || !ResolveField(sample_value_prop.struct_object, n.y, n.float_property, 0u,
                       &sample_y_prop)) {
    return fail_bind("SampleValue");
  }
  const auto animation_length = [&](const uint8_t* animation_ptr, float* length_out) {
    const uint8_t* animation_class = nullptr;
    if (!GetObjectClassAlive(animation_ptr, &animation_class)) return false;
    PropertyInfo length_prop{};
    if (!ResolveField(animation_class, n.sequence_length, n.float_property, 0u, &length_prop)) {
      return false;
    }
    *length_out = ReadAt<float>(animation_ptr, static_cast<std::size_t>(length_prop.offset));
    return true;
  };
  int32_t walk_sample_count = 0;
  int32_t run_sample_count = 0;
  uint8_t* walk_rate_address = nullptr;
  std::array<uint8_t*, 5> run_rate_addresses = {};
  std::array<arm_blend::SampleRole, arm_blend::MAX_ROLE_SAMPLES> arm_roles{};
  for (int32_t i = 0; i < samples.count; ++i) {
    const uint8_t* const sample =
        samples.data + static_cast<std::size_t>(i) * static_cast<std::size_t>(sample_stride);
    const float rate = ReadAt<float>(sample, static_cast<std::size_t>(sample_rate_prop.offset));
    if (rate != 1.0f) return fail_bind("RateScale");
    const float y = ReadAt<float>(
        sample, static_cast<std::size_t>(sample_value_prop.offset + sample_y_prop.offset));
    if (i < static_cast<int32_t>(arm_roles.size())) {
      arm_roles[static_cast<std::size_t>(i)] =
          (y == 1.25f ? arm_blend::SampleRole::WALK
                      : (y == 2.5f ? arm_blend::SampleRole::RUN
                                   : arm_blend::SampleRole::OTHER));
    }
    const uint8_t* const animation_ptr =
        ReadAt<const uint8_t*>(sample, static_cast<std::size_t>(sample_anim_prop.offset));
    if (animation_ptr == nullptr) return fail_bind("Animation");
    ObjectRef animation_ref{};
    if (!IdentifyObject(animation_ptr, &animation_ref)) return fail_bind("Animation");
    float length = 0.f;
    if (!animation_length(animation_ptr, &length)) return fail_bind("SequenceLength");
    if (y == 1.25f) {
      ++walk_sample_count;
      if (animation_ptr != walk_loop_ptr || std::fabs(length - WALK_LOOP_LENGTH) > 0.001f) {
        return fail_bind("WalkLoopAnim");
      }
      walk_rate_address =
          const_cast<uint8_t*>(sample) + static_cast<std::size_t>(sample_rate_prop.offset);
    } else if (y == 2.5f) {
      if (run_sample_count >= 5) return fail_bind("MoveLoopBS");
      if (std::fabs(length - RUN_LOOP_LENGTH) > 0.001f) return fail_bind("MoveLoopBS");
      run_rate_addresses[static_cast<std::size_t>(run_sample_count++)] =
          const_cast<uint8_t*>(sample) + static_cast<std::size_t>(sample_rate_prop.offset);
    }
  }
  if (walk_sample_count != (b.profile->run_only ? 0 : 1) || run_sample_count != 5) {
    return fail_bind("MoveLoopBS");
  }

  const uint8_t* walk_loop_class = nullptr;
  if (!GetObjectClassAlive(walk_loop_ptr, &walk_loop_class)) return fail_bind("WalkLoopAnim");
  {
    float length = 0.f;
    if (!animation_length(walk_loop_ptr, &length)
        || std::fabs(length - WALK_LOOP_LENGTH) > 0.001f) {
      return fail_bind("WalkLoopAnim");
    }
  }
  const std::array<float, 4> marker_new = {0.098f, 0.392f, 0.680f, 0.975f};
  std::array<uint8_t*, 4> marker_addresses = {};
  std::array<std::array<uint8_t, MAX_PATCH_BYTES>, 4> marker_expected{};
  if (!b.profile->run_only) {
    PropertyInfo markers_prop{};
    if (!ResolveField(walk_loop_class, n.authored_sync_markers, n.array_property, 0u,
                      &markers_prop)) {
      return fail_bind("AuthoredSyncMarkers");
    }
    ArrayView markers{};
    if (!ReadArrayAt(walk_loop_ptr, markers_prop.offset, 16, &markers) || markers.count != 4) {
      return fail_bind("AuthoredSyncMarkers");
    }
    const uint8_t* marker_struct = nullptr;
    int32_t marker_stride = 0;
    if (!GetArrayInnerStruct(markers_prop.property, n.anim_sync_marker, &marker_struct,
                             &marker_stride)) {
      return fail_bind("AuthoredSyncMarkers");
    }
    PropertyInfo marker_name_prop{};
    PropertyInfo marker_time_prop{};
    if (!ResolveField(marker_struct, n.marker_name, n.name_property, 0u, &marker_name_prop)) {
      return fail_bind("AuthoredSyncMarkers");
    }
    if (!ResolveField(marker_struct, n.time, n.float_property, 0u, &marker_time_prop)) {
      return fail_bind("AuthoredSyncMarkers");
    }
    const std::array<uint64_t, 4> marker_names = {
        n.marker_r, n.marker_lf, n.marker_l, n.marker_rf};
    const std::array<float, 4>& marker_old = b.profile->marker_old;
    for (std::size_t i = 0; i < 4u; ++i) {
      const uint8_t* const marker =
          markers.data + i * static_cast<std::size_t>(marker_stride);
      if (ReadAt<uint64_t>(marker, static_cast<std::size_t>(marker_name_prop.offset))
          != marker_names[i]) {
        return fail_bind("AuthoredSyncMarkers");
      }
      const float value =
          ReadAt<float>(marker, static_cast<std::size_t>(marker_time_prop.offset));
      if (std::fabs(value - marker_old[i]) > 0.001f
          && std::fabs(value - marker_new[i]) > 1e-6f) {
        return fail_bind("AuthoredSyncMarkers");
      }
      marker_addresses[i] =
          const_cast<uint8_t*>(marker) + static_cast<std::size_t>(marker_time_prop.offset);
      marker_expected[i] = std::fabs(value - marker_old[i]) <= 0.001f
                               ? BytesOf(marker_addresses[i], 4)
                               : FloatBytes(marker_old[i]);
    }
  }

  const auto lookup_script = [&](const uint8_t* class_object, uint64_t name, const char* label,
                                 ObjectRef* function_ref_out, ArrayView* script_out) -> const char* {
    const uint8_t* const function_ptr = FindFunctionChild(class_object, name);
    if (function_ptr == nullptr || !IdentifyObject(function_ptr, function_ref_out)) return label;
    if (!ReadArrayAt(function_ptr, UFUNCTION_SCRIPT_OFFSET, 1 << 20, script_out)) return label;
    return nullptr;
  };
  ObjectRef function_ref{};
  ArrayView script{};
  if (const char* error =
          lookup_script(a_cls, n.execute_ubergraph, "ExecuteUbergraph_ABP_RecLocomo",
                        &function_ref, &script)) {
    return fail_bind(error);
  }
  if (script.count < 14) return fail_bind("ExecuteUbergraph_ABP_RecLocomo");
  const uint64_t actual_speed_property = reinterpret_cast<uint64_t>(actual_speed_prop.property);
  int32_t script_match_count = 0;
  int32_t script_match = -1;
  for (int32_t i = 0; i + 14 <= script.count; ++i) {
    const uint8_t* const instruction = script.data + i;
    if (instruction[0] != 0x01 || instruction[9] != 0x1Eu) continue;
    uint64_t property_value = 0u;
    std::memcpy(&property_value, instruction + 1, sizeof(property_value));
    if (property_value != actual_speed_property) continue;
    uint32_t constant_bits = 0u;
    std::memcpy(&constant_bits, instruction + 10, sizeof(constant_bits));
    if (constant_bits != 0x42480000u) continue;
    ++script_match_count;
    script_match = i;
  }
  if (script_match_count != 1) return fail_bind("ExecuteUbergraph_ABP_RecLocomo");
  uint8_t* const speed_address = const_cast<uint8_t*>(script.data) + script_match + 10;

  ObjectRef turn_ref{};
  ArrayView turn_script{};
  if (const char* error =
          lookup_script(owner_component_cls, n.correct_mesh_rotation, "CorrectMeshRotation",
                        &turn_ref, &turn_script)) {
    return fail_bind(error);
  }
  int32_t turn_match_count = 0;
  int32_t turn_match = -1;
  for (int32_t i = 0; i + 10 <= turn_script.count; ++i) {
    const uint8_t* const instruction = turn_script.data + i;
    if (instruction[0] != 0x1Eu || instruction[5] != 0x1Eu) continue;
    uint32_t sprint_speed_bits = 0u;
    uint32_t turn_speed_bits = 0u;
    std::memcpy(&sprint_speed_bits, instruction + 1, sizeof(sprint_speed_bits));
    std::memcpy(&turn_speed_bits, instruction + 6, sizeof(turn_speed_bits));
    if (sprint_speed_bits != 0x40800000u || turn_speed_bits != 0x40C00000u) continue;
    ++turn_match_count;
    turn_match = i;
  }
  if (turn_match_count != 1) return fail_bind("CorrectMeshRotation");
  uint8_t* const turn_speed_address = const_cast<uint8_t*>(turn_script.data) + turn_match + 6;

  ObjectRef delta_angles_ref{};
  ArrayView delta_angles_script{};
  if (const char* error =
          lookup_script(owner_component_cls, n.get_delta_angles, "GetDeltaAngles",
                        &delta_angles_ref, &delta_angles_script)) {
    return fail_bind(error);
  }
  const uint64_t control_input_dir_property =
      reinterpret_cast<uint64_t>(control_input_dir_prop.property);
  const std::array<uint8_t, MAX_PATCH_BYTES> zero_dir{};
  int32_t release_match_count = 0;
  int32_t release_match = -1;
  for (int32_t i = 0; i + 22 <= delta_angles_script.count; ++i) {
    const uint8_t* const instruction = delta_angles_script.data + i;
    if (instruction[0] != 0x01 || instruction[9] != 0x23) continue;
    uint64_t property_value = 0u;
    std::memcpy(&property_value, instruction + 1, sizeof(property_value));
    if (property_value != control_input_dir_property) continue;
    if (std::memcmp(instruction + 10, zero_dir.data(), 12) != 0) continue;
    ++release_match_count;
    release_match = i;
  }
  if (release_match_count != 1) return fail_bind("GetDeltaAngles");
  uint8_t* const release_dir_address =
      const_cast<uint8_t*>(delta_angles_script.data) + release_match + 10;

  uint8_t* const run_start_address =
      const_cast<uint8_t*>(a) + b.run_player_offset + blend_space_start_prop.offset;
  if (ReadAt<float>(run_start_address, 0u) != 0.f) return fail_bind("StartPosition");
  uint8_t* const walk_loop_start_address =
      const_cast<uint8_t*>(a) + b.walk_loop_offset + sequence_start_prop.offset;
  if (ReadAt<float>(walk_loop_start_address, 0u) != 0.f) return fail_bind("StartPosition");
  uint8_t* const walk_end_start_address =
      const_cast<uint8_t*>(a) + b.walk_end_offset + sequence_start_prop.offset;
  if (ReadAt<float>(walk_end_start_address, 0u) != 0.f) return fail_bind("StartPosition");

  if (ReadAt<int32_t>(onland_entry, static_cast<std::size_t>(initial_state_prop.offset))
      != onland_entry_conduit) {
    return fail_bind("InitialState");
  }
  if (ReadAt<int32_t>(walk_entry, static_cast<std::size_t>(initial_state_prop.offset))
      != walk_idle) {
    return fail_bind("InitialState");
  }

  std::size_t patch_index = 0;

  const std::array<uint8_t*, 3> group_name_addresses = {
      const_cast<uint8_t*>(a) + b.runbegin_player_offset + blend_space_group_prop.offset,
      const_cast<uint8_t*>(a) + b.runstop_player_offset + sequence_group_prop.offset,
      const_cast<uint8_t*>(a) + b.flip_player_offset + sequence_group_prop.offset};
  const std::array<uint8_t, MAX_PATCH_BYTES> zero_bytes = {};
  for (uint8_t* const group_address : group_name_addresses) {
    const std::array<uint8_t, MAX_PATCH_BYTES> original = BytesOf(group_address, 8);
    if (!ApplyPatch(state.patches, b.locomo, group_address, 8, original, zero_bytes)) {
      return fail_bind("GroupName");
    }
  }
  if (!ApplyPatch(state.patches, b.locomo, run_start_address, 4, FloatBytes(0.f),
                  FloatBytes(RUN_START_POSITION), &patch_index)) {
    return fail_bind("StartPosition");
  }
  b.p_run_start_pos = patch_index;
  for (std::size_t i = 0; i < 6u; ++i) {
    const std::array<uint8_t, MAX_PATCH_BYTES> original = BytesOf(transition_addresses[i], 4);
    if (!ApplyPatch(state.patches, b.locomo_class, transition_addresses[i], 4, original,
                    FloatBytes(transition_desired[i]))) {
      return fail_bind(transition_labels[i]);
    }
  }
  if (!ApplyPatch(state.patches, function_ref, speed_address, 4, FloatBytes(50.f),
                  FloatBytes(400.f))) {
    return fail_bind("ExecuteUbergraph_ABP_RecLocomo");
  }
  if (!ApplyPatch(state.patches, turn_ref, turn_speed_address, 4, FloatBytes(GAME_TURN_SPEED),
                  FloatBytes(GAME_TURN_SPEED), &patch_index)) {
    return fail_bind("CorrectMeshRotation");
  }
  b.p_turn_speed = patch_index;
  if (!ApplyPatch(state.patches, delta_angles_ref, release_dir_address, 12, zero_bytes,
                  zero_bytes, &patch_index)) {
    return fail_bind("GetDeltaAngles");
  }
  b.p_release_dir = patch_index;
  if (!b.profile->run_only) {
    for (std::size_t i = 0; i < 4u; ++i) {
      if (!ApplyPatch(state.patches, b.walk_loop_anim, marker_addresses[i], 4,
                      marker_expected[i], FloatBytes(marker_new[i]))) {
        return fail_bind("AuthoredSyncMarkers");
      }
    }
  }

  uint8_t* const init_walk_address =
      const_cast<uint8_t*>(walk_entry) + static_cast<std::size_t>(initial_state_prop.offset);
  uint8_t* const init_onland_address =
      const_cast<uint8_t*>(onland_entry) + static_cast<std::size_t>(initial_state_prop.offset);
  if (!ApplyPatch(state.patches, b.locomo_class, init_walk_address, 4, IntBytes(walk_idle),
                  IntBytes(walk_idle), &patch_index)) {
    return fail_bind("InitialState");
  }
  b.p_init_walk = patch_index;
  if (!ApplyPatch(state.patches, b.locomo_class, init_onland_address, 4,
                  IntBytes(onland_entry_conduit), IntBytes(onland_entry_conduit), &patch_index)) {
    return fail_bind("InitialState");
  }
  b.p_init_onland = patch_index;
  if (!ApplyPatch(state.patches, b.locomo, walk_loop_start_address, 4, FloatBytes(0.f),
                  FloatBytes(0.f), &patch_index)) {
    return fail_bind("StartPosition");
  }
  b.p_walk_loop_pos = patch_index;
  if (!ApplyPatch(state.patches, b.locomo, walk_end_start_address, 4, FloatBytes(0.f),
                  FloatBytes(0.f), &patch_index)) {
    return fail_bind("StartPosition");
  }
  b.p_walk_end_pos = patch_index;
  uint8_t* const walk_end_anim_address =
      const_cast<uint8_t*>(a) + static_cast<std::size_t>(walk_end_anim_prop.offset);
  const std::array<uint8_t, MAX_PATCH_BYTES> walk_end_anim_original =
      BytesOf(walk_end_anim_address, 8);
  if (!ApplyPatch(state.patches, b.locomo, walk_end_anim_address, 8, walk_end_anim_original,
                  walk_end_anim_original, &patch_index)) {
    return fail_bind("WalkEndAnim");
  }
  b.p_walk_end_anim = patch_index;
  for (std::size_t i = 0; i < 2u; ++i) {
    uint8_t* const address = const_cast<uint8_t*>(blend_time_data) + 4u * i;
    const std::array<uint8_t, MAX_PATCH_BYTES> original = BytesOf(address, 4);
    if (!ApplyPatch(state.patches, b.locomo, address, 4, original, original, &patch_index)) {
      return fail_bind("BlendTime");
    }
    b.p_blend_time[i] = patch_index;
  }
  uint8_t* const level_address =
      const_cast<uint8_t*>(owner_component_ptr) + b.level_offset;
  if (!ApplyPatch(state.patches, b.owner_component, level_address, 4, FloatBytes(2.5f),
                  FloatBytes(2.5f), &patch_index)) {
    return fail_bind("MaxWalkSpeedLevelWhileWalking");
  }
  b.p_level = patch_index;
  uint8_t* const interp_address =
      const_cast<uint8_t*>(owner_component_ptr) + b.interp_offset;
  if (!ApplyPatch(state.patches, b.owner_component, interp_address, 4, FloatBytes(4.f),
                  FloatBytes(4.f), &patch_index)) {
    return fail_bind("WalkSpeedLevelInterpSpeedWalking");
  }
  b.p_interp = patch_index;
  if (!b.profile->run_only) {
    if (!ApplyPatch(state.patches, b.move_loop_bs, walk_rate_address, 4, FloatBytes(1.f),
                    FloatBytes(1.f), &patch_index)) {
      return fail_bind("RateScale");
    }
    b.p_walk_rate = patch_index;
  }
  for (std::size_t i = 0; i < 5u; ++i) {
    if (!ApplyPatch(state.patches, b.move_loop_bs, run_rate_addresses[i], 4, FloatBytes(1.f),
                    FloatBytes(1.f), &patch_index)) {
      return fail_bind("RateScale");
    }
    b.p_run_rates[i] = patch_index;
  }
  uint8_t* const bwalk_address =
      const_cast<uint8_t*>(m) + static_cast<std::size_t>(b.bwalk_offset);
  const std::array<uint8_t, MAX_PATCH_BYTES> bwalk_original = BytesOf(bwalk_address, 1);
  if (!ApplyPatch(state.patches, b.anim_instance, bwalk_address, 1, bwalk_original, bwalk_original,
                  &patch_index)) {
    return fail_bind("bWalkOnly");
  }
  b.p_walk_only = patch_index;

  const bool fall_at_bind =
      ReadAt<uint8_t>(cm_ptr, static_cast<std::size_t>(b.movement_mode_offset)) == 3;
  if (!fall_at_bind) {
    const float max_walk = ReadAt<float>(cm_ptr, static_cast<std::size_t>(b.max_walk_speed_offset));
    uint8_t* const max_walk_address =
        const_cast<uint8_t*>(cm_ptr) + static_cast<std::size_t>(b.max_walk_speed_offset);
    if (!ApplyPatch(state.patches, b.character_movement, max_walk_address, 4, FloatBytes(max_walk),
                    FloatBytes(max_walk), &patch_index)) {
      return fail_bind("MaxWalkSpeed");
    }
    b.p_max_walk_speed = patch_index;
    b.original_max_walk_captured = true;
    b.original_max_walk_speed = max_walk;
    b.last_max_walk_written = max_walk;
  }
  uint8_t* const root_motion_address =
      const_cast<uint8_t*>(pawn) + static_cast<std::size_t>(b.root_motion_offset);
  if (!ApplyPatch(state.patches, b.pawn, root_motion_address, 4, FloatBytes(1.f),
                  FloatBytes(1.f), &patch_index)) {
    return fail_bind("AnimRootMotionTranslationScale");
  }
  b.p_root_motion = patch_index;
  b.last_root_motion_written = 1.f;

  const uint8_t* move_start_class = nullptr;
  if (!GetObjectClassAlive(move_start_ptr, &move_start_class)) return fail_bind("MoveStartBS");
  PropertyInfo target_weight_prop{};
  if (!ResolveField(move_start_class, n.target_weight_interpolation_speed_per_sec,
                    n.float_property, 0u, &target_weight_prop)) {
    return fail_bind("TargetWeightInterpolationSpeedPerSec");
  }
  uint8_t* const target_weight_address =
      const_cast<uint8_t*>(move_start_ptr) + static_cast<std::size_t>(target_weight_prop.offset);
  const std::array<uint8_t, MAX_PATCH_BYTES> target_weight_original = BytesOf(target_weight_address, 4);
  if (!ApplyPatch(state.patches, b.move_start_bs, target_weight_address, 4, target_weight_original,
                  target_weight_original, &patch_index)) {
    return fail_bind("TargetWeightInterpolationSpeedPerSec");
  }
  b.p_target_weight = patch_index;

  b.flip_anima_offset = flip_anima_prop.offset;
  b.run_stop_anima_offset = run_stop_anima_prop.offset;
  b.run_fwd_stop_left_offset = run_fwd_stop_left_prop.offset;
  b.run_fwd_stop_left2_offset = run_fwd_stop_left2_prop.offset;
  b.run_fwd_stop_right_offset = run_fwd_stop_right_prop.offset;
  b.run_fwd_stop_right2_offset = run_fwd_stop_right2_prop.offset;
  b.flip_turn_offset = flip_turn_prop.offset + flip_turn_prop.byte_offset;
  b.flip_turn_mask = flip_turn_prop.byte_mask;
  b.can_blend_offset = can_blend_prop.offset + can_blend_prop.byte_offset;
  b.can_blend_mask = can_blend_prop.byte_mask;

  b.actual_horizontal_speed_offset = actual_horizontal_speed_prop.offset;
  b.movement_input_strength_offset = movement_input_strength_prop.offset;
  b.has_movement_input_offset =
      has_movement_input_prop.offset + has_movement_input_prop.byte_offset;
  b.has_movement_input_mask = has_movement_input_prop.byte_mask;
  b.desired_walk_speed_level_offset = desired_walk_speed_level_prop.offset;
  b.delta_angle_offset = delta_angle_prop.offset;
  b.control_held = false;
  b.walk = false;
  b.moving = false;
  b.last_action_time = 0.0;
  b.has_rest = false;
  b.rested = false;
  b.has_stuck = false;
  b.uturn_phase = 0;
  b.hold_flip = nullptr;
  b.has_rel = false;
  b.owed = false;
  b.tseen = false;
  b.target_weight_held = false;
  b.has_rate_c = false;
  b.has_last_level = false;
  b.has_last_interp = false;
  b.air_active = false;
  b.last_air_time = 0.0;
  b.landing_k = 0.f;
  b.landing_advance_time = 0.0;
  b.landing_last_time = 0.f;
  b.last_root_motion_written = 1.f;
  if (b.profile->arm_calm > 0.f) {
    const int32_t run_node_size =
        run_node.struct_object != nullptr
            ? ReadAt<int32_t>(run_node.struct_object, USTRUCT_SIZE_OFFSET)
            : 0;
    const uint8_t* const run_node_begin = a + static_cast<std::size_t>(b.run_player_offset);
    arm_blend::SetTarget(
        move_loop_ptr, move_loop_class, run_node_begin,
        run_node_begin + std::max(run_node_size, 0), arm_roles, samples.count,
        b.profile->arm_calm);
  } else {
    arm_blend::ClearTarget();
  }
  *out_binding = b;
  return BindResult::BOUND;
}

inline void ResetPatchToOriginal(PatchTable<MAX_PATCHES>& table, std::size_t index) {
  if (index >= table.count) return;
  UpdatePatch(table, index, table.entries[index].original);
}

inline void ResetRuntimeState(Binding& b) {
  b.control_held = false;
  b.walk = false;
  b.moving = false;
  b.moving_time = 0.0;
  b.last_action_time = 0.0;
  b.has_rest = false;
  b.rest_time = 0.0;
  b.rested = false;
  b.run_start = false;
  b.has_stuck = false;
  b.stuck_time = 0.0;
  b.uturn_phase = 0;
  b.uturn_time = 0.0;
  b.hold_flip = nullptr;
  b.turn_start_position = TURN_START_POSITION;
  b.has_rel = false;
  b.rel_time = 0.0;
  b.run_stop = false;
  b.owed = false;
  b.tseen = false;
  b.target_weight_held = false;
  b.target_weight_hold_time = 0.0;
  b.has_rate_c = false;
  b.last_rate_c = 0.f;
  b.has_last_level = false;
  b.last_level = 0.f;
  b.has_last_interp = false;
  b.last_interp = 0.f;
  b.last_max_walk_written = b.original_max_walk_captured ? b.original_max_walk_speed : 0.f;
  b.air_active = false;
  b.last_air_time = 0.0;
  b.landing_k = 0.f;
  b.landing_advance_time = 0.0;
  b.landing_last_time = 0.f;
  b.prev_onland_state = -1;
  b.prev_walk_state = -1;
  b.stop_scale = 1.f;
  b.walk_stop_scale = 1.f;
  b.walk_stop_run_clip = false;
  b.walk_stop_right = false;
  b.last_root_motion_written = 1.f;
  b.last_turn_speed_written = GAME_TURN_SPEED;
  b.release_dir_bytes = {};
  b.last_input_dir = {};
  b.release_dir_strength = 0.f;
  b.release_dir_time = 0.0;
  b.last_input_angle = 0.f;
  b.has_release_dir = false;
  b.prev_has_input = false;
  b.release_turn_active = false;
  b.release_turn_end = 0.0;
  b.arm_strength = 0.f;
  b.arm_tick_time = 0.0;
  arm_blend::SetStrength(0.f);
}

inline void RestoreDrivenOriginals() {
  if (!state.binding_active) return;
  Binding& b = state.binding;
  ResetPatchToOriginal(state.patches, b.p_init_walk);
  ResetPatchToOriginal(state.patches, b.p_init_onland);
  ResetPatchToOriginal(state.patches, b.p_walk_loop_pos);
  ResetPatchToOriginal(state.patches, b.p_walk_end_pos);
  ResetPatchToOriginal(state.patches, b.p_walk_end_anim);
  ResetPatchToOriginal(state.patches, b.p_blend_time[0]);
  ResetPatchToOriginal(state.patches, b.p_blend_time[1]);
  ResetPatchToOriginal(state.patches, b.p_level);
  ResetPatchToOriginal(state.patches, b.p_interp);
  ResetPatchToOriginal(state.patches, b.p_walk_rate);
  for (std::size_t i = 0; i < 5u; ++i) {
    ResetPatchToOriginal(state.patches, b.p_run_rates[i]);
  }
  if (b.p_run_start_pos < state.patches.count) {
    UpdatePatch(state.patches, b.p_run_start_pos, FloatBytes(RUN_START_POSITION));
  }
  ResetPatchToOriginal(state.patches, b.p_walk_only);
  ResetPatchToOriginal(state.patches, b.p_max_walk_speed);
  ResetPatchToOriginal(state.patches, b.p_root_motion);
  ResetPatchToOriginal(state.patches, b.p_target_weight);
  ResetPatchToOriginal(state.patches, b.p_turn_speed);
  b.last_turn_speed_written = GAME_TURN_SPEED;
  ResetPatchToOriginal(state.patches, b.p_release_dir);
  RestoreOwedCanBlend(b);
  ResetRuntimeState(b);
}

inline void DropBinding() {
  arm_blend::ClearTarget();
  RestoreOwedCanBlend(state.binding);
  if (state.patches.count > 0) RestoreAllPatches(state.patches);
  state.binding = {};
  state.binding_active = false;
}

inline bool BindingObjectsAlive(const Binding& b) {
  if (!IsAliveRef(b.locomo) || !IsAliveRef(b.anim_instance) || !IsAliveRef(b.pawn)
      || !IsAliveRef(b.locomo_class) || !IsAliveRef(b.anim_class) || !IsAliveRef(b.pawn_class)
      || !IsAliveRef(b.owner_component) || !IsAliveRef(b.character_movement)
      || !IsAliveRef(b.move_loop_bs) || !IsAliveRef(b.move_start_bs)
      || !IsAliveRef(b.run_jump_land) || !IsAliveRef(b.walk_loop_anim)) {
    return false;
  }
  for (std::size_t i = 0; i < b.flip_animations.size(); ++i) {
    if (!IsAliveRef(b.flip_animations[i])) return false;
  }
  return true;
}

inline bool IsOneOfFlipAnimations(const Binding& b, const uint8_t* ptr) {
  if (ptr == nullptr) return false;
  for (std::size_t i = 0; i < b.flip_animations.size(); ++i) {
    if (b.flip_animations[i].ptr == ptr && IsAliveRef(b.flip_animations[i])) return true;
  }
  return false;
}

inline void CaptureMaxWalkIfNeeded(Binding& b, bool fall) {
  if (b.original_max_walk_captured || fall) return;
  uint8_t* const address = const_cast<uint8_t*>(b.character_movement.ptr)
                           + static_cast<std::size_t>(b.max_walk_speed_offset);
  const float value = ReadAt<float>(address, 0u);
  if (!std::isfinite(value)) return;
  std::size_t index = NO_PATCH;
  if (!ApplyPatch(state.patches, b.character_movement, address, 4, FloatBytes(value),
                  FloatBytes(value), &index)) {
    return;
  }
  b.p_max_walk_speed = index;
  b.original_max_walk_captured = true;
  b.original_max_walk_speed = value;
  b.last_max_walk_written = value;
}

inline void TryFindLandingPlayer(Binding& b) {
  if (b.landing_player_offset >= 0) return;
  const uint8_t* const a = b.locomo.ptr;
  int32_t count = 0;
  int32_t found = -1;
  for (int32_t i = 0; i < b.landing_candidate_count; ++i) {
    const int32_t offset = b.landing_candidates[static_cast<std::size_t>(i)];
    const uint8_t* const animation =
        ReadAt<const uint8_t*>(a + offset, static_cast<std::size_t>(b.sequence_property_offset));
    if (animation != b.run_jump_land.ptr) continue;
    ++count;
    found = offset;
  }
  if (count == 1) b.landing_player_offset = found;
}

inline bool RunBindingTick(Binding& b, double now) {
  const uint8_t* const a = b.locomo.ptr;
  const int32_t onland_state = ReadAt<int32_t>(
      a + b.onland_node_offset, STATE_MACHINE_CURRENT_STATE_OFFSET);
  const int32_t onland_transition_count = ReadAt<int32_t>(
      a + b.onland_node_offset, STATE_MACHINE_TRANSITION_COUNT_OFFSET);
  const uint8_t* const onland_transitions = ReadAt<const uint8_t*>(
      a + b.onland_node_offset, STATE_MACHINE_TRANSITIONS_OFFSET);
  const int32_t walk_state = ReadAt<int32_t>(
      a + b.walk_node_offset, STATE_MACHINE_CURRENT_STATE_OFFSET);
  if (onland_state < 0 || onland_state >= b.onland_state_count || walk_state < 0
      || walk_state >= b.walk_state_count || onland_transition_count < 0
      || onland_transition_count > 8
      || (onland_transition_count > 0 && onland_transitions == nullptr)) {
    return false;
  }

  const uint8_t movement_mode =
      ReadAt<uint8_t>(b.character_movement.ptr, static_cast<std::size_t>(b.movement_mode_offset));
  const bool fall = movement_mode == 3;
  CaptureMaxWalkIfNeeded(b, fall);
  if (b.landing_player_offset < 0) {
    if (fall) b.last_air_time = now;
    if (fall || (b.last_air_time > 0.0 && now - b.last_air_time < 0.1)) {
      TryFindLandingPlayer(b);
    }
  }

  const uint8_t* const walk_only_address =
      b.anim_instance.ptr + static_cast<std::size_t>(b.bwalk_offset);
  const uint8_t current_walk_byte = ReadAt<uint8_t>(walk_only_address, 0u);
  const bool current_walk_bit = (current_walk_byte & b.bwalk_mask) != 0u;
  if (!b.control_held) {
    if (cutscene_state::state.active) return true;
    if (current_walk_bit) return true;
    if (b.p_walk_only < state.patches.count) {
      Patch& patch = state.patches.entries[b.p_walk_only];
      if ((patch.original[0] & b.bwalk_mask) != 0u || (patch.ours[0] & b.bwalk_mask) != 0u) {
        patch.original[0] = current_walk_byte;
        patch.ours[0] = current_walk_byte;
      }
    }
    ResetRuntimeState(b);
    b.control_held = true;
    b.walk = false;
  } else {
    if (cutscene_state::state.active) {
      RestoreDrivenOriginals();
      return true;
    }
    if (current_walk_bit && !b.walk) {
      RestoreDrivenOriginals();
      return true;
    }
    if (current_walk_bit != b.walk) {
      RestoreDrivenOriginals();
      return true;
    }
  }

  const auto set_walk_flag = [&](bool value) {
    SetWalkOnlyPatch(b.p_walk_only, b.bwalk_mask, value);
    b.walk = value;
  };
  const auto normal = [&]() {
    ResetPatchToOriginal(state.patches, b.p_init_walk);
    ResetPatchToOriginal(state.patches, b.p_walk_loop_pos);
    ResetPatchToOriginal(state.patches, b.p_init_onland);
    if (b.p_run_start_pos < state.patches.count) {
      UpdatePatch(state.patches, b.p_run_start_pos, FloatBytes(RUN_START_POSITION));
    }
    ResetPatchToOriginal(state.patches, b.p_blend_time[0]);
    ResetPatchToOriginal(state.patches, b.p_blend_time[1]);
    b.moving = false;
  };
  const auto level_of = [](float value) {
    return WALK_LEVEL
           + (RUN_LEVEL - WALK_LEVEL)
                 * std::clamp((value - 0.35f) / 0.55f, 0.f, 1.f);
  };
  const auto walk_speed_at = [&](float stick_value) {
    return b.profile->walk_speed
           + b.profile->walk_extra * std::clamp((stick_value - 0.35f) / 0.55f, 0.f, 1.f);
  };
  const auto cad = [&](float desired_level) {
    const float w = std::clamp((desired_level - WALK_LEVEL) / 1.25f, 0.f, 1.f);
    return (b.profile->walk_speed + b.profile->walk_extra * w)
           / (b.profile->walk_step + b.profile->walk_step_extra * w);
  };
  const auto stoppos = [](float phase) {
    if (phase < 0.25f) return phase * WALK_LOOP_LENGTH;
    if (phase > 0.85f) return 0.f;
    return 0.40f;
  };
  const auto set_level_interp = [&](float level, float interp) {
    if (!b.has_last_level || std::fabs(b.last_level - level) > 0.01f) {
      if (UpdatePatch(state.patches, b.p_level, FloatBytes(level))) {
        b.last_level = level;
        b.has_last_level = true;
      }
    }
    if (!b.has_last_interp || b.last_interp != interp) {
      if (UpdatePatch(state.patches, b.p_interp, FloatBytes(interp))) {
        b.last_interp = interp;
        b.has_last_interp = true;
      }
    }
  };
  const auto update_rates = [&](float desired_level) {
    const float c = cad(desired_level);
    if (b.has_rate_c && std::fabs(c - b.last_rate_c) < 0.002f) return;
    b.last_rate_c = c;
    b.has_rate_c = true;
    const float walk_rate = static_cast<float>(c * 1.1667 / 1.15);
    const float run_rate = static_cast<float>(c * 0.6667 / 1.15);
    if (b.p_walk_rate < state.patches.count) {
      UpdatePatch(state.patches, b.p_walk_rate, FloatBytes(walk_rate));
    }
    for (std::size_t i = 0; i < 5u; ++i) {
      if (b.p_run_rates[i] < state.patches.count) {
        UpdatePatch(state.patches, b.p_run_rates[i], FloatBytes(run_rate));
      }
    }
  };

  if (b.moving && now - b.moving_time > HANDOVER_TIME) normal();

  if (onland_state == b.onland_flip_state && b.uturn_phase == 0) {
    b.uturn_phase = 1;
    b.hold_flip = ReadAt<const uint8_t*>(a, static_cast<std::size_t>(b.flip_anima_offset));
    if (b.p_run_start_pos < state.patches.count) {
      if (UpdatePatch(state.patches, b.p_run_start_pos, FloatBytes(TURN_START_POSITION))) {
        b.turn_start_position = TURN_START_POSITION;
      }
    }
  } else if (b.uturn_phase == 1 && onland_state != b.onland_flip_state) {
    b.uturn_phase = 2;
    b.uturn_time = now;
  } else if (b.uturn_phase == 2) {
    if (onland_state == b.onland_flip_state) {
      b.uturn_phase = 1;
    } else if (now - b.uturn_time > 0.05
               && b.p_run_start_pos < state.patches.count
               && ReadAt<float>(state.patches.entries[b.p_run_start_pos].address, 0u)
                      == b.turn_start_position
               && !b.moving) {
      UpdatePatch(state.patches, b.p_run_start_pos, FloatBytes(RUN_START_POSITION));
    }
    if (b.uturn_phase == 2 && now - b.uturn_time > 0.15) {
      b.uturn_phase = 0;
      b.hold_flip = nullptr;
    }
  }

  if (b.profile->run_only && onland_state == b.onland_flip_state && b.hold_flip != nullptr) {
    float end_phase = TURN_END_PHASE_LEFT;
    float contact = RUN_TURN_CONTACT;
    bool matched = false;
    for (std::size_t i = 0; i < b.flip_animations.size(); ++i) {
      if (b.flip_animations[i].ptr != b.hold_flip) continue;
      if (i == 1u || i == 3u) end_phase = TURN_END_PHASE_RIGHT;
      if (i >= 2u) contact = SPRINT_TURN_CONTACT;
      matched = true;
      break;
    }
    if (matched && b.p_run_start_pos < state.patches.count) {
      const float clip_time =
          ReadAt<float>(a + b.flip_player_offset, ANIM_NODE_CURRENT_TIME_OFFSET);
      float phase = std::fmod(
          end_phase + (clip_time - contact) / RUN_LOOP_LENGTH + TURN_PHASE_OFFSET, 1.f);
      if (phase < 0.f) phase += 1.f;
      if (UpdatePatch(state.patches, b.p_run_start_pos, FloatBytes(phase))) {
        b.turn_start_position = phase;
      }
    }
  }

  if (b.hold_flip != nullptr && IsOneOfFlipAnimations(b, b.hold_flip) && b.uturn_phase != 0) {
    const uint8_t* const current_flip =
        ReadAt<const uint8_t*>(a, static_cast<std::size_t>(b.flip_anima_offset));
    if (current_flip != b.hold_flip && IsOneOfFlipAnimations(b, current_flip)) {
      WriteAt<const uint8_t*>(const_cast<uint8_t*>(a),
                              static_cast<std::size_t>(b.flip_anima_offset), b.hold_flip);
    }
  }

  uint8_t* const flip_turn_address =
      const_cast<uint8_t*>(a) + static_cast<std::size_t>(b.flip_turn_offset);
  uint8_t* const can_blend_address =
      const_cast<uint8_t*>(a) + static_cast<std::size_t>(b.can_blend_offset);
  if (onland_state == b.onland_runbegin_state || onland_state == b.onland_flip_state) {
    ClearBoolBit(flip_turn_address, b.flip_turn_mask);
  }
  if (onland_state == b.onland_flip_state) {
    ClearBoolBit(can_blend_address, b.can_blend_mask);
  }

  if (onland_transition_count == 1 && onland_transitions != nullptr) {
    if (!b.tseen) {
      b.tseen = true;
      std::array<float, MAX_ACTIVE_TRANSITION_FLOATS> floats{};
      std::memcpy(floats.data(), onland_transitions, sizeof(floats));
      const auto handle_trigger = [&](float trigger) {
        bool hit = false;
        for (int32_t i = 0; i < MAX_ACTIVE_TRANSITION_FLOATS; ++i) {
          if (std::fabs(floats[static_cast<std::size_t>(i)] - trigger) > 1e-6f) continue;
          uint8_t* const address =
              const_cast<uint8_t*>(onland_transitions) + static_cast<std::size_t>(i) * 4u;
          const float current = ReadAt<float>(address, 0u);
          if (std::fabs(current - trigger) <= 1e-6f) {
            WriteAt<float>(address, 0u, 0.1f);
            hit = true;
          }
        }
        if (!hit) return false;
        int32_t remaining_index = -1;
        int32_t remaining_count = 0;
        for (int32_t i = 0; i < MAX_ACTIVE_TRANSITION_FLOATS; ++i) {
          const float value = floats[static_cast<std::size_t>(i)];
          if (value > trigger - 0.04f && value < trigger - 1e-6f) {
            remaining_index = i;
            ++remaining_count;
          }
        }
        if (remaining_count == 1) {
          uint8_t* const address = const_cast<uint8_t*>(onland_transitions)
                                   + static_cast<std::size_t>(remaining_index) * 4u;
          const float current = ReadAt<float>(address, 0u);
          if (current > trigger - 0.04f && current < trigger - 1e-6f) {
            WriteAt<float>(address, 0u, std::max(0.001f, current - (trigger - 0.1f)));
          }
        }
        return true;
      };
      if (handle_trigger(0.4f) && b.p_target_weight < state.patches.count) {
        if (UpdatePatch(state.patches, b.p_target_weight, FloatBytes(0.5f))) {
          b.target_weight_held = true;
          b.target_weight_hold_time = now;
        }
      }
      if (b.uturn_phase != 0) handle_trigger(0.2f);
    }
  } else if (onland_transition_count == 0 || onland_transitions == nullptr) {
    b.tseen = false;
  }
  if (b.target_weight_held
      && (onland_transitions == nullptr || onland_transition_count == 0
          || now - b.target_weight_hold_time > 0.15)) {
    ResetPatchToOriginal(state.patches, b.p_target_weight);
    b.target_weight_held = false;
  }

  const uint8_t* const stop_clip =
      ReadAt<const uint8_t*>(a, static_cast<std::size_t>(b.run_stop_anima_offset));
  const uint8_t* const stop_left =
      ReadAt<const uint8_t*>(a, static_cast<std::size_t>(b.run_fwd_stop_left_offset));
  const uint8_t* const stop_left2 =
      ReadAt<const uint8_t*>(a, static_cast<std::size_t>(b.run_fwd_stop_left2_offset));
  const uint8_t* const stop_right =
      ReadAt<const uint8_t*>(a, static_cast<std::size_t>(b.run_fwd_stop_right_offset));
  const uint8_t* const stop_right2 =
      ReadAt<const uint8_t*>(a, static_cast<std::size_t>(b.run_fwd_stop_right2_offset));
  const bool stop_short =
      stop_clip != nullptr
      && ((stop_clip == stop_left2 && stop_left2 != stop_left)
          || (stop_clip == stop_right2 && stop_right2 != stop_right));
  const float desired_level =
      ReadAt<float>(a, static_cast<std::size_t>(b.desired_walk_speed_level_offset));
  const float horizontal_speed =
      ReadAt<float>(a, static_cast<std::size_t>(b.actual_horizontal_speed_offset));

  if (onland_state == b.onland_runstop_state
      && b.prev_onland_state != b.onland_runstop_state) {
    float stop_speed = 0.f;
    if (stop_clip != nullptr && stop_clip == stop_left) {
      stop_speed = b.profile->stop_left_speed;
    } else if (stop_clip != nullptr && stop_clip == stop_right) {
      stop_speed = b.profile->stop_right_speed;
    } else if (stop_short) {
      stop_speed = b.profile->stop_short_speed;
    }
    b.stop_scale = stop_speed > 0.f
                       ? std::clamp(horizontal_speed / stop_speed, STOP_MIN_SCALE, 1.f)
                       : 1.f;
  }
  if (walk_state == b.walk_end_state && b.prev_walk_state != b.walk_end_state) {
    if (b.profile->walk_stop_run_clips && b.walk_stop_run_clip) {
      const float walk_stop_speed = b.walk_stop_right ? 154.f : 133.f;
      b.walk_stop_scale =
          std::clamp(horizontal_speed / walk_stop_speed, STOP_MIN_SCALE, 1.f);
    } else {
      b.walk_stop_scale = 1.f;
    }
  }

  const auto set_walk_stop = [&](float phase) {
    if (walk_state == b.walk_end_state) return;
    if (!b.profile->walk_stop_run_clips) {
      if (b.p_walk_end_pos < state.patches.count) {
        UpdatePatch(state.patches, b.p_walk_end_pos, FloatBytes(stoppos(phase)));
      }
      return;
    }
    float start = stoppos(phase);
    const uint8_t* wanted_clip = nullptr;
    bool run_clip = false;
    bool right_clip = false;
    if (phase < 0.34f || phase > 0.81f) {
      if (stop_right != nullptr) {
        wanted_clip = stop_right;
        run_clip = true;
        right_clip = true;
        if (phase <= 0.18f || phase > 0.81f) {
          start = 0.26f;
        } else if (phase <= 0.24f) {
          start = 0.26f + (phase - 0.18f) * (0.12f / 0.06f);
        } else {
          start = 0.38f + (phase - 0.24f) * (0.18f / 0.10f);
        }
      }
    } else if (stop_left != nullptr) {
      wanted_clip = stop_left;
      run_clip = true;
      if (phase <= 0.62f) {
        start = 0.30f;
      } else if (phase <= 0.72f) {
        start = 0.30f + (phase - 0.62f) * (0.09f / 0.10f);
      } else {
        start = 0.39f + (phase - 0.72f) * (0.15f / 0.09f);
      }
    }
    if (b.p_walk_end_anim < state.patches.count) {
      const Patch& patch = state.patches.entries[b.p_walk_end_anim];
      const uint8_t* const original_clip = ReadAt<const uint8_t*>(patch.original.data(), 0u);
      const uint8_t* const clip = wanted_clip != nullptr ? wanted_clip : original_clip;
      const uint8_t* const current_clip =
          patch.address != nullptr ? ReadAt<const uint8_t*>(patch.address, 0u) : nullptr;
      if (clip != current_clip) {
        if (!UpdatePatch(state.patches, b.p_walk_end_anim, BytesOfValue(clip))) return;
      }
      b.walk_stop_run_clip = run_clip;
      b.walk_stop_right = right_clip;
    }
    if (b.p_walk_end_pos < state.patches.count) {
      UpdatePatch(state.patches, b.p_walk_end_pos, FloatBytes(start));
    }
  };

  float want = 1.f;
  if (b.landing_player_offset >= 0) {
    const uint8_t* const landing_node = a + b.landing_player_offset;
    const float landing_time =
        ReadAt<float>(landing_node, ANIM_NODE_CURRENT_TIME_OFFSET);
    if (landing_time != b.landing_last_time) {
      const double new_advance =
          (b.landing_advance_time != 0.0 || b.landing_last_time != 0.f) ? now : 0.0;
      b.landing_advance_time = new_advance;
      b.landing_last_time = landing_time;
    }
    if (b.landing_advance_time != 0.0 && now - b.landing_advance_time < 0.04
        && b.landing_k != 0.f) {
      const float weight =
          std::clamp(ReadAt<float>(landing_node, ANIM_NODE_BLEND_WEIGHT_OFFSET), 0.f, 1.f);
      want = 1.f - (1.f - b.landing_k) * weight;
    }
  }
  if (onland_state == b.onland_runstop_state) {
    const float weight = std::clamp(
        ReadAt<float>(a + b.runstop_player_offset, ANIM_NODE_BLEND_WEIGHT_OFFSET), 0.f, 1.f);
    want = std::min(want, 1.f - (1.f - b.stop_scale) * weight);
  }
  if (walk_state == b.walk_end_state) {
    const float weight = std::clamp(
        ReadAt<float>(a + b.walk_end_offset, ANIM_NODE_BLEND_WEIGHT_OFFSET), 0.f, 1.f);
    want = std::min(want, 1.f - (1.f - b.walk_stop_scale) * weight);
  }
  if (std::fabs(want - b.last_root_motion_written) > 0.01f) {
    if (UpdatePatch(state.patches, b.p_root_motion, FloatBytes(want))) {
      b.last_root_motion_written = want;
    }
  }

  const uint8_t has_movement_input_byte =
      ReadAt<uint8_t>(a, static_cast<std::size_t>(b.has_movement_input_offset));
  const bool has_movement_input =
      (has_movement_input_byte & b.has_movement_input_mask) != 0u;
  const float stick =
      has_movement_input
          ? ReadAt<float>(a, static_cast<std::size_t>(b.movement_input_strength_offset))
          : 0.f;
  const float effective_dead_zone = EffectiveDeadZone();
  float v = stick > 0.f ? (effective_dead_zone + (1.f - effective_dead_zone) * stick) : 0.f;
  if (walk_key::IsHeld()) {
    v = std::min(v, WALK_KEY_STICK);
  }
  if (b.profile->run_only) {
    v = (stick > 0.f ? 1.f : 0.f);
  }

  if (onland_state == b.onland_run_state && !b.walk && stick == 0.f && !fall) {
    if (!b.has_rel) {
      b.has_rel = true;
      b.rel_time = now;
      b.run_stop = b.profile->run_only || desired_level >= 2.1f;
    }
    if (b.run_stop) {
      const double t = now - b.rel_time;
      if (t >= STOP_MAX_TIME) {
        if (b.owed) {
          SetBoolBit(can_blend_address, b.can_blend_mask);
          b.owed = false;
        }
      } else {
        const float run_phase =
            ReadAt<float>(a + b.run_player_offset, ANIM_NODE_CURRENT_TIME_OFFSET);
        const bool allowed =
            b.profile->run_only
                ? (((run_phase < STOP_LEFT_MAX_PHASE) && stop_clip != nullptr
                    && stop_clip == stop_left)
                   || ((run_phase >= STOP_RIGHT_MIN_PHASE
                        && run_phase < STOP_RIGHT_MAX_PHASE)
                       && stop_clip != nullptr && stop_clip == stop_right))
                : (t >= 0.05
                   && (stop_short
                           ? (desired_level <= STOP_SHORT_LEVEL || t >= STOP_SHORT_TIME)
                           : (desired_level <= b.profile->stop_long_level
                              || t >= b.profile->stop_long_time)));
        if (!allowed) {
          const uint8_t current = ReadAt<uint8_t>(can_blend_address, 0u);
          if ((current & b.can_blend_mask) != 0u) {
            ClearBoolBit(can_blend_address, b.can_blend_mask);
            b.owed = true;
          }
        }
      }
    } else {
      const uint8_t current = ReadAt<uint8_t>(can_blend_address, 0u);
      if (now - b.rel_time < 0.05) {
        if ((current & b.can_blend_mask) != 0u) {
          ClearBoolBit(can_blend_address, b.can_blend_mask);
          b.owed = true;
        }
      } else if (b.owed) {
        SetBoolBit(can_blend_address, b.can_blend_mask);
        b.owed = false;
      }
    }
  } else {
    if (b.owed) {
      const bool stick_pushed = stick > 0.f;
      const bool left_run = onland_state != b.onland_run_state;
      if (!stick_pushed && !left_run) {
        SetBoolBit(can_blend_address, b.can_blend_mask);
      }
      b.owed = false;
    }
    b.has_rel = false;
    b.run_stop = false;
  }

  b.landing_k = 1.f;
  if (!b.profile->run_only && v < 0.9f) {
    b.landing_k = std::clamp(walk_speed_at(v) / 590.f, 0.2f, 1.f);
  }

  if (fall) {
    b.air_active = true;
    if (b.original_max_walk_captured) {
      float speed = b.original_max_walk_speed;
      if (!b.profile->run_only && !(v > 0.9f)) {
        speed = std::min(b.original_max_walk_speed, walk_speed_at(v));
      }
      if (std::fabs(speed - b.last_max_walk_written) > 2.f) {
        if (UpdatePatch(state.patches, b.p_max_walk_speed, FloatBytes(speed))) {
          b.last_max_walk_written = speed;
        }
      }
    }
  } else if (b.air_active) {
    if (b.original_max_walk_captured && b.p_max_walk_speed < state.patches.count) {
      if (UpdatePatch(state.patches, b.p_max_walk_speed,
                      FloatBytes(b.original_max_walk_speed))) {
        b.last_max_walk_written = b.original_max_walk_speed;
      }
    }
    b.air_active = false;
  }

  if (!b.profile->run_only) {
    update_rates(desired_level);
  }
  const float raw_angle =
      ReadAt<float>(a, static_cast<std::size_t>(b.delta_angle_offset));
  const float angle = std::fabs(raw_angle);
  const bool walk_first = !fall && horizontal_speed < STANDING_SPEED;

  if (b.walk && stick == 0.f && horizontal_speed > 60.f && !fall) {
    if (!b.has_stuck) {
      b.has_stuck = true;
      b.stuck_time = now;
    }
    if (now - b.stuck_time > 0.8) {
      normal();
      set_walk_flag(false);
      b.last_action_time = now;
      b.has_stuck = false;
      b.has_rest = true;
      b.rest_time = now;
    }
  } else {
    b.has_stuck = false;
  }

  if (v <= LIGHT_STICK) {
    if (!b.has_rest) {
      b.has_rest = true;
      b.rest_time = now;
    }
  } else {
    if (b.has_rest && now - b.rest_time > 0.2) b.rested = true;
    b.has_rest = false;
  }
  if (b.run_stop) {
    b.rest_time = now;
  }

  if (b.walk) {
    const float walk_time =
        std::fmod(ReadAt<float>(a + b.walk_loop_offset, ANIM_NODE_CURRENT_TIME_OFFSET)
                      / WALK_LOOP_LENGTH,
                  1.0f);
    const float x = walk_time < 0.f ? walk_time + 1.f : walk_time;
    const float y = ReadAt<float>(a + b.walk_start_offset, ANIM_NODE_CURRENT_TIME_OFFSET);
    const bool loop_or_idle = walk_state == b.walk_idle_state || walk_state == b.walk_start_state;
    set_level_interp(
        (b.has_rest || (fall && v > 0.9f && loop_or_idle && y < 0.12f)) ? RUN_LEVEL : WALK_LEVEL, 6.f);
    if (walk_state == b.walk_loop_state) {
      float phase = x + 0.015f;
      if (phase >= 1.f) phase -= 1.f;
      set_walk_stop(phase);
    } else if (walk_state == b.walk_start_state && b.profile->walk_stop_run_clips) {
      set_walk_stop(0.f);
    }
    const bool running_from_standing =
        v > 0.9f
        && ((fall && (walk_state == b.walk_idle_state
                      || (walk_state == b.walk_start_state && y < 0.12f)))
            || (walk_state == b.walk_end_state && !walk_first));
    if (running_from_standing) {
      if (b.moving) normal();
      b.rested = false;
      set_level_interp(RUN_LEVEL, 6.f);
      set_walk_flag(false);
      b.last_action_time = now;
    } else {
      bool near_window = false;
      constexpr std::array<float, 5> WINDOWS = {0.f, 0.30f, 0.53f, 0.85f, 1.0f};
      for (float window : WINDOWS) {
        if (-0.04f < x - window && x - window < 0.015f) near_window = true;
      }
      const bool can_speed_up =
          v > 0.34f && angle < 60.f && !b.moving && now - b.last_action_time > 0.12f
          && ((walk_state == b.walk_loop_state && !near_window)
              || (walk_state == b.walk_start_state && y > b.profile->walk_start_hold));
      if (can_speed_up) {
        float phase_base = x;
        if (walk_state != b.walk_loop_state) {
          phase_base =
              0.847f + (y - b.profile->walk_start_contact) / 0.185f * 0.156f;
        }
        float phase = std::fmod(phase_base + 0.02f, 1.f);
        if (phase < 0.f) phase += 1.f;
        if (b.p_init_onland < state.patches.count) {
          UpdatePatch(state.patches, b.p_init_onland, IntBytes(b.onland_run_state));
        }
        if (b.p_run_start_pos < state.patches.count) {
          UpdatePatch(state.patches, b.p_run_start_pos, FloatBytes(phase));
        }
        b.moving = true;
        b.moving_time = now;
        b.rested = false;
        b.run_start = !fall && v > 0.9f && walk_state == b.walk_start_state;
        set_level_interp(level_of(v), b.run_start ? RUN_START_INTERP : 6.f);
        ClearBoolBit(can_blend_address, b.can_blend_mask);
        set_walk_flag(false);
        b.last_action_time = now;
      }
    }
  } else {
    if (v > 0.9f
        && !(walk_first
             && (onland_state == b.onland_runstop_state
                 || onland_state == b.onland_idle_state))) {
      b.rested = false;
    }
    const float target_level =
        b.run_stop ? b.profile->run_stop_level
                   : ((b.has_rest && (fall || onland_state != b.onland_run_state))
                          ? RUN_LEVEL
                          : level_of(v));
    if (v <= 0.9f || fall || onland_state == b.onland_flip_state || desired_level > 2.45f) {
      b.run_start = false;
    }
    set_level_interp(
        target_level, target_level > desired_level ? (b.run_start ? RUN_START_INTERP : 7.f) : 5.f);
    if (!b.profile->run_only) {
      const float run_time =
          ReadAt<float>(a + b.run_player_offset, ANIM_NODE_CURRENT_TIME_OFFSET);
      const bool full =
          ReadAt<float>(a + b.run_player_offset, ANIM_NODE_BLEND_WEIGHT_OFFSET) > 0.99f;
      if (onland_state == b.onland_run_state && full && !b.moving
          && now - b.last_action_time > 0.12f && desired_level < 2.1f && v < 0.28f
          && !b.run_stop) {
        float phase_base = run_time;
        if (!(desired_level < 1.875f)) {
          phase_base = std::fmod(run_time + 0.58f, 1.f);
        }
        float phase = std::fmod(phase_base + 0.02f, 1.f);
        if (phase < 0.f) phase += 1.f;
        if (b.p_init_walk < state.patches.count) {
          UpdatePatch(state.patches, b.p_init_walk, IntBytes(b.walk_loop_state));
        }
        if (b.p_walk_loop_pos < state.patches.count) {
          UpdatePatch(state.patches, b.p_walk_loop_pos,
                      FloatBytes(phase * WALK_LOOP_LENGTH));
        }
        set_walk_stop(phase);
        if (b.p_blend_time[0] < state.patches.count) {
          UpdatePatch(state.patches, b.p_blend_time[0],
                      FloatBytes(desired_level < 1.3f ? 0.1f : 0.2f));
        }
        b.moving = true;
        b.moving_time = now;
        set_walk_flag(true);
        b.last_action_time = now;
      } else if (b.rested && (v < 0.9f || walk_first) && v > LIGHT_STICK
                 && (onland_state == b.onland_runstop_state
                     || onland_state == b.onland_idle_state)) {
        b.rested = false;
        if (onland_state == b.onland_runstop_state && horizontal_speed > 150.f) {
          if (b.p_init_walk < state.patches.count) {
            UpdatePatch(state.patches, b.p_init_walk, IntBytes(b.walk_loop_state));
          }
          if (b.p_walk_loop_pos < state.patches.count) {
            UpdatePatch(state.patches, b.p_walk_loop_pos, FloatBytes(0.f));
          }
          if (b.p_blend_time[0] < state.patches.count) {
            UpdatePatch(state.patches, b.p_blend_time[0], FloatBytes(0.25f));
          }
          b.moving = true;
          b.moving_time = now;
        }
        set_walk_flag(true);
        b.last_action_time = now;
      } else if (b.has_rest
                 && ((onland_state == b.onland_idle_state && now - b.rest_time > 0.2)
                     || now - b.rest_time > 0.9)) {
        set_walk_flag(true);
        b.last_action_time = now;
      }
    }
  }

  float turn_speed = GAME_TURN_SPEED;
  if (b.walk && !fall) {
    const float turn_rate = v > 0.9f ? RUN_START_TURN_RATE : WALK_TURN_RATE;
    turn_speed = std::min(GAME_TURN_SPEED, turn_rate / std::max(angle, 1.f));
  }
  if (std::fabs(turn_speed - b.last_turn_speed_written) > 0.05f
      || (turn_speed == GAME_TURN_SPEED && b.last_turn_speed_written != GAME_TURN_SPEED)) {
    if (UpdatePatch(state.patches, b.p_turn_speed, FloatBytes(turn_speed))) {
      b.last_turn_speed_written = turn_speed;
    }
  }

  const std::array<uint8_t, MAX_PATCH_BYTES> zero_dir{};
  if (has_movement_input) {
    if (b.release_turn_active) {
      if (UpdatePatch(state.patches, b.p_release_dir, zero_dir)) {
        b.release_turn_active = false;
      }
    }
    const uint8_t* const control_input_dir_address =
        b.owner_component.ptr + static_cast<std::size_t>(b.control_input_dir_offset);
    const float dir_x = ReadAt<float>(control_input_dir_address, 0u);
    const float dir_y = ReadAt<float>(control_input_dir_address, 4u);
    const float dir_z = ReadAt<float>(control_input_dir_address, 8u);
    if (dir_x * dir_x + dir_y * dir_y + dir_z * dir_z > 0.01f) {
      std::array<uint8_t, MAX_PATCH_BYTES> current_dir{};
      ReadBytes(control_input_dir_address, current_dir.data(), 12);
      b.last_input_dir = current_dir;
      b.last_input_angle = raw_angle;
      if (!b.has_release_dir || stick >= b.release_dir_strength
          || now - b.release_dir_time > 0.1) {
        b.release_dir_bytes = current_dir;
        b.release_dir_strength = stick;
        b.release_dir_time = now;
        b.has_release_dir = true;
      }
    }
    b.prev_has_input = true;
  } else {
    if (b.prev_has_input && !fall && onland_state != b.onland_flip_state
        && b.has_release_dir) {
      const float last_x = ReadAt<float>(b.last_input_dir.data(), 0u);
      const float last_y = ReadAt<float>(b.last_input_dir.data(), 4u);
      const float remembered_x = ReadAt<float>(b.release_dir_bytes.data(), 0u);
      const float remembered_y = ReadAt<float>(b.release_dir_bytes.data(), 4u);
      const float yaw_difference =
          std::atan2(remembered_x * last_y - remembered_y * last_x,
                     remembered_x * last_x + remembered_y * last_y)
          * (180.f / 3.14159265358979323846f);
      const float release_angle = std::fabs(
          std::remainder(b.last_input_angle + yaw_difference, 360.f));
      if (release_angle > 10.f) {
        b.release_turn_end =
            now
            + std::min(0.6, std::log(static_cast<double>(release_angle) / 3.0)
                                / static_cast<double>(GAME_TURN_SPEED));
        if (UpdatePatch(state.patches, b.p_release_dir, b.release_dir_bytes)) {
          b.release_turn_active = true;
        }
      }
    }
    if (b.release_turn_active
        && (now >= b.release_turn_end || fall
            || onland_state == b.onland_flip_state)) {
      if (UpdatePatch(state.patches, b.p_release_dir, zero_dir)) {
        b.release_turn_active = false;
      }
    }
    b.prev_has_input = false;
  }

  const float run_weight =
      ReadAt<float>(a + b.run_player_offset, ANIM_NODE_BLEND_WEIGHT_OFFSET);
  const double arm_dt =
      b.arm_tick_time > 0.0 ? std::min(now - b.arm_tick_time, 0.1) : 0.0;
  b.arm_tick_time = now;
  if (!(run_weight > 0.f)) {
    b.arm_strength = 0.f;
  } else if (onland_state == b.onland_run_state && !b.walk && !fall && !b.run_stop
             && v > LIGHT_STICK && v <= 0.9f) {
    b.arm_strength = std::min(1.f, b.arm_strength + static_cast<float>(arm_dt) * 3.f);
  } else if (!(v <= LIGHT_STICK || b.run_stop || fall)) {
    b.arm_strength = std::max(0.f, b.arm_strength - static_cast<float>(arm_dt) * 3.f);
  }
  arm_blend::SetStrength(b.arm_strength);

  b.prev_onland_state = onland_state;
  b.prev_walk_state = walk_state;
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    TracyPlot("Movement stick", static_cast<double>(stick));
    TracyPlot("Movement level", static_cast<double>(desired_level));
    TracyPlot("Movement OnLand state", static_cast<int64_t>(onland_state));
    TracyPlot("Movement walk flag", static_cast<int64_t>(b.walk ? 1 : 0));
    TracyPlot("Movement arm calm", static_cast<double>(b.arm_strength));
  }
#endif
  return true;
}

inline void OnGameTick() {
  if (!state.installed) return;
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Smooth movement");
#endif
  if (!state.names.ready) InitializeNames();
  const double now = NowSeconds();
  const bool movement_on = options::smooth_movement != 0.f;
  PlayerChain chain{};
  const char* dead_zone_failure = nullptr;
  const char* movement_failure = nullptr;
  const bool chain_ok = ResolvePlayerChain(now, movement_on, &chain, &dead_zone_failure,
                                           &movement_failure);
  if (dead_zone_failure != nullptr) {
    WarnOnce(state.warned_dead_zone, "Stick Dead Zone", dead_zone_failure);
  }
  if (movement_on && movement_failure != nullptr) {
    WarnOnce(state.warned_movement, "Smooth Character Movement", movement_failure);
  }
  ProcessDeadZone(chain.player_input.ptr);
  if (!movement_on) {
    state.retry = {};
    if (state.binding_active || state.patches.count > 0) DropBinding();
    return;
  }
  if (!chain_ok || chain.pawn.ptr == nullptr || chain.mesh.ptr == nullptr
      || chain.locomo.ptr == nullptr || chain.anim_instance.ptr == nullptr) {
    if (state.binding_active || state.patches.count > 0) DropBinding();
    return;
  }
  const ObjectKey key{.pawn = chain.pawn, .locomo = chain.locomo, .anim_instance = chain.anim_instance};
  if (state.retry.has_key && !SameKey(state.retry.key, key)) {
    state.retry = {};
  }
  if (state.binding_active) {
    const ObjectKey bound_key{.pawn = state.binding.pawn, .locomo = state.binding.locomo, .anim_instance = state.binding.anim_instance};
    if (!SameKey(bound_key, key) || !BindingObjectsAlive(state.binding)) {
      DropBinding();
    }
  }
  if (!state.binding_active) {
    if (cutscene_state::state.active) return;
    if (state.retry.has_key) {
      if (state.retry.stopped) return;
      if (now < state.retry.next_try_time) return;
    }
    const char* bind_failure = nullptr;
    Binding candidate{};
    const BindResult result = BindPlayer(chain, &candidate, &bind_failure);
    if (result == BindResult::NOT_READY) {
      state.retry.key = key;
      state.retry.has_key = true;
      state.retry.next_try_time = now + 0.25;
      state.retry.stopped = false;
      return;
    }
    if (result == BindResult::NOT_APPLICABLE) {
      state.retry.key = key;
      state.retry.has_key = true;
      state.retry.first_failure_time = 0.0;
      state.retry.first_failure_name = nullptr;
      state.retry.next_try_time = now + 1.0;
      state.retry.stopped = false;
      return;
    }
    if (result == BindResult::FAILED) {
      state.retry.key = key;
      state.retry.has_key = true;
      if (state.retry.first_failure_time == 0.0) {
        state.retry.first_failure_time = now;
        state.retry.first_failure_name = bind_failure;
      }
      if (now - state.retry.first_failure_time >= 5.0) {
        const char* const warning_name = state.retry.first_failure_name != nullptr
                                             ? state.retry.first_failure_name
                                             : (bind_failure != nullptr ? bind_failure : "bind");
        WarnOnce(state.warned_movement, "Smooth Character Movement", warning_name);
        state.retry.stopped = true;
      } else {
        state.retry.next_try_time = now + 1.0;
        state.retry.stopped = false;
      }
      return;
    }
    state.retry = {};
    state.binding = candidate;
    state.binding_active = true;
  }
  if (!RunBindingTick(state.binding, now)) {
    const ObjectKey failed_key{.pawn = state.binding.pawn, .locomo = state.binding.locomo, .anim_instance = state.binding.anim_instance};
    DropBinding();
    state.retry = {};
    state.retry.key = failed_key;
    state.retry.has_key = true;
    state.retry.first_failure_time = now;
    state.retry.next_try_time = now;
    state.retry.stopped = true;
    state.retry.first_failure_name = "AnimNode_StateMachine";
    WarnOnce(state.warned_movement, "Smooth Character Movement", "AnimNode_StateMachine");
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;
  if (!game_objects::Initialize()) {
    if (!state.warned_init) {
      state.warned_init = true;
      renodx::utils::log::w(
          "fate-extra character_movement: game objects unavailable; Smooth Character Movement and "
          "Stick Dead Zone unavailable.");
    }
    return;
  }
  InitializeNames();
  state.device = device;
  state.installed = true;
  state.binding = {};
  state.binding_active = false;
  state.patches.count = 0;
  ResetDeadZoneState();
  state.retry = {};
  state.next_engine_scan = 0.0;
  arm_blend::OnInitDevice(device);
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  arm_blend::ClearTarget();
  RestoreOwedCanBlend(state.binding);
  RestoreAllPatches(state.patches);
  for (DeadZoneStick& stick : state.dead.sticks) {
    RestoreAllPatches(stick.patches);
  }
  state.binding = {};
  state.binding_active = false;
  ResetDeadZoneState();
  state.retry = {};
  state.device = nullptr;
  state.installed = false;
  arm_blend::OnDestroyDevice(device);
}

}  // namespace fate_extra::character_movement
