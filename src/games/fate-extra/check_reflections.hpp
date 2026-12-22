#pragma once

#include <Windows.h>

#include <array>
#include <cfloat>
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
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::check_reflections {

using namespace std::string_view_literals;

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
  const uint8_t* draw_reflection_function = nullptr;
  IntersectBox intersect_box = nullptr;
  FindHistory find_history = nullptr;
  GetBufferedFrames get_buffered_frames = nullptr;
  reshade::api::device* device = nullptr;
  std::array<Entry, 32> entries = {};
  std::size_t next_entry = 0u;
  bool installed = false;
};
inline State state;

inline const uint8_t* current_proxy = nullptr;
inline const float* current_plane = nullptr;

inline constexpr std::array<int, 32> DRAW_REFLECTION_PATTERN = {
    0x48, 0x8B, 0xC4, 0x4C, 0x89, 0x48, 0x20, 0x55, 0x48, 0x8D, 0xA8, 0x58, 0xFF, 0xFF, 0xFF, 0x48,
    0x81, 0xEC, 0xA0, 0x01, 0x00, 0x00, 0x48, 0x89, 0x58, 0x08, 0x49, 0x8B, 0xD9, 0x48, 0x89, 0x70,
};

inline constexpr std::array<pattern_scan::ByteCheck, 15> DRAW_REFLECTION_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0xCEu, .bytes = "\x0F\x10\x03"sv},
    pattern_scan::ByteCheck{.offset = 0xD4u, .bytes = "\xF2\x0F\x10\x4B\x10"sv},
    pattern_scan::ByteCheck{.offset = 0xE8u, .bytes = "\x45\x39\xBE\xE8\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x181u, .bytes = "\x49\x8B\x86\xE0\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x18Eu, .bytes = "\xF3\x0F\x10\x94\x03\x10\x06\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x19Du, .bytes = "\xF3\x0F\x59\x84\x03\x0C\x06\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x1A6u, .bytes = "\xF3\x0F\x10\x8C\x03\x14\x06\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x1BDu, .bytes = "\xF3\x41\x0F\x5C\x55\x0C"sv},
    pattern_scan::ByteCheck{.offset = 0x1D1u, .bytes = "\x48\x8D\x88\x20\x0C\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x25Du, .bytes = "\x48\x81\xC3\x60\x68\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x2A7u, .bytes = "\x49\x8B\x9C\x07\x40\x17\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x2B8u, .bytes = "\x41\x8B\x55\x74\x48\x8D\x8B\x68\x03\x00\x00\x4D\x8D\x45\x74"sv},
    pattern_scan::ByteCheck{.offset = 0x2DCu, .bytes = "\x44\x8B\x83\xB4\x02\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x2FEu, .bytes = "\x48\x8B\x14\xC8"sv},
    pattern_scan::ByteCheck{.offset = 0x30Au, .bytes = "\x46\x39\x44\x90\x30"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> INTERSECT_BOX_CHECKS = {
    pattern_scan::ByteCheck{
        .offset = 0u,
        .bytes = "\x48\x8B\xC4\x48\x81\xEC\x88\x00\x00\x00\xF3\x0F\x10\x52\x08\x44\x8B\x89\x10\x01\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> FIND_HISTORY_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x53u, .bytes = "\x48\x8D\x04\x89\x48\xC1\xE0\x04\x48\x03\xC2\x44\x39\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x63u, .bytes = "\x8B\x40\x48"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 3> GET_BUFFERED_FRAMES_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0u, .bytes = "\xB8\x03\x00\x00\x00\x39\x05"sv},
    pattern_scan::ByteCheck{.offset = 0xBu, .bytes = "\x0F\x4E\x05"sv},
    pattern_scan::ByteCheck{.offset = 0x12u, .bytes = "\xC3"sv},
};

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
    current_proxy = proxy;
    current_plane = draw_plane;
  }
  state.draw_reflection(
      command_list, main_renderer, reflection_renderer, proxy, target, target_texture,
      draw_plane, a8, a9, a10);
  current_proxy = nullptr;
  current_plane = nullptr;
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
    if (!pattern_scan::MatchesAll(text, draw_reflection, DRAW_REFLECTION_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra check_reflections: reflection draw checks do not match; Check Reflections First unavailable.");
      return;
    }
    const uint8_t* const intersect_box =
        pattern_scan::ResolveCall(text, draw_reflection + 0x251);
    const uint8_t* const find_history =
        pattern_scan::ResolveCall(text, draw_reflection + 0x2C7);
    const uint8_t* const get_buffered_frames =
        pattern_scan::ResolveCall(text, draw_reflection + 0x2D7);
    bool calls_match =
        pattern_scan::MatchesAll(text, intersect_box, INTERSECT_BOX_CHECKS)
        && pattern_scan::MatchesAll(text, find_history, FIND_HISTORY_CHECKS)
        && pattern_scan::MatchesAll(text, get_buffered_frames, GET_BUFFERED_FRAMES_CHECKS);
    if (calls_match) {
      const uint8_t* const buffered_frames_global =
          pattern_scan::ResolveRelative(get_buffered_frames + 7);
      calls_match = buffered_frames_global != nullptr
                    && buffered_frames_global
                           == pattern_scan::ResolveRelative(get_buffered_frames + 0xE);
    }
    if (!calls_match) {
      renodx::utils::log::w(
          "fate-extra check_reflections: reflection draw calls do not match; Check Reflections First unavailable.");
      return;
    }
    state.draw_reflection = reinterpret_cast<DrawReflection>(const_cast<uint8_t*>(draw_reflection));
    state.draw_reflection_function = draw_reflection;
    state.intersect_box = reinterpret_cast<IntersectBox>(const_cast<uint8_t*>(intersect_box));
    state.find_history = reinterpret_cast<FindHistory>(const_cast<uint8_t*>(find_history));
    state.get_buffered_frames =
        reinterpret_cast<GetBufferedFrames>(const_cast<uint8_t*>(get_buffered_frames));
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
