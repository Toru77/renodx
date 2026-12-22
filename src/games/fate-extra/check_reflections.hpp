#pragma once

#include <Windows.h>

#include <array>
#include <cfloat>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./skip_hidden_reflections.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::check_reflections {

using DrawReflection = void(__fastcall*)(
    void* command_list, uint8_t* main_renderer, void* reflection_renderer, uint8_t* proxy,
    void* target, void* target_texture, const float* plane, void* a8, void* a9, bool a10);
using IntersectBox = bool(__fastcall*)(const void* frustum, const float* origin, const float* extent);
using FindHistory = uint8_t*(__fastcall*)(void* history_map, uint32_t id, const uint32_t* id_pointer);
using GetBufferedFrames = int32_t(__fastcall*)();

struct Entry {
  uint32_t id = 0u;
  const void* view_state = nullptr;
  int32_t skipped = 0;
  bool done = false;
  bool used = false;
};

struct State {
  DrawReflection draw_reflection = nullptr;
  IntersectBox intersect_box = nullptr;
  FindHistory find_history = nullptr;
  GetBufferedFrames get_buffered_frames = nullptr;
  reshade::api::device* device = nullptr;
  std::array<Entry, 32> entries = {};
  std::size_t next_entry = 0u;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 32> DRAW_REFLECTION_PATTERN = {
    0x48, 0x8B, 0xC4, 0x4C, 0x89, 0x48, 0x20, 0x55, 0x48, 0x8D, 0xA8, 0x58, 0xFF, 0xFF, 0xFF, 0x48,
    0x81, 0xEC, 0xA0, 0x01, 0x00, 0x00, 0x48, 0x89, 0x58, 0x08, 0x49, 0x8B, 0xD9, 0x48, 0x89, 0x70,
};

inline constexpr std::size_t DRAW_REFLECTION_CHECK_SIZE = 0x2E3u;
inline constexpr intptr_t INTERSECT_BOX_TARGET_OFFSET = 0x3566020 - 0x24A4340;
inline constexpr intptr_t FIND_HISTORY_TARGET_OFFSET = 0x246D750 - 0x24A4340;
inline constexpr intptr_t GET_BUFFERED_FRAMES_TARGET_OFFSET = 0x25C0BB0 - 0x24A4340;

inline void __fastcall HookDrawReflection(
    void* command_list, uint8_t* main_renderer, void* reflection_renderer, uint8_t* proxy,
    void* target, void* target_texture, const float* plane, void* a8, void* a9, bool a10) {
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Draw reflection");
#endif
  const float* draw_plane = plane;
  float waiting_plane[4] = {};
  bool waiting = false;

  if (options::check_reflections_first != 0.f
      && main_renderer != nullptr
      && proxy != nullptr
      && plane != nullptr) {
    int32_t view_count = 0;
    std::memcpy(&view_count, main_renderer + 0xE8, sizeof(view_count));
    const uint8_t* view_array = nullptr;
    std::memcpy(&view_array, main_renderer + 0xE0, sizeof(view_array));

    float bounds[6];
    std::memcpy(bounds, proxy, sizeof(bounds));
    float origin[3];
    float extent[3];
    for (int i = 0; i < 3; ++i) {
      origin[i] = (bounds[i] + bounds[i + 3]) * 0.5f;
      extent[i] = (bounds[i + 3] - bounds[i]) * 0.5f;
    }
    uint32_t id = 0u;
    std::memcpy(&id, proxy + 0x74, sizeof(id));

    bool found_in_view = false;
    const void* first_view_state = nullptr;
    bool missing_view_state = false;
    if (view_array != nullptr) {
      for (int32_t i = 0; i < view_count; ++i) {
        const uint8_t* const view = view_array + static_cast<std::size_t>(i) * 0x6860u;
        float position[3];
        std::memcpy(position, view + 0x60C, sizeof(position));
        const float distance =
            plane[0] * position[0] + plane[1] * position[1] + plane[2] * position[2] - plane[3];
        if (!(distance > 0.f && state.intersect_box(view + 0xC20, origin, extent))) continue;
        found_in_view = true;
        const void* view_state = nullptr;
        std::memcpy(&view_state, view + 0x1740, sizeof(view_state));
        if (view_state == nullptr) {
          missing_view_state = true;
        } else if (first_view_state == nullptr) {
          first_view_state = view_state;
        }
      }
    }

    if (!found_in_view) {
      if (view_array != nullptr) {
        for (std::size_t i = 0u; i < state.entries.size(); ++i) {
          auto& entry = state.entries[i];
          if (!entry.used || entry.id != id) continue;
          for (int32_t view_index = 0; view_index < view_count; ++view_index) {
            const uint8_t* const view =
                view_array + static_cast<std::size_t>(view_index) * 0x6860u;
            const void* view_state = nullptr;
            std::memcpy(&view_state, view + 0x1740, sizeof(view_state));
            if (entry.view_state == view_state) {
              entry = {};
              break;
            }
          }
        }
      }
    } else if (!missing_view_state) {
      int32_t latency = 0;
      bool result_exists = false;
      bool valid = true;
      for (int32_t i = 0; i < view_count; ++i) {
        const uint8_t* const view = view_array + static_cast<std::size_t>(i) * 0x6860u;
        float position[3];
        std::memcpy(position, view + 0x60C, sizeof(position));
        const float distance =
            plane[0] * position[0] + plane[1] * position[1] + plane[2] * position[2] - plane[3];
        if (!(distance > 0.f && state.intersect_box(view + 0xC20, origin, extent))) continue;
        uint8_t* view_state = nullptr;
        std::memcpy(&view_state, view + 0x1740, sizeof(view_state));
        if (view_state == nullptr) {
          valid = false;
          break;
        }
        const int32_t current_latency = state.get_buffered_frames() + 1;
        if (current_latency < 1 || current_latency > 4) {
          valid = false;
          break;
        }
        if (latency == 0) latency = current_latency;
        int32_t counter = 0;
        std::memcpy(&counter, view_state + 0x2B4, sizeof(counter));
        const int32_t next = counter + 1;
        const int32_t index = next % current_latency;
        const uint8_t* const history = state.find_history(
            view_state + 0x368, id, reinterpret_cast<const uint32_t*>(proxy + 0x74));
        if (history == nullptr) continue;
        const std::size_t history_index =
            static_cast<std::size_t>(static_cast<uint32_t>(index));
        void* result = nullptr;
        std::memcpy(&result, history + history_index * 16u, sizeof(result));
        if (result == nullptr) continue;
        int32_t stamp = 0;
        std::memcpy(&stamp, history + 0x30u + history_index * 4u, sizeof(stamp));
        if (stamp == next - current_latency) {
          result_exists = true;
          break;
        }
      }

      if (valid) {
        std::size_t entry_index = state.entries.size();
        for (std::size_t i = 0u; i < state.entries.size(); ++i) {
          if (state.entries[i].used
              && state.entries[i].id == id
              && state.entries[i].view_state == first_view_state) {
            entry_index = i;
            break;
          }
        }
        if (entry_index == state.entries.size()) {
          for (std::size_t i = 0u; i < state.entries.size(); ++i) {
            if (!state.entries[i].used) {
              entry_index = i;
              break;
            }
          }
        }
        if (entry_index == state.entries.size()) {
          entry_index = state.next_entry % state.entries.size();
          state.next_entry = (entry_index + 1u) % state.entries.size();
        }
        auto& entry = state.entries[entry_index];
        if (!entry.used || entry.id != id || entry.view_state != first_view_state) {
          entry = {
              .id = id,
              .view_state = first_view_state,
              .skipped = 0,
              .done = false,
              .used = true,
          };
        }
        if (result_exists) {
          entry.done = true;
        } else if (entry.done || entry.skipped >= latency) {
          entry.done = true;
        } else {
          ++entry.skipped;
          std::memcpy(waiting_plane, plane, sizeof(waiting_plane));
          waiting_plane[3] = FLT_MAX;
          draw_plane = waiting_plane;
          waiting = true;
        }
      }
    }
  }

#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    if (waiting) {
      static constexpr char text[] = "waiting for visibility check";
      ZoneText(text, sizeof(text) - 1u);
    } else {
      static constexpr char text[] = "original";
      ZoneText(text, sizeof(text) - 1u);
    }
  }
#endif
  if (!waiting) {
    skip_hidden_reflections::current_proxy = proxy;
    skip_hidden_reflections::current_plane = draw_plane;
  }
  state.draw_reflection(
      command_list, main_renderer, reflection_renderer, proxy, target, target_texture,
      draw_plane, a8, a9, a10);
  skip_hidden_reflections::current_proxy = nullptr;
  skip_hidden_reflections::current_plane = nullptr;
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
          "fate-extra check_reflections: main module .text section is unavailable; Check Reflections First unavailable.");
      return;
    }
    const uint8_t* const draw_reflection =
        pattern_scan::FindUniquePattern(text.begin, text.size, DRAW_REFLECTION_PATTERN);
    if (draw_reflection == nullptr) {
      renodx::utils::log::w(
          "fate-extra check_reflections: reflection draw pattern was not found; Check Reflections First unavailable.");
      return;
    }
    const std::size_t offset = static_cast<std::size_t>(draw_reflection - text.begin);
    if (offset + DRAW_REFLECTION_CHECK_SIZE > text.size
        || std::memcmp(draw_reflection + 0xE8, "\x45\x39\xBE\xE8\x00\x00\x00", 7u) != 0
        || std::memcmp(draw_reflection + 0x181, "\x49\x8B\x86\xE0\x00\x00\x00", 7u) != 0
        || std::memcmp(draw_reflection + 0x18E, "\xF3\x0F\x10\x94\x03\x10\x06\x00\x00", 9u) != 0
        || std::memcmp(draw_reflection + 0x25D, "\x48\x81\xC3\x60\x68\x00\x00", 7u) != 0
        || std::memcmp(draw_reflection + 0x2A7, "\x49\x8B\x9C\x07\x40\x17\x00\x00", 8u) != 0
        || std::memcmp(draw_reflection + 0x2B8,
                       "\x41\x8B\x55\x74\x48\x8D\x8B\x68\x03\x00\x00\x4D\x8D\x45\x74", 15u) != 0
        || std::memcmp(draw_reflection + 0x2DC, "\x44\x8B\x83\xB4\x02\x00\x00", 7u) != 0) {
      renodx::utils::log::w(
          "fate-extra check_reflections: reflection draw checks do not match; Check Reflections First unavailable.");
      return;
    }
    const auto call_target_offset = [&](std::size_t call_offset) -> intptr_t {
      if (offset + call_offset + 5u > text.size || draw_reflection[call_offset] != 0xE8) return -1;
      int32_t displacement = 0;
      std::memcpy(&displacement, draw_reflection + call_offset + 1u, sizeof(displacement));
      const intptr_t target_offset =
          static_cast<intptr_t>(offset + call_offset + 5u) + displacement;
      if (target_offset < 0 || static_cast<std::size_t>(target_offset) >= text.size) return -1;
      return target_offset;
    };
    const intptr_t intersect_box_offset = call_target_offset(0x251u);
    const intptr_t find_history_offset = call_target_offset(0x2C7u);
    const intptr_t get_buffered_frames_offset = call_target_offset(0x2D7u);
    if (intersect_box_offset != static_cast<intptr_t>(offset) + INTERSECT_BOX_TARGET_OFFSET
        || find_history_offset != static_cast<intptr_t>(offset) + FIND_HISTORY_TARGET_OFFSET
        || get_buffered_frames_offset != static_cast<intptr_t>(offset) + GET_BUFFERED_FRAMES_TARGET_OFFSET) {
      renodx::utils::log::w(
          "fate-extra check_reflections: reflection draw calls do not match; Check Reflections First unavailable.");
      return;
    }
    state.draw_reflection = reinterpret_cast<DrawReflection>(const_cast<uint8_t*>(draw_reflection));
    state.intersect_box =
        reinterpret_cast<IntersectBox>(const_cast<uint8_t*>(text.begin + intersect_box_offset));
    state.find_history =
        reinterpret_cast<FindHistory>(const_cast<uint8_t*>(text.begin + find_history_offset));
    state.get_buffered_frames = reinterpret_cast<GetBufferedFrames>(
        const_cast<uint8_t*>(text.begin + get_buffered_frames_offset));
  }

  if (state.draw_reflection == nullptr || state.intersect_box == nullptr
      || state.find_history == nullptr || state.get_buffered_frames == nullptr) {
    return;
  }
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.draw_reflection, &HookDrawReflection),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.draw_reflection = nullptr;
    state.intersect_box = nullptr;
    state.find_history = nullptr;
    state.get_buffered_frames = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra check_reflections: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.draw_reflection != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.draw_reflection, &HookDrawReflection),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra check_reflections: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
  state.entries = {};
  state.next_entry = 0u;
}

}  // namespace fate_extra::check_reflections
