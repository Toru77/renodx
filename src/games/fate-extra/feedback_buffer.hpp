#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./scene_texture_early.hpp"

namespace fate_extra::feedback_buffer {

using namespace std::string_view_literals;

using CreateFeedbackBuffer = void(__fastcall*)(uint8_t* scene_targets, void* command_list);
using RenderHairShadowView = void(__fastcall*)(
    void* renderer, void* scene_renderer, void* command_list);

struct BufferRecord {
  void* buffer = nullptr;
  int32_t extent_x = 0;
  int32_t extent_y = 0;
};

struct State {
  std::mutex mutex;
  CreateFeedbackBuffer create_feedback_buffer = nullptr;
  RenderHairShadowView render_hair_shadow_view = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  std::unordered_map<uint64_t, BufferRecord> buffers;
};
inline State state;

inline thread_local bool in_hair_shadow_view = false;

inline constexpr std::array<int, 16> CREATE_FEEDBACK_BUFFER_PATTERN = {
    0x40, 0x55, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1,
};

inline constexpr std::array<int, 25> RENDER_HAIR_SHADOW_VIEW_PATTERN = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41,
    0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0xA8, 0x88, 0xFA, 0xFF, 0xFF,
};

inline constexpr std::array<pattern_scan::ByteCheck, 4> CREATE_FEEDBACK_BUFFER_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x42u, .bytes = "\x48\x8B\x9D\xB8\x01\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x176u, .bytes = "\x48\x8D\x8D\x78\x01\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x19Bu, .bytes = "\x4C\x8B\x8D\x78\x01\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x1B9u, .bytes = "\x48\x81\xC5\x80\x01\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> COMPUTE_DESIRED_SIZE_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x290u, .bytes = "\x8B\x83\xBC\x01\x00\x00"sv},
};

inline void __fastcall HookRenderHairShadowView(
    void* renderer, void* scene_renderer, void* command_list) {
  const bool previous = in_hair_shadow_view;
  in_hair_shadow_view = true;
  state.render_hair_shadow_view(renderer, scene_renderer, command_list);
  in_hair_shadow_view = previous;
}

inline void __fastcall HookCreateFeedbackBuffer(uint8_t* scene_targets, void* command_list) {
  bool reuse = false;
  if (options::reuse_feedback_buffer != 0.f && in_hair_shadow_view && scene_targets != nullptr) {
    void* buffer = nullptr;
    void* uav = nullptr;
    int32_t extent_x = 0;
    int32_t extent_y = 0;
    std::memcpy(&buffer, scene_targets + 0x178, sizeof(buffer));
    std::memcpy(&uav, scene_targets + 0x180, sizeof(uav));
    std::memcpy(&extent_x, scene_targets + 0x1B8, sizeof(extent_x));
    std::memcpy(&extent_y, scene_targets + 0x1BC, sizeof(extent_y));
    if (buffer != nullptr && uav != nullptr) {
      const std::unique_lock lock(state.mutex);
      const auto it = state.buffers.find(reinterpret_cast<uint64_t>(scene_targets));
      if (it != state.buffers.end() && it->second.buffer == buffer
          && it->second.extent_x == extent_x && it->second.extent_y == extent_y) {
        reuse = true;
      }
    }
  }
  if (!reuse) {
    state.create_feedback_buffer(scene_targets, command_list);
    if (scene_targets != nullptr) {
      BufferRecord record = {};
      std::memcpy(&record.buffer, scene_targets + 0x178, sizeof(record.buffer));
      std::memcpy(&record.extent_x, scene_targets + 0x1B8, sizeof(record.extent_x));
      std::memcpy(&record.extent_y, scene_targets + 0x1BC, sizeof(record.extent_y));
      const std::unique_lock lock(state.mutex);
      state.buffers[reinterpret_cast<uint64_t>(scene_targets)] = record;
      if (state.buffers.size() > 65536u) {
        state.buffers.clear();
      }
    }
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
      renodx::utils::log::w(
          "fate-extra feedback_buffer: main module .text section is unavailable; Reuse Feedback Buffer unavailable.");
      return;
    }
    const uint8_t* const create_feedback_buffer =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_FEEDBACK_BUFFER_PATTERN);
    const uint8_t* const render_hair_shadow_view =
        pattern_scan::FindUniquePattern(text.begin, text.size, RENDER_HAIR_SHADOW_VIEW_PATTERN);
    if (create_feedback_buffer == nullptr || render_hair_shadow_view == nullptr) {
      renodx::utils::log::w(
          "fate-extra feedback_buffer: one or more patterns were not found; Reuse Feedback Buffer unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, create_feedback_buffer, CREATE_FEEDBACK_BUFFER_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra feedback_buffer: create feedback buffer checks do not match; Reuse Feedback Buffer unavailable.");
      return;
    }
    const uint8_t* const compute_desired_size = pattern_scan::FindUniquePattern(
        text.begin, text.size, scene_texture_early::COMPUTE_DESIRED_SIZE_PATTERN);
    if (!pattern_scan::MatchesAll(text, compute_desired_size, COMPUTE_DESIRED_SIZE_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra feedback_buffer: compute desired size checks do not match; Reuse Feedback Buffer unavailable.");
      return;
    }
    state.create_feedback_buffer =
        reinterpret_cast<CreateFeedbackBuffer>(const_cast<uint8_t*>(create_feedback_buffer));
    state.render_hair_shadow_view =
        reinterpret_cast<RenderHairShadowView>(const_cast<uint8_t*>(render_hair_shadow_view));
  }

  if (state.create_feedback_buffer == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.create_feedback_buffer, &HookCreateFeedbackBuffer),
        renodx::utils::detour::Function(&state.render_hair_shadow_view, &HookRenderHairShadowView),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.create_feedback_buffer = nullptr;
    state.render_hair_shadow_view = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra feedback_buffer: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.create_feedback_buffer != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.create_feedback_buffer, &HookCreateFeedbackBuffer),
          renodx::utils::detour::Function(&state.render_hair_shadow_view, &HookRenderHairShadowView),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra feedback_buffer: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
  const std::unique_lock lock(state.mutex);
  state.buffers.clear();
}

}  // namespace fate_extra::feedback_buffer
