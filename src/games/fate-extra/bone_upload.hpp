#pragma once

#include <immintrin.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::bone_upload {

using namespace std::string_view_literals;

using CopyBones = void(__fastcall*)(float* bones, const float* reference_to_local, const uint16_t* bone_map, int32_t count);

struct State {
  CopyBones copy_bones = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 48> BONE_COPY_PATTERN = {
    0x48, 0x8B, 0x55, 0x50, 0x45, 0x8B, 0xCC, 0x4D, 0x8B, 0x45, 0x00, 0x48, 0x8B, 0xC8, 0x48, 0x8B,
    0x12, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0x48, 0x8D, 0x15, -1, -1, -1,
    -1, 0x4C, 0x8B, 0x03, 0x48, 0x8B, 0x01, 0xFF, 0x90, 0x40, 0x01, 0x00, 0x00};

inline constexpr std::array<pattern_scan::ByteCheck, 2> DISPATCHER_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0u, .bytes = "\x56\x57\x55\x53\x48\x83\xEC\x28"sv},
    pattern_scan::ByteCheck{.offset = 8u, .bytes = "\x44\x89\xCD\x4C\x89\xC7\x48\x89\xD3\x48\x89\xCE"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 4> COPY_BONES_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x10u, .bytes = "\x43\x0F\xB7\x04\x50"sv},
    pattern_scan::ByteCheck{.offset = 0x15u, .bytes = "\x48\xC1\xE0\x06"sv},
    pattern_scan::ByteCheck{.offset = 0x27u, .bytes = "\x0F\x10\x5C\x02\x30"sv},
    pattern_scan::ByteCheck{.offset = 0x59u, .bytes = "\x48\x83\xC1\x30"sv},
};

inline void __fastcall HookCopyBones(
    float* bones, const float* reference_to_local, const uint16_t* bone_map, int32_t count) {
  if (options::fast_bone_upload == 0.f) {
    state.copy_bones(bones, reference_to_local, bone_map, count);
    return;
  }
  for (int32_t i = 0; i < count; ++i) {
    const float* const matrix = reference_to_local + static_cast<std::size_t>(bone_map[i]) * 16u;
    __m128 row0 = _mm_loadu_ps(matrix);
    __m128 row1 = _mm_loadu_ps(matrix + 4);
    __m128 row2 = _mm_loadu_ps(matrix + 8);
    __m128 row3 = _mm_loadu_ps(matrix + 12);
    _MM_TRANSPOSE4_PS(row0, row1, row2, row3);
    float* const destination = bones + static_cast<std::size_t>(i) * 12u;
    _mm_storeu_ps(destination, row0);
    _mm_storeu_ps(destination + 4, row1);
    _mm_storeu_ps(destination + 8, row2);
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra bone_upload: main module .text section is unavailable; Fast Bone Upload unavailable.");
      return;
    }
    const uint8_t* const match = pattern_scan::FindUniquePattern(text.begin, text.size, BONE_COPY_PATTERN);
    if (match == nullptr) {
      renodx::utils::log::w("fate-extra bone_upload: UpdateBoneData_CopyBones pattern not found; Fast Bone Upload unavailable.");
      return;
    }
    const uint8_t* const dispatcher = pattern_scan::ResolveCall(text, match + 0x11);
    if (dispatcher == nullptr
        || !pattern_scan::MatchesAll(text, dispatcher, DISPATCHER_CHECKS)) {
      renodx::utils::log::w("fate-extra bone_upload: UpdateBoneData_CopyBones target is unavailable; Fast Bone Upload unavailable.");
      return;
    }
    const uint8_t* const copy_bones = pattern_scan::ResolveCall(text, dispatcher + 0x8C);
    if (copy_bones == nullptr
        || !pattern_scan::MatchesAll(text, copy_bones, COPY_BONES_CHECKS)) {
      renodx::utils::log::w("fate-extra bone_upload: copy bones checks do not match; Fast Bone Upload unavailable.");
      return;
    }
    state.copy_bones = reinterpret_cast<CopyBones>(const_cast<uint8_t*>(dispatcher));
  }

  if (state.copy_bones == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.copy_bones, &HookCopyBones),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.copy_bones = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra bone_upload: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.copy_bones != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.copy_bones, &HookCopyBones),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra bone_upload: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::bone_upload
