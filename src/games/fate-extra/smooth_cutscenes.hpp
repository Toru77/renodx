#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::smooth_cutscenes {

using GetBonePoseFn = void(__fastcall*)(
    const uint8_t* anim_sequence,
    uint8_t* out_animation_pose_data,
    const uint8_t* extraction_context,
    bool force_use_raw_data);

struct alignas(16) BoneTransform {
  float rot[4];
  float trans[4];
  float scale[4];
};
static_assert(sizeof(BoneTransform) == 48u);

struct CompactPoseView {
  BoneTransform* data;
  int32_t num;
  int32_t max;
};

struct FloatKey {
  float value;
  float tangent[5];
  uint8_t interp_mode;
  uint8_t tangent_mode;
  uint8_t pad[2];
};
static_assert(sizeof(FloatKey) == 28u);

struct HoldSpan {
  uint16_t start = 0u;
  uint8_t len = 0u;
};

struct ObjectKey {
  const uint8_t* ptr = nullptr;
  int32_t index = 0;
  int32_t serial = 0;
  bool operator==(const ObjectKey&) const = default;
};

struct ObjectKeyHash {
  std::size_t operator()(const ObjectKey& key) const noexcept {
    std::size_t hash = reinterpret_cast<std::size_t>(key.ptr);
    hash ^= static_cast<std::size_t>(static_cast<uint32_t>(key.index)) * 0x9E3779B97F4A7C15ull
            + (hash << 6) + (hash >> 2);
    hash ^= static_cast<std::size_t>(static_cast<uint32_t>(key.serial)) * 0x517CC1B727220A95ull
            + (hash << 6) + (hash >> 2);
    return hash;
  }
};

struct AnimHoldInfo {
  bool is_stepped = false;
  float fps = 60.f;
  int32_t num_frames = 0;
  std::vector<HoldSpan> spans;
};

struct PatchedChannel {
  uint32_t offset = 0u;
  FloatKey* values_data = nullptr;
  int32_t values_num = 0;
  std::vector<FloatKey> original;
  std::vector<FloatKey> smoothed;
};

struct PatchedSection {
  std::vector<PatchedChannel> channels;
  bool applied = false;
};

inline constexpr std::array<int, 86> GET_BONE_POSE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x81, 0xEC, 0xE0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1,   -1,   -1,   -1,   0x48, 0x33,
    0xC4, 0x48, 0x89, 0x84, 0x24, 0xD0, 0x00, 0x00, 0x00, 0x44, 0x8B, 0x25, -1,   -1,   -1,   -1,
    0x4C, 0x8B, 0xEA, 0x48, 0x8B, 0xF9, 0x4C, 0x89, 0x44, 0x24, 0x50, 0x41, 0x8B, 0xD4, 0x48, 0x8D,
    0x0D, -1,   -1,   -1,   -1,   0x41, 0x0F, 0xB6, 0xD9, 0xE8, -1,   -1,   -1,   -1,   0x49, 0x8B,
    0xCD, 0xE8, -1,   -1,   -1,   -1,
};

inline constexpr std::array<uint32_t, 6> TRANSFORM_CHANNEL_OFFSETS = {
    0x118u, 0x1B8u, 0x258u, 0x2F8u, 0x398u, 0x438u,
};

inline constexpr std::size_t OBJECT_INDEX_OFFSET = 0x0Cu;
inline constexpr std::size_t OBJECT_CLASS_OFFSET = 0x10u;
inline constexpr std::size_t OBJECT_NAME_OFFSET = 0x18u;
inline constexpr std::size_t ITEM_SERIAL_OFFSET = 0x10u;
inline constexpr std::size_t ITEM_FLAGS_OFFSET = 0x08u;

inline constexpr std::size_t ANIM_SEQ_LENGTH_OFFSET = 0x90u;
inline constexpr std::size_t ANIM_NUM_FRAMES_OFFSET = 0xB0u;
inline constexpr std::size_t ANIM_ADDITIVE_TYPE_OFFSET = 0x158u;
inline constexpr std::size_t EXTRACT_CTX_CURRENT_TIME_OFFSET = 0x04u;

// Offsets relative to each channel's Times TArray (section + 0x118, +0x1B8, ...).
inline constexpr std::size_t CHANNEL_TIMES_DATA_OFFSET = 0x00u;
inline constexpr std::size_t CHANNEL_TIMES_NUM_OFFSET = 0x08u;
inline constexpr std::size_t CHANNEL_VALUES_DATA_OFFSET = 0x10u;
inline constexpr std::size_t CHANNEL_VALUES_NUM_OFFSET = 0x18u;

#ifdef FATE_EXTRA_TRACY
inline constexpr std::size_t LS_PLAYER_STATUS_OFFSET = 0x2B0u;
inline constexpr std::size_t LS_PLAYER_SEQUENCE_OFFSET = 0x2B8u;
inline constexpr std::size_t LS_PLAYER_LOOP_COUNT_OFFSET = 0x2D4u;
#endif

inline constexpr int32_t EXPECTED_FRAME_STEP_TICKS = 400;

struct State {
  std::shared_mutex anim_mutex;
  std::unordered_map<ObjectKey, AnimHoldInfo, ObjectKeyHash> anim_cache;
  std::unordered_map<ObjectKey, PatchedSection, ObjectKeyHash> sections;
#ifdef FATE_EXTRA_TRACY
  std::unordered_map<const uint8_t*, std::pair<ObjectKey, int32_t>> looped_players;
#endif
  GetBonePoseFn get_bone_pose = nullptr;
  reshade::api::device* device = nullptr;
  uint64_t xform_section_class_name = 0u;
#ifdef FATE_EXTRA_TRACY
  uint64_t ls_player_class_name = 0u;
  uint64_t flow_ls_player_class_name = 0u;
  uint64_t battle_ls_player_class_name = 0u;
#endif
  uint64_t tick_counter = 0u;
  bool last_smooth = false;
#ifdef FATE_EXTRA_TRACY
  bool last_loop = false;
#endif
  bool installed = false;
};
inline State state;

inline ObjectKey MakeObjectKey(const uint8_t* object) {
  int32_t index = 0;
  std::memcpy(&index, object + OBJECT_INDEX_OFFSET, sizeof(index));
  int32_t serial = 0;
  if (const uint8_t* const item = game_objects::GetItemByIndex(index); item != nullptr) {
    std::memcpy(&serial, item + ITEM_SERIAL_OFFSET, sizeof(serial));
  }
  return {.ptr = object, .index = index, .serial = serial};
}

inline void ApplySectionBuffers(const ObjectKey& key, PatchedSection* section, bool apply) {
  if (section == nullptr || section->applied == apply) return;
  if (!game_objects::IsAlive(key.ptr, key.index, key.serial)) return;
  for (const PatchedChannel& channel : section->channels) {
    const uint8_t* const channel_ptr = key.ptr + channel.offset;
    FloatKey* values_data = nullptr;
    int32_t values_num = 0;
    std::memcpy(&values_data, channel_ptr + CHANNEL_VALUES_DATA_OFFSET, sizeof(values_data));
    std::memcpy(&values_num, channel_ptr + CHANNEL_VALUES_NUM_OFFSET, sizeof(values_num));
    if (values_data != channel.values_data || values_num != channel.values_num) continue;
    const auto& source = (apply ? channel.smoothed : channel.original);
    std::memcpy(values_data, source.data(), source.size() * sizeof(FloatKey));
  }
  section->applied = apply;
}

#ifdef FATE_EXTRA_TRACY
inline void RestoreLoopedPlayers() {
  for (const auto& [ptr, entry] : state.looped_players) {
    const auto& [key, original_loop_count] = entry;
    if (!game_objects::IsAlive(key.ptr, key.index, 0)) continue;
    std::memcpy(
        const_cast<uint8_t*>(key.ptr) + LS_PLAYER_LOOP_COUNT_OFFSET,
        &original_loop_count,
        sizeof(original_loop_count));
  }
  state.looped_players.clear();
}
#endif

inline void __fastcall HookGetBonePose(
    const uint8_t* anim_sequence,
    uint8_t* out_animation_pose_data,
    const uint8_t* extraction_context,
    bool force_use_raw_data) {
  if (options::smooth_cutscenes == 0.f
      || anim_sequence == nullptr
      || out_animation_pose_data == nullptr
      || extraction_context == nullptr
      || force_use_raw_data) {
    state.get_bone_pose(anim_sequence, out_animation_pose_data, extraction_context, force_use_raw_data);
    return;
  }

  float seq_len = 0.f;
  int32_t num_frames = 0;
  uint8_t additive_type = 0u;
  std::memcpy(&seq_len, anim_sequence + ANIM_SEQ_LENGTH_OFFSET, sizeof(seq_len));
  std::memcpy(&num_frames, anim_sequence + ANIM_NUM_FRAMES_OFFSET, sizeof(num_frames));
  std::memcpy(&additive_type, anim_sequence + ANIM_ADDITIVE_TYPE_OFFSET, sizeof(additive_type));
  if (additive_type != 0u || num_frames < 20 || num_frames > 60000 || seq_len < 0.3f) {
    state.get_bone_pose(anim_sequence, out_animation_pose_data, extraction_context, force_use_raw_data);
    return;
  }

  const float fps = static_cast<float>(num_frames - 1) / seq_len;
  if (fps < 50.f || fps > 70.f) {
    state.get_bone_pose(anim_sequence, out_animation_pose_data, extraction_context, force_use_raw_data);
    return;
  }

  CompactPoseView* pose = nullptr;
  std::memcpy(&pose, out_animation_pose_data, sizeof(pose));
  if (pose == nullptr || pose->data == nullptr || pose->num <= 0 || pose->num > 2048) {
    state.get_bone_pose(anim_sequence, out_animation_pose_data, extraction_context, force_use_raw_data);
    return;
  }

  const ObjectKey key = MakeObjectKey(anim_sequence);
  bool cached = false;
  bool is_stepped = false;
  HoldSpan span{};
  float current_time = 0.f;
  std::memcpy(&current_time, extraction_context + EXTRACT_CTX_CURRENT_TIME_OFFSET, sizeof(current_time));
  const int32_t frame = std::clamp(
      static_cast<int32_t>(std::floor(current_time * fps)), 0, num_frames - 1);

  {
    std::shared_lock lock(state.anim_mutex);
    if (const auto it = state.anim_cache.find(key); it != state.anim_cache.end()) {
      const AnimHoldInfo& info = it->second;
      cached = true;
      is_stepped = info.is_stepped;
      if (is_stepped && static_cast<std::size_t>(frame) < info.spans.size()) {
        span = info.spans[static_cast<std::size_t>(frame)];
      }
    }
  }

  if (!cached) {
    thread_local std::vector<BoneTransform> probe_a;
    thread_local std::vector<BoneTransform> probe_b;
    const std::size_t bone_count = static_cast<std::size_t>(pose->num);
    probe_a.resize(bone_count);
    probe_b.resize(bone_count);

    const auto poses_equal = [](const BoneTransform* a, const BoneTransform* b, int32_t count) {
      int32_t moved = 0;
      for (int32_t i = 0; i < count; ++i) {
        const float dx = a[i].trans[0] - b[i].trans[0];
        const float dy = a[i].trans[1] - b[i].trans[1];
        const float dz = a[i].trans[2] - b[i].trans[2];
        const float trans_dist_sq = dx * dx + dy * dy + dz * dz;
        const float dot = a[i].rot[0] * b[i].rot[0]
                          + a[i].rot[1] * b[i].rot[1]
                          + a[i].rot[2] * b[i].rot[2]
                          + a[i].rot[3] * b[i].rot[3];
        if (trans_dist_sq > 0.01f || std::fabs(dot) < 0.999995f) {
          ++moved;
        }
      }
      return moved * 100 <= count * 2;
    };

    uint8_t probe_ctx[0x20];
    std::memcpy(probe_ctx, extraction_context, sizeof(probe_ctx));

    const int32_t probe_min = 1;
    const int32_t probe_max = num_frames - 3;
    int32_t same_pairs = 0;
    for (int32_t p = 0; p < 16; ++p) {
      const int32_t f = probe_min + static_cast<int32_t>(
          (static_cast<int64_t>(probe_max - probe_min) * p) / 15);
      const float t0 = static_cast<float>(f) / fps;
      const float t1 = static_cast<float>(f + 1) / fps;
      std::memcpy(probe_ctx + EXTRACT_CTX_CURRENT_TIME_OFFSET, &t0, sizeof(t0));
      state.get_bone_pose(anim_sequence, out_animation_pose_data, probe_ctx, false);
      std::memcpy(probe_a.data(), pose->data, bone_count * sizeof(BoneTransform));
      std::memcpy(probe_ctx + EXTRACT_CTX_CURRENT_TIME_OFFSET, &t1, sizeof(t1));
      state.get_bone_pose(anim_sequence, out_animation_pose_data, probe_ctx, false);
      std::memcpy(probe_b.data(), pose->data, bone_count * sizeof(BoneTransform));
      if (poses_equal(probe_a.data(), probe_b.data(), pose->num)) {
        ++same_pairs;
      }
    }

    AnimHoldInfo info{.is_stepped = false, .fps = fps, .num_frames = num_frames};
    int32_t span_frames = 0;
#ifdef FATE_EXTRA_TRACY
    int32_t r1 = 0;
    int32_t r2 = 0;
    int32_t r3 = 0;
    int32_t r4_6 = 0;
    int32_t r7p = 0;
#endif
    if (same_pairs >= 3) {
      info.spans.assign(static_cast<std::size_t>(num_frames), {});

#ifdef FATE_EXTRA_TRACY
      const auto count_run = [&](int32_t len) {
        if (len <= 1) {
          r1 += len;
        } else if (len == 2) {
          r2 += len;
        } else if (len == 3) {
          r3 += len;
        } else if (len <= 6) {
          r4_6 += len;
        } else {
          r7p += len;
        }
      };
#endif

      const float first_time = 0.f;
      std::memcpy(probe_ctx + EXTRACT_CTX_CURRENT_TIME_OFFSET, &first_time, sizeof(first_time));
      state.get_bone_pose(anim_sequence, out_animation_pose_data, probe_ctx, false);
      std::memcpy(probe_a.data(), pose->data, bone_count * sizeof(BoneTransform));

      int32_t run_start = 0;
      for (int32_t f = 1; f < num_frames; ++f) {
        const float sample_time = static_cast<float>(f) / fps;
        std::memcpy(probe_ctx + EXTRACT_CTX_CURRENT_TIME_OFFSET, &sample_time, sizeof(sample_time));
        state.get_bone_pose(anim_sequence, out_animation_pose_data, probe_ctx, false);
        std::memcpy(probe_b.data(), pose->data, bone_count * sizeof(BoneTransform));
        if (!poses_equal(probe_a.data(), probe_b.data(), pose->num)) {
          const int32_t run_len = f - run_start;
#ifdef FATE_EXTRA_TRACY
          count_run(run_len);
#endif
          if ((run_len >= 2 && run_len <= 6) && run_start + run_len < num_frames) {
            const HoldSpan fill{
                .start = static_cast<uint16_t>(run_start),
                .len = static_cast<uint8_t>(run_len),
            };
            for (int32_t k = run_start; k < run_start + run_len; ++k) {
              info.spans[static_cast<std::size_t>(k)] = fill;
            }
            span_frames += run_len;
          }
          run_start = f;
          probe_a.swap(probe_b);
        }
      }
#ifdef FATE_EXTRA_TRACY
      const int32_t tail_len = num_frames - run_start;
      count_run(tail_len);
#endif

      info.is_stepped = (span_frames >= 8 && span_frames * 100 >= num_frames * 15);
      if (!info.is_stepped) {
        info.spans.clear();
      }
    }

#ifdef FATE_EXTRA_TRACY
    if (info.is_stepped || same_pairs >= 3) {
      const std::string name = game_objects::ObjectName(anim_sequence);
      renodx::utils::log::i(
          "fate-extra smooth_cutscenes: probe ",
          name,
          " stepped=",
          (info.is_stepped ? 1 : 0),
          " same=",
          same_pairs,
          "/16 nf=",
          num_frames,
          " spans=",
          span_frames,
          " r1=",
          r1,
          " r2=",
          r2,
          " r3=",
          r3,
          " r4_6=",
          r4_6,
          " r7p=",
          r7p);
    }
#endif

    is_stepped = info.is_stepped;
    if (is_stepped && static_cast<std::size_t>(frame) < info.spans.size()) {
      span = info.spans[static_cast<std::size_t>(frame)];
    }

    std::unique_lock lock(state.anim_mutex);
    if (state.anim_cache.size() > 2048u) {
      std::erase_if(state.anim_cache, [](const auto& entry) {
        const auto& [cached_key, cached_info] = entry;
        return !game_objects::IsAlive(cached_key.ptr, cached_key.index, cached_key.serial);
      });
    }
    state.anim_cache.insert_or_assign(key, std::move(info));
  }

  if (!is_stepped
      || span.len < 2u
      || static_cast<int32_t>(span.start) + static_cast<int32_t>(span.len) >= num_frames) {
    state.get_bone_pose(anim_sequence, out_animation_pose_data, extraction_context, force_use_raw_data);
    return;
  }

  const float t0 = static_cast<float>(span.start) / fps;
  const float t1 = static_cast<float>(span.start + span.len) / fps;
  const float alpha = std::clamp((current_time - t0) / (t1 - t0), 0.f, 1.f);

  uint8_t ctx_a[0x20];
  uint8_t ctx_b[0x20];
  std::memcpy(ctx_a, extraction_context, sizeof(ctx_a));
  std::memcpy(ctx_b, extraction_context, sizeof(ctx_b));
  std::memcpy(ctx_a + EXTRACT_CTX_CURRENT_TIME_OFFSET, &t0, sizeof(t0));
  std::memcpy(ctx_b + EXTRACT_CTX_CURRENT_TIME_OFFSET, &t1, sizeof(t1));

  thread_local std::vector<BoneTransform> pose_b;
  const std::size_t bone_count = static_cast<std::size_t>(pose->num);
  pose_b.resize(bone_count);

  state.get_bone_pose(anim_sequence, out_animation_pose_data, ctx_b, false);
  std::memcpy(pose_b.data(), pose->data, bone_count * sizeof(BoneTransform));
  // Evaluate t0 last so curves and attributes remain at the current hold start frame.
  state.get_bone_pose(anim_sequence, out_animation_pose_data, ctx_a, false);

  const int32_t count = pose->num;
  for (int32_t b = 0; b < count; ++b) {
    BoneTransform& out_bone = pose->data[b];
    const BoneTransform& target_bone = pose_b[static_cast<std::size_t>(b)];
    const float dx = target_bone.trans[0] - out_bone.trans[0];
    const float dy = target_bone.trans[1] - out_bone.trans[1];
    const float dz = target_bone.trans[2] - out_bone.trans[2];
    const float trans_dist_sq = dx * dx + dy * dy + dz * dz;
    float dot = out_bone.rot[0] * target_bone.rot[0]
                + out_bone.rot[1] * target_bone.rot[1]
                + out_bone.rot[2] * target_bone.rot[2]
                + out_bone.rot[3] * target_bone.rot[3];
    if (trans_dist_sq > 90000.f || std::fabs(dot) < 0.5f) continue;

    for (int32_t axis = 0; axis < 3; ++axis) {
      out_bone.trans[axis] += (target_bone.trans[axis] - out_bone.trans[axis]) * alpha;
      out_bone.scale[axis] += (target_bone.scale[axis] - out_bone.scale[axis]) * alpha;
    }

    float sign = 1.f;
    if (dot < 0.f) {
      sign = -1.f;
    }
    const float rx = out_bone.rot[0] + (target_bone.rot[0] * sign - out_bone.rot[0]) * alpha;
    const float ry = out_bone.rot[1] + (target_bone.rot[1] * sign - out_bone.rot[1]) * alpha;
    const float rz = out_bone.rot[2] + (target_bone.rot[2] * sign - out_bone.rot[2]) * alpha;
    const float rw = out_bone.rot[3] + (target_bone.rot[3] * sign - out_bone.rot[3]) * alpha;
    const float len_sq = rx * rx + ry * ry + rz * rz + rw * rw;
    if (len_sq > 1e-12f) {
      const float inv_len = 1.f / std::sqrt(len_sq);
      out_bone.rot[0] = rx * inv_len;
      out_bone.rot[1] = ry * inv_len;
      out_bone.rot[2] = rz * inv_len;
      out_bone.rot[3] = rw * inv_len;
    }
  }
}

inline void OnGameTick() {
  if (!state.installed) return;
  ++state.tick_counter;

  const bool smooth_on = options::smooth_cutscenes != 0.f;
#ifdef FATE_EXTRA_TRACY
  const bool loop_on = options::loop_cutscene != 0.f;
#endif

  int32_t object_count = 0;
  if (game_objects::state.count_address != nullptr) {
    std::memcpy(&object_count, game_objects::state.count_address, sizeof(object_count));
  }

  if (smooth_on) {
    if (!state.last_smooth || (state.tick_counter % 60u) == 0u) {
      for (auto& [key, section] : state.sections) {
        if (!section.applied) {
          ApplySectionBuffers(key, &section, true);
        }
      }

      if (state.xform_section_class_name != 0u) {
        for (int32_t i = 0; i < object_count; ++i) {
          uint8_t* const item = game_objects::GetItemByIndex(i);
          if (item == nullptr) continue;
          uint8_t* object = nullptr;
          std::memcpy(&object, item, sizeof(object));
          if (object == nullptr) continue;
          int32_t flags = 0;
          std::memcpy(&flags, item + ITEM_FLAGS_OFFSET, sizeof(flags));
          if ((static_cast<uint32_t>(flags) & 0x30000000u) != 0u) continue;
          const uint8_t* class_ptr = nullptr;
          std::memcpy(&class_ptr, object + OBJECT_CLASS_OFFSET, sizeof(class_ptr));
          if (class_ptr == nullptr) continue;
          uint64_t class_name = 0u;
          std::memcpy(&class_name, class_ptr + OBJECT_NAME_OFFSET, sizeof(class_name));
          if (class_name != state.xform_section_class_name) continue;

          int32_t serial = 0;
          std::memcpy(&serial, item + ITEM_SERIAL_OFFSET, sizeof(serial));
          const ObjectKey key{.ptr = object, .index = i, .serial = serial};
          if (state.sections.contains(key)) continue;

          PatchedSection patched;
          for (std::size_t ch_idx = 0u; ch_idx < TRANSFORM_CHANNEL_OFFSETS.size(); ++ch_idx) {
            const uint32_t ch_offset = TRANSFORM_CHANNEL_OFFSETS[ch_idx];
            const bool is_rot = ch_idx >= 3u;
            const uint8_t* const channel_ptr = object + ch_offset;
            int32_t* times_data = nullptr;
            int32_t times_num = 0;
            FloatKey* values_data = nullptr;
            int32_t values_num = 0;
            std::memcpy(&times_data, channel_ptr + CHANNEL_TIMES_DATA_OFFSET, sizeof(times_data));
            std::memcpy(&times_num, channel_ptr + CHANNEL_TIMES_NUM_OFFSET, sizeof(times_num));
            std::memcpy(&values_data, channel_ptr + CHANNEL_VALUES_DATA_OFFSET, sizeof(values_data));
            std::memcpy(&values_num, channel_ptr + CHANNEL_VALUES_NUM_OFFSET, sizeof(values_num));
            if (times_num < 10
                || times_num > 5000
                || times_num != values_num
                || times_data == nullptr
                || values_data == nullptr) {
              continue;
            }

            int32_t dt_400_count = 0;
            int32_t const_keys = 0;
            int32_t sparse_const_keys = 0;
            int32_t dup_sawtooth = 0;
            for (int32_t k = 0; k < times_num; ++k) {
              const bool is_const = values_data[k].interp_mode == 1u;
              if (is_const) {
                ++const_keys;
              }
              if (k + 1 < times_num) {
                const int32_t dt = times_data[k + 1] - times_data[k];
                if (dt == EXPECTED_FRAME_STEP_TICKS) {
                  ++dt_400_count;
                }
                if (is_const && dt > 0 && dt <= EXPECTED_FRAME_STEP_TICKS * 4) {
                  ++sparse_const_keys;
                }
              }
              if (k >= 2
                  && times_data[k] == times_data[k - 1]
                  && (std::fabs(values_data[k].value - values_data[k - 2].value) < 1e-3f
                      || (k >= 3
                          && std::fabs(values_data[k].value - values_data[k - 3].value) < 1e-3f))
                  && std::fabs(values_data[k].value - values_data[k - 1].value) > 1e-4f) {
                ++dup_sawtooth;
              }
            }

            const bool is_dense_60hz = dt_400_count * 2 >= (times_num - 1);
            int32_t step_runs = 0;
            if (is_dense_60hz) {
              int32_t run_start = 0;
              while (run_start < times_num) {
                int32_t run_end = run_start + 1;
                while (run_end < times_num
                       && times_data[run_end] - times_data[run_end - 1] == EXPECTED_FRAME_STEP_TICKS
                       && std::fabs(values_data[run_end].value - values_data[run_start].value) < 1e-4f) {
                  ++run_end;
                }
                const int32_t run_len = run_end - run_start;
                if (run_len >= 2 && run_len <= 6) {
                  ++step_runs;
                }
                run_start = run_end;
              }
            }

            const bool qualifies_dense = is_dense_60hz && (step_runs >= 6 || const_keys * 2 >= times_num);
            const bool qualifies_sparse = const_keys >= 4 && sparse_const_keys >= 4;
            const bool qualifies_sawtooth = dup_sawtooth >= 10;
            if (!qualifies_dense && !qualifies_sparse && !qualifies_sawtooth) continue;

            PatchedChannel channel{
                .offset = ch_offset,
                .values_data = values_data,
                .values_num = values_num,
            };
            channel.original.assign(values_data, values_data + values_num);
            channel.smoothed = channel.original;

            const float max_jump = (is_rot ? 45.f : 250.f);
            bool modified = false;
            if (is_dense_60hz) {
              int32_t run_start = 0;
              while (run_start < times_num) {
                int32_t run_end = run_start + 1;
                while (run_end < times_num
                       && times_data[run_end] - times_data[run_end - 1] == EXPECTED_FRAME_STEP_TICKS
                       && std::fabs(channel.original[static_cast<std::size_t>(run_end)].value
                                    - channel.original[static_cast<std::size_t>(run_start)].value)
                              < 1e-4f) {
                  ++run_end;
                }
                const int32_t run_len = run_end - run_start;
                if ((run_len >= 2 && run_len <= 6)
                    && run_end < times_num
                    && times_data[run_end] - times_data[run_end - 1] == EXPECTED_FRAME_STEP_TICKS) {
                  const float v0 = channel.original[static_cast<std::size_t>(run_start)].value;
                  float delta = channel.original[static_cast<std::size_t>(run_end)].value - v0;
                  if (is_rot) {
                    delta = std::remainder(delta, 360.f);
                  }
                  if (std::fabs(delta) <= max_jump) {
                    for (int32_t k = run_start; k < run_end; ++k) {
                      const float frac = static_cast<float>(k - run_start) / static_cast<float>(run_len);
                      FloatKey& dst = channel.smoothed[static_cast<std::size_t>(k)];
                      const float new_value = v0 + delta * frac;
                      if (dst.value != new_value || dst.interp_mode != 0u) {
                        dst.value = new_value;
                        dst.interp_mode = 0u;
                        modified = true;
                      }
                    }
                  }
                }
                run_start = run_end;
              }
            }

            for (int32_t k = 0; k + 1 < times_num; ++k) {
              const std::size_t idx = static_cast<std::size_t>(k);
              if (channel.original[idx].interp_mode != 1u) continue;
              const int32_t dt = times_data[k + 1] - times_data[k];
              if (dt <= 0 || dt > EXPECTED_FRAME_STEP_TICKS * 4) continue;
              const float v0 = channel.original[idx].value;
              float delta = channel.original[idx + 1u].value - v0;
              if (is_rot) {
                delta = std::remainder(delta, 360.f);
              }
              if (std::fabs(delta) <= max_jump && channel.smoothed[idx].interp_mode != 0u) {
                channel.smoothed[idx].interp_mode = 0u;
                modified = true;
              }
            }

            if (qualifies_sawtooth) {
              for (int32_t k = 2; k < times_num; ++k) {
                if (times_data[k] == times_data[k - 1]
                    && (std::fabs(channel.original[static_cast<std::size_t>(k)].value
                                  - channel.original[static_cast<std::size_t>(k - 2)].value)
                            < 1e-3f
                        || (k >= 3
                            && std::fabs(channel.original[static_cast<std::size_t>(k)].value
                                         - channel.original[static_cast<std::size_t>(k - 3)].value)
                                   < 1e-3f))
                    && std::fabs(channel.original[static_cast<std::size_t>(k)].value
                                 - channel.original[static_cast<std::size_t>(k - 1)].value)
                           > 1e-4f) {
                  channel.smoothed[static_cast<std::size_t>(k)].value =
                      channel.original[static_cast<std::size_t>(k - 1)].value;
                  channel.smoothed[static_cast<std::size_t>(k)].interp_mode = 0u;
                  channel.smoothed[static_cast<std::size_t>(k - 1)].interp_mode = 0u;
                  modified = true;
                }
              }
            }

            if (modified) {
              patched.channels.push_back(std::move(channel));
            }
          }

          if (!patched.channels.empty()) {
            auto [inserted_it, inserted] = state.sections.emplace(key, std::move(patched));
            if (inserted) {
              ApplySectionBuffers(inserted_it->first, &inserted_it->second, true);
            }
          }
        }
      }

      std::erase_if(state.sections, [](const auto& entry) {
        const auto& [key, section] = entry;
        return !game_objects::IsAlive(key.ptr, key.index, key.serial);
      });
    }
  } else if (state.last_smooth) {
    for (auto& [key, section] : state.sections) {
      if (section.applied) {
        ApplySectionBuffers(key, &section, false);
      }
    }
  }
  state.last_smooth = smooth_on;

#ifdef FATE_EXTRA_TRACY
  if (loop_on) {
    if (!state.last_loop || (state.tick_counter % 15u) == 0u) {
      for (int32_t i = 0; i < object_count; ++i) {
        uint8_t* const item = game_objects::GetItemByIndex(i);
        if (item == nullptr) continue;
        uint8_t* object = nullptr;
        std::memcpy(&object, item, sizeof(object));
        if (object == nullptr) continue;
        int32_t flags = 0;
        std::memcpy(&flags, item + ITEM_FLAGS_OFFSET, sizeof(flags));
        if ((static_cast<uint32_t>(flags) & 0x30000000u) != 0u) continue;
        const uint8_t* class_ptr = nullptr;
        std::memcpy(&class_ptr, object + OBJECT_CLASS_OFFSET, sizeof(class_ptr));
        if (class_ptr == nullptr) continue;
        uint64_t class_name = 0u;
        std::memcpy(&class_name, class_ptr + OBJECT_NAME_OFFSET, sizeof(class_name));
        if (class_name == 0u
            || (class_name != state.ls_player_class_name
                && class_name != state.flow_ls_player_class_name
                && class_name != state.battle_ls_player_class_name)) {
          continue;
        }

        uint8_t status = 0u;
        std::memcpy(&status, object + LS_PLAYER_STATUS_OFFSET, sizeof(status));
        if (status != 1u) continue;
        const uint8_t* sequence = nullptr;
        std::memcpy(&sequence, object + LS_PLAYER_SEQUENCE_OFFSET, sizeof(sequence));
        if (sequence == nullptr) continue;
        const std::string seq_name = game_objects::ObjectName(sequence);
        if (seq_name.find("Idle") != std::string::npos
            || seq_name.find("idle") != std::string::npos) {
          continue;
        }

        int32_t serial = 0;
        std::memcpy(&serial, item + ITEM_SERIAL_OFFSET, sizeof(serial));
        const ObjectKey key{.ptr = object, .index = i, .serial = serial};
        if (const auto it = state.looped_players.find(object); it != state.looped_players.end()) {
          auto& [stored_ptr, entry] = *it;
          auto& [stored_key, original_loop_count] = entry;
          stored_key = key;
        } else {
          int32_t current_loop = 0;
          std::memcpy(&current_loop, object + LS_PLAYER_LOOP_COUNT_OFFSET, sizeof(current_loop));
          const int32_t original_loop_count = (current_loop == -1 ? 0 : current_loop);
          state.looped_players.emplace(object, std::pair{key, original_loop_count});
        }
        const int32_t infinite_loop = -1;
        std::memcpy(object + LS_PLAYER_LOOP_COUNT_OFFSET, &infinite_loop, sizeof(infinite_loop));
      }
    }
  } else if (state.last_loop) {
    RestoreLoopedPlayers();
  }
  state.last_loop = loop_on;
#endif
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  if (!game_objects::Initialize()) {
    renodx::utils::log::w(
        "fate-extra smooth_cutscenes: game objects unavailable; Smooth Cutscenes unavailable.");
    return;
  }

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra smooth_cutscenes: main module .text section is unavailable; "
          "Smooth Cutscenes unavailable.");
      return;
    }
    const uint8_t* const get_bone_pose =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_BONE_POSE_PATTERN);
    if (get_bone_pose == nullptr) {
      renodx::utils::log::w(
          "fate-extra smooth_cutscenes: GetBonePose pattern was not found; "
          "Smooth Cutscenes unavailable.");
      return;
    }
    state.get_bone_pose = reinterpret_cast<GetBonePoseFn>(const_cast<uint8_t*>(get_bone_pose));
    state.xform_section_class_name = game_objects::MakeName(L"MovieScene3DTransformSection");
#ifdef FATE_EXTRA_TRACY
    state.ls_player_class_name = game_objects::MakeName(L"LevelSequencePlayer");
    state.flow_ls_player_class_name = game_objects::MakeName(L"FlowLevelSequencePlayer");
    state.battle_ls_player_class_name = game_objects::MakeName(L"RecBattleCommandSequencePlayer");
#endif
  }

  if (state.get_bone_pose == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.get_bone_pose, &HookGetBonePose),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.get_bone_pose = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra smooth_cutscenes: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  for (auto& [key, section] : state.sections) {
    if (section.applied) {
      ApplySectionBuffers(key, &section, false);
    }
  }
#ifdef FATE_EXTRA_TRACY
  RestoreLoopedPlayers();
#endif
  try {
    if (state.get_bone_pose != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.get_bone_pose, &HookGetBonePose),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra smooth_cutscenes: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  {
    std::unique_lock lock(state.anim_mutex);
    state.anim_cache.clear();
  }
  state.sections.clear();
  state.tick_counter = 0u;
  state.last_smooth = false;
#ifdef FATE_EXTRA_TRACY
  state.last_loop = false;
#endif
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::smooth_cutscenes
