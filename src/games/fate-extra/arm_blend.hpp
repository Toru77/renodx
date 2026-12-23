#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::arm_blend {

using namespace std::string_view_literals;

inline constexpr std::size_t MAX_ROLE_SAMPLES = 32;
inline constexpr int32_t MAX_ACTIVE_SAMPLES = 16;
inline constexpr int32_t MAX_BONE_STEPS = 64;
inline constexpr std::size_t MAX_BLEND_SPACE_SIZE = 0x400;
inline constexpr std::size_t BLEND_SPACE_INTERFACE_OFFSET = 0x80;
inline constexpr std::size_t BLEND_SPACE_PER_BONE_BLEND_OFFSET = 0xB0;
inline constexpr std::size_t BLEND_SPACE_SAMPLE_DATA_OFFSET = 0xC8;
inline constexpr std::size_t CLASS_SIZE_OFFSET = 0x58;
inline constexpr std::size_t PROPERTY_OFFSET_OFFSET = 0x4C;

enum class SampleRole : uint8_t {
  OTHER = 0,
  WALK = 1,
  RUN = 2,
};

struct BlendSampleData {
  int32_t sample_index = 0;
  uint32_t padding0 = 0;
  const uint8_t* animation = nullptr;
  float total_weight = 0.f;
  std::array<uint8_t, 0x1C> padding1{};
  float* per_bone_data = nullptr;
  int32_t per_bone_count = 0;
  int32_t per_bone_capacity = 0;
};
static_assert(sizeof(BlendSampleData) == 0x40u);

struct SampleArray {
  BlendSampleData* data = nullptr;
  int32_t count = 0;
  int32_t capacity = 0;
};
static_assert(sizeof(SampleArray) == 16u);

struct State {
  using PoseFn = void(__fastcall*)(const uint8_t* self, const SampleArray* samples, void* output);

  PoseFn pose = nullptr;
  reshade::api::device* device = nullptr;
  bool scanned = false;
  bool installed = false;
  bool warned = false;
  pattern_scan::MainModuleText text{};
  uintptr_t module_begin = 0u;
  uintptr_t module_end = 0u;
  std::atomic<const uint8_t*> blend_space{nullptr};
  std::atomic<float> strength{0.f};
  int32_t class_size = 0;
  uintptr_t run_node_begin = 0u;
  uintptr_t run_node_end = 0u;
  int32_t sample_count = 0;
  std::array<SampleRole, MAX_ROLE_SAMPLES> roles{};
  float arm_calm = 0.f;
  uint64_t left_arm = 0u;
  uint64_t right_arm = 0u;
};
inline State state;

inline constexpr std::array<int, 74> POSE_PATTERN = {
    0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x56, 0x48, 0x8D, 0xAC, 0x24, -1, -1, -1, -1, 0x48,
    0x81, 0xEC, -1, -1, -1, -1, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4,
    0x48, 0x89, 0x85, -1, -1, -1, -1, 0x49, 0x8B, 0xD8, 0x48, 0x89, 0x4C, 0x24, -1, 0x4C,
    0x8B, 0xF1, 0x48, 0x89, 0x5C, 0x24, -1, 0x49, 0x8B, 0xC8, 0x48, 0x89, 0x54, 0x24, -1, 0x48,
    0x8B, 0xF2, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0xCB,
};

inline constexpr std::array<pattern_scan::ByteCheck, 6> POSE_CHECKS = {{
    {.offset = 0x3F4u, .bytes = "\x41\x3B\x86\xD0\x00\x00\x00"sv},
    {.offset = 0x401u, .bytes = "\xF3\x0F\x10\x44\x39\x10"sv},
    {.offset = 0x40Eu, .bytes = "\x49\x8B\x96\xC8\x00\x00\x00"sv},
    {.offset = 0x53Fu, .bytes = "\x48\x83\xC7\x40"sv},
    {.offset = 0x59Du, .bytes = "\x41\x83\xBE\xB8\x00\x00\x00\x00"sv},
    {.offset = 0x6B1u, .bytes = "\x4D\x8D\x8E\x80\x00\x00\x00"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 6> PER_PART_CHECKS = {{
    {.offset = 0x26u, .bytes = "\x4D\x8B\xE1"sv},
    {.offset = 0xC4u, .bytes = "\x49\x8B\xCC\x4D\x8B\x0C\x24\x4D\x8B\x46\x10\x0F\xB7\x14\x03\x41\xFF\x11\x89\x06"sv},
    {.offset = 0x12Du, .bytes = "\x49\x8D\x5F\x70"sv},
    {.offset = 0x160u, .bytes = "\xF3\x0F\x10\x73\xE0"sv},
    {.offset = 0x19Bu, .bytes = "\x3B\x43\x08"sv},
    {.offset = 0x2BAu, .bytes = "\x48\x83\xC3\x40"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 4> INTERFACE_CHECKS = {{
    {.offset = 0x1Cu, .bytes = "\x49\x8B\xF8"sv},
    {.offset = 0x25u, .bytes = "\x39\x59\x38"sv},
    {.offset = 0x36u, .bytes = "\x48\x8D\x0C\x80"sv},
    {.offset = 0x3Au, .bytes = "\x48\x8B\x45\x30"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 2> INTERFACE_LOOKUP_CHECKS = {{
    {.offset = 0x0u, .bytes = "\x41\x3B\xD0"sv},
    {.offset = 0x5u,
     .bytes = "\x48\x8B\x41\x48\x4C\x8B\x48\x20\x48\x63\xC2\x48\x8D\x0C\x40\x41\x8B\x44\x89\x08"sv},
}};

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

inline void WarnUnavailable(const char* reason) {
  if (state.warned) return;
  state.warned = true;
  renodx::utils::log::w(
      "fate-extra arm_blend: ", reason,
      "; calmer arms unavailable, movement keeps working.");
}

inline int32_t __fastcall LookupArmBone(
    void*, int32_t mesh_bone_index, const uint8_t* bone_container) {
  if (bone_container == nullptr) return -1;
  const uint8_t* const reference_skeleton = ReadAt<const uint8_t*>(bone_container, 0x48u);
  if (reference_skeleton == nullptr) return -1;
  const uint8_t* const bones = ReadAt<const uint8_t*>(reference_skeleton, 0x20u);
  const int32_t bone_count = ReadAt<int32_t>(reference_skeleton, 0x28u);
  if (bones == nullptr) return -1;
  int32_t index = mesh_bone_index;
  for (int32_t step = 0; step < MAX_BONE_STEPS; ++step) {
    if (index < 0 || index >= bone_count) return -1;
    const uint8_t* const bone = bones + static_cast<std::size_t>(index) * 12u;
    uint64_t name = 0u;
    std::memcpy(&name, bone, sizeof(name));
    if (name == state.left_arm || name == state.right_arm) return 0;
    int32_t parent = 0;
    std::memcpy(&parent, bone + 8u, sizeof(parent));
    index = parent;
  }
  return -1;
}

using LookupArmBoneFn = int32_t(__fastcall*)(void*, int32_t, const uint8_t*);
inline const std::array<LookupArmBoneFn, 1> LOOKUP_TABLE = {&LookupArmBone};
inline const std::array<uint8_t, 0x14> ZERO_PER_BONE_ENTRY{};

inline void ClearTarget() {
  state.blend_space.store(nullptr, std::memory_order_release);
  state.strength.store(0.f, std::memory_order_release);
}

inline void SetStrength(float strength) {
  state.strength.store(strength, std::memory_order_release);
}

inline bool SetTarget(const uint8_t* blend_space, const uint8_t* blend_space_class,
                      const uint8_t* run_node_begin, const uint8_t* run_node_end,
                      const std::array<SampleRole, MAX_ROLE_SAMPLES>& roles,
                      int32_t sample_count, float arm_calm) {
  ClearTarget();
  if (!(arm_calm > 0.f)) return false;
  if (blend_space == nullptr || blend_space_class == nullptr || run_node_begin == nullptr
      || run_node_end <= run_node_begin || sample_count <= 0
      || sample_count > static_cast<int32_t>(MAX_ROLE_SAMPLES)) {
    WarnUnavailable("blend space target is invalid");
    return false;
  }
  if (state.pose == nullptr || state.text.status != pattern_scan::MainModuleTextStatus::OK
      || state.text.begin == nullptr || state.module_end <= state.module_begin) {
    WarnUnavailable("arm blend is not ready");
    return false;
  }
  const uint8_t* const interface_table =
      ReadAt<const uint8_t*>(blend_space, BLEND_SPACE_INTERFACE_OFFSET);
  const uintptr_t interface_table_address = reinterpret_cast<uintptr_t>(interface_table);
  if (interface_table == nullptr || interface_table_address < state.module_begin
      || interface_table_address >= state.module_end
      || state.module_end - interface_table_address < sizeof(void*)) {
    WarnUnavailable("interface table is outside the main module");
    return false;
  }
  const uint8_t* const lookup_slot = ReadAt<const uint8_t*>(interface_table, 0u);
  if (lookup_slot == nullptr
      || !pattern_scan::MatchesAll(state.text, lookup_slot, INTERFACE_CHECKS)) {
    WarnUnavailable("interface lookup checks do not match");
    return false;
  }
  const uint8_t* const lookup_target =
      pattern_scan::ResolveCall(state.text, lookup_slot + 0x7Du);
  if (lookup_target == nullptr
      || !pattern_scan::MatchesAll(state.text, lookup_target, INTERFACE_LOOKUP_CHECKS)) {
    WarnUnavailable("interface lookup target checks do not match");
    return false;
  }
  const uint8_t* const per_bone_blend_property = game_objects::FindProperty(
      blend_space_class, game_objects::MakeName(L"PerBoneBlend"));
  const uint8_t* const sample_data_property = game_objects::FindProperty(
      blend_space_class, game_objects::MakeName(L"SampleData"));
  if (per_bone_blend_property == nullptr || sample_data_property == nullptr
      || ReadAt<int32_t>(per_bone_blend_property, PROPERTY_OFFSET_OFFSET)
             != static_cast<int32_t>(BLEND_SPACE_PER_BONE_BLEND_OFFSET)
      || ReadAt<int32_t>(sample_data_property, PROPERTY_OFFSET_OFFSET)
             != static_cast<int32_t>(BLEND_SPACE_SAMPLE_DATA_OFFSET)) {
    WarnUnavailable("blend space properties do not match");
    return false;
  }
  const int32_t class_size = ReadAt<int32_t>(blend_space_class, CLASS_SIZE_OFFSET);
  if (class_size < 0xD8 || class_size > static_cast<int32_t>(MAX_BLEND_SPACE_SIZE)) {
    WarnUnavailable("blend space class size is out of range");
    return false;
  }
  if (ReadAt<int32_t>(blend_space, BLEND_SPACE_PER_BONE_BLEND_OFFSET + 8u) != 0) {
    WarnUnavailable("blend space has per-bone entries");
    return false;
  }
  const uint64_t left_arm = game_objects::MakeName(L"LeftArm");
  const uint64_t right_arm = game_objects::MakeName(L"RightArm");
  if (left_arm == 0u || right_arm == 0u) {
    WarnUnavailable("arm bone names are unavailable");
    return false;
  }
  state.class_size = class_size;
  state.run_node_begin = reinterpret_cast<uintptr_t>(run_node_begin);
  state.run_node_end = reinterpret_cast<uintptr_t>(run_node_end);
  state.sample_count = sample_count;
  state.roles = roles;
  state.arm_calm = arm_calm;
  state.left_arm = left_arm;
  state.right_arm = right_arm;
  state.strength.store(0.f, std::memory_order_release);
  state.blend_space.store(blend_space, std::memory_order_release);
  return true;
}

inline void __fastcall HookGetAnimationPose(
    const uint8_t* self, const SampleArray* samples, void* output) {
  const auto call_original = [&]() {
    state.pose(self, samples, output);
  };
  const uint8_t* const target = state.blend_space.load(std::memory_order_acquire);
  if (target == nullptr || target != self || samples == nullptr) {
    call_original();
    return;
  }
  const float strength = state.strength.load(std::memory_order_acquire);
  if (!(strength > 0.001f)) {
    call_original();
    return;
  }
  const uintptr_t samples_address = reinterpret_cast<uintptr_t>(samples);
  if (samples_address < state.run_node_begin || samples_address >= state.run_node_end) {
    call_original();
    return;
  }
  const int32_t count = samples->count;
  if (count < 2 || count > MAX_ACTIVE_SAMPLES || samples->data == nullptr) {
    call_original();
    return;
  }
  const int32_t role_count = state.sample_count;
  if (role_count <= 0 || role_count > static_cast<int32_t>(MAX_ROLE_SAMPLES)) {
    call_original();
    return;
  }
  float walk_weight = 0.f;
  float run_weight = 0.f;
  float total_weight = 0.f;
  for (int32_t i = 0; i < count; ++i) {
    const BlendSampleData& sample = samples->data[i];
    if (sample.sample_index < 0 || sample.sample_index >= role_count) {
      call_original();
      return;
    }
    const SampleRole role = state.roles[static_cast<std::size_t>(sample.sample_index)];
    const float weight = sample.total_weight;
    total_weight += weight;
    if (role == SampleRole::WALK) {
      walk_weight += weight;
    } else if (role == SampleRole::RUN) {
      run_weight += weight;
    }
  }
  if (!(walk_weight >= 0.001f) || !(run_weight >= 0.001f)) {
    call_original();
    return;
  }
  const float walk_share = walk_weight / total_weight;
  const float fade = std::clamp((walk_share - 0.1f) / 0.5f, 0.f, 1.f);
  const float cut = strength * state.arm_calm * fade;
  if (!(cut > 0.f)) {
    call_original();
    return;
  }
  std::array<BlendSampleData, MAX_ACTIVE_SAMPLES> local_samples{};
  std::array<float, MAX_ACTIVE_SAMPLES> arm_weights{};
  for (int32_t i = 0; i < count; ++i) {
    std::memcpy(&local_samples[static_cast<std::size_t>(i)], &samples->data[i],
                sizeof(BlendSampleData));
    const int32_t sample_index = samples->data[i].sample_index;
    const float weight = samples->data[i].total_weight;
    const SampleRole role = state.roles[static_cast<std::size_t>(sample_index)];
    float arm_weight = weight;
    if (role == SampleRole::RUN) {
      arm_weight = weight * (1.f - cut);
    } else if (role == SampleRole::WALK) {
      arm_weight = weight * (walk_weight + run_weight * cut) / walk_weight;
    }
    arm_weights[static_cast<std::size_t>(i)] = arm_weight;
    BlendSampleData& local = local_samples[static_cast<std::size_t>(i)];
    local.per_bone_data = &arm_weights[static_cast<std::size_t>(i)];
    local.per_bone_count = 1;
    local.per_bone_capacity = 1;
  }
  const SampleArray local_header{
      .data = local_samples.data(),
      .count = count,
      .capacity = count,
  };
  alignas(16) std::array<uint8_t, MAX_BLEND_SPACE_SIZE> blend_space_copy{};
  std::memcpy(blend_space_copy.data(), self, static_cast<std::size_t>(state.class_size));
  WriteAt<const void*>(blend_space_copy.data(), BLEND_SPACE_INTERFACE_OFFSET,
                       reinterpret_cast<const void*>(LOOKUP_TABLE.data()));
  WriteAt<const void*>(blend_space_copy.data(), BLEND_SPACE_PER_BONE_BLEND_OFFSET,
                       ZERO_PER_BONE_ENTRY.data());
  WriteAt<int32_t>(blend_space_copy.data(), BLEND_SPACE_PER_BONE_BLEND_OFFSET + 8u, 1);
  WriteAt<int32_t>(blend_space_copy.data(), BLEND_SPACE_PER_BONE_BLEND_OFFSET + 12u, 1);
  state.pose(blend_space_copy.data(), &local_header, output);
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;
  if (!state.scanned) {
    state.scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      WarnUnavailable("main module .text section is unavailable");
      return;
    }
    const HMODULE module = GetModuleHandleW(nullptr);
    if (module == nullptr) {
      WarnUnavailable("main module is unavailable");
      return;
    }
    const auto* const module_base = reinterpret_cast<const uint8_t*>(module);
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
      WarnUnavailable("main module headers are invalid");
      return;
    }
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE
        || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC
        || nt->OptionalHeader.SizeOfImage == 0u) {
      WarnUnavailable("main module headers are invalid");
      return;
    }
    const uint8_t* const match =
        pattern_scan::FindUniquePattern(text.begin, text.size, POSE_PATTERN);
    if (match == nullptr) {
      WarnUnavailable("blend space pose pattern was not found or is not unique");
      return;
    }
    if (!pattern_scan::MatchesAll(text, match, POSE_CHECKS)) {
      WarnUnavailable("blend space pose checks do not match");
      return;
    }
    const uint8_t* const per_part = pattern_scan::ResolveCall(text, match + 0x73Cu);
    if (per_part == nullptr || !pattern_scan::MatchesAll(text, per_part, PER_PART_CHECKS)) {
      WarnUnavailable("per-bone blend checks do not match");
      return;
    }
    state.pose = reinterpret_cast<State::PoseFn>(const_cast<uint8_t*>(match));
    state.text = text;
    state.module_begin = reinterpret_cast<uintptr_t>(module_base);
    state.module_end = state.module_begin + nt->OptionalHeader.SizeOfImage;
  }
  if (state.pose == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.pose, &HookGetAnimationPose),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.pose = nullptr;
    state.device = nullptr;
    WarnUnavailable(error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  ClearTarget();
  try {
    if (state.pose != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.pose, &HookGetAnimationPose),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra arm_blend: hook removal failed: ", error.what());
    return;
  }
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::arm_blend
