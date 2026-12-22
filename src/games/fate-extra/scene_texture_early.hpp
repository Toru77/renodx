#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "../../utils/settings.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::scene_texture_early {

using namespace std::string_view_literals;

struct Size {
  int32_t width = 0;
  int32_t height = 0;
};

struct FIntPoint {
  int32_t x = 0;
  int32_t y = 0;
};

struct Remembered {
  int32_t back_buffer_width = 0;
  int32_t back_buffer_height = 0;
  int32_t width = 0;
  int32_t height = 0;
};

using ComputeDesiredSize = FIntPoint* (__fastcall*)(void* scene_targets, FIntPoint* out, const void* view_family);

struct State {
  std::shared_mutex mutex;
  ComputeDesiredSize compute_desired_size = nullptr;
  reshade::api::device* device = nullptr;
  std::atomic<int32_t> largest_width{0};
  std::atomic<int32_t> largest_height{0};
  std::atomic<Size> back_buffer_size{};
  Remembered remembered = {};
  std::atomic<bool> config_dirty{false};
  std::string saved_config_value;
  bool installed = false;
};
inline State state;

inline constexpr const char* CONFIG_KEY = "SceneTextureSize";

inline constexpr std::array<int, 54> COMPUTE_DESIRED_SIZE_PATTERN = {
    0x40, 0x53, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x38, 0x49, 0x63, 0x40, 0x08, 0x4C, 0x8B, 0xF2, 0x48, 0x89, 0x6C,
    0x24, 0x58, 0x48, 0x8B, 0xD9, 0x48, 0x89, 0x74, 0x24, 0x60, 0x40, 0x32, 0xED, 0x4C, 0x89, 0x64, 0x24, 0x30,
    0x33, 0xF6, 0x4C, 0x89, 0x6C, 0x24, 0x28, 0x45, 0x32, 0xE4, 0x4C, 0x89, 0x7C, 0x24, 0x20, 0x4D, 0x8B, 0xE8,
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> COMPUTE_DESIRED_SIZE_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x172u, .bytes = "\x45\x89\x46\x04"sv},  // FIntPoint out y
    pattern_scan::ByteCheck{.offset = 0x176u, .bytes = "\x41\x89\x06"sv},  // FIntPoint out x
};

inline FIntPoint* __fastcall HookComputeDesiredSize(
    void* scene_targets, FIntPoint* out, const void* view_family) {
  FIntPoint* const result = state.compute_desired_size(scene_targets, out, view_family);
  if (options::size_scene_textures_early == 0.f || options::keep_scene_texture_size == 0.f) return result;
  if (out == nullptr) return result;
  const int32_t original_x = out->x;
  const int32_t original_y = out->y;
  const Size back_buffer = state.back_buffer_size.load(std::memory_order_acquire);

  int32_t new_x = original_x;
  int32_t new_y = original_y;
  {
    const std::shared_lock lock(state.mutex);
    if (back_buffer.width > 0 && back_buffer.height > 0
        && state.remembered.back_buffer_width == back_buffer.width
        && state.remembered.back_buffer_height == back_buffer.height) {
      new_x = std::max(new_x, state.remembered.width);
      new_y = std::max(new_y, state.remembered.height);
    }
  }
  if (new_x != original_x || new_y != original_y) {
    out->x = new_x;
    out->y = new_y;
#ifdef FATE_EXTRA_TRACY
    ZoneScopedN("Size scene textures early");
    if (TracyIsConnected) {
      const std::string text = std::format("{}x{} -> {}x{}", original_x, original_y, new_x, new_y);
      ZoneText(text.data(), text.size());
    }
#endif
  }

  int32_t learned_x = state.largest_width.load(std::memory_order_relaxed);
  while (learned_x < original_x) {
    if (state.largest_width.compare_exchange_weak(learned_x, original_x, std::memory_order_relaxed)) {
      learned_x = original_x;
      break;
    }
  }
  int32_t learned_y = state.largest_height.load(std::memory_order_relaxed);
  while (learned_y < original_y) {
    if (state.largest_height.compare_exchange_weak(learned_y, original_y, std::memory_order_relaxed)) {
      learned_y = original_y;
      break;
    }
  }

  if (back_buffer.width > 0 && back_buffer.height > 0) {
    bool need_save = false;
    {
      const std::shared_lock lock(state.mutex);
      const bool same_buffer = state.remembered.back_buffer_width == back_buffer.width
                               && state.remembered.back_buffer_height == back_buffer.height;
      const int32_t remembered_x = same_buffer ? state.remembered.width : 0;
      const int32_t remembered_y = same_buffer ? state.remembered.height : 0;
      need_save = learned_x > remembered_x || learned_y > remembered_y;
    }
    if (need_save) {
      {
        const std::unique_lock lock(state.mutex);
        state.remembered = {
            .back_buffer_width = back_buffer.width,
            .back_buffer_height = back_buffer.height,
            .width = learned_x,
            .height = learned_y,
        };
      }
      state.config_dirty.store(true, std::memory_order_release);
    }
  }
  return result;
}

inline void OnInitSwapchain(reshade::api::swapchain* swapchain, bool /*resize*/) {
  if (swapchain == nullptr) return;
  auto* const device = swapchain->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  const auto back_buffer = swapchain->get_current_back_buffer();
  if (back_buffer.handle == 0u) return;
  const auto desc = device->get_resource_desc(back_buffer);
  if (desc.texture.width == 0u || desc.texture.height == 0u) return;
  const Size new_back_buffer_size{
      .width = static_cast<int32_t>(desc.texture.width),
      .height = static_cast<int32_t>(desc.texture.height),
  };
  const Size old_back_buffer_size = state.back_buffer_size.load(std::memory_order_acquire);
  if (old_back_buffer_size.width == new_back_buffer_size.width
      && old_back_buffer_size.height == new_back_buffer_size.height) {
    return;
  }
  state.back_buffer_size.store(new_back_buffer_size, std::memory_order_release);
  state.largest_width.store(0, std::memory_order_relaxed);
  state.largest_height.store(0, std::memory_order_relaxed);
}

inline void OnPresent(
    reshade::api::command_queue* queue,
    reshade::api::swapchain* /*swapchain*/,
    const reshade::api::rect* /*source_rect*/,
    const reshade::api::rect* /*dest_rect*/,
    uint32_t /*dirty_rect_count*/,
    const reshade::api::rect* /*dirty_rects*/) {
  if (queue == nullptr || state.device == nullptr) return;
  if (queue->get_device() != state.device) return;
  if (!state.config_dirty.exchange(false, std::memory_order_acq_rel)) return;
  Remembered remembered = {};
  {
    const std::shared_lock lock(state.mutex);
    remembered = state.remembered;
  }
  if (remembered.width <= 0 || remembered.height <= 0
      || remembered.back_buffer_width <= 0 || remembered.back_buffer_height <= 0) {
    return;
  }
  const std::string value = std::format(
      "{}x{}={}x{}",
      remembered.back_buffer_width, remembered.back_buffer_height,
      remembered.width, remembered.height);
  if (value == state.saved_config_value) return;
  renodx::utils::settings::WriteGlobalString(CONFIG_KEY, value);
  state.saved_config_value = value;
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
          "fate-extra scene_texture_early: main module .text section is unavailable; Size Scene Textures Early unavailable.");
      return;
    }
    const uint8_t* const compute_desired_size =
        pattern_scan::FindUniquePattern(text.begin, text.size, COMPUTE_DESIRED_SIZE_PATTERN);
    if (compute_desired_size == nullptr) {
      renodx::utils::log::w(
          "fate-extra scene_texture_early: compute desired size pattern not found; Size Scene Textures Early unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, compute_desired_size, COMPUTE_DESIRED_SIZE_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra scene_texture_early: desired size fields do not match; Size Scene Textures Early unavailable.");
      return;
    }
    state.compute_desired_size =
        reinterpret_cast<ComputeDesiredSize>(const_cast<uint8_t*>(compute_desired_size));

    const std::string saved = renodx::utils::settings::ReadGlobalString(CONFIG_KEY);
    std::size_t position = 0u;
    const auto parse_dimension = [&](int32_t* value) {
      if (position >= saved.size()) return false;
      int32_t parsed = 0;
      const auto [next, error] = std::from_chars(
          saved.data() + position, saved.data() + saved.size(), parsed);
      if (error != std::errc{} || next == saved.data() + position || parsed <= 0) return false;
      position = static_cast<std::size_t>(next - saved.data());
      *value = parsed;
      return true;
    };
    const auto consume = [&](char expected) {
      if (position >= saved.size() || saved[position] != expected) return false;
      ++position;
      return true;
    };
    int32_t back_buffer_width = 0;
    int32_t back_buffer_height = 0;
    int32_t width = 0;
    int32_t height = 0;
    const bool valid = parse_dimension(&back_buffer_width) && consume('x')
                       && parse_dimension(&back_buffer_height) && consume('=')
                       && parse_dimension(&width) && consume('x') && parse_dimension(&height)
                       && position == saved.size();
    if (valid) {
      state.remembered = {
          .back_buffer_width = back_buffer_width,
          .back_buffer_height = back_buffer_height,
          .width = width,
          .height = height,
      };
      state.saved_config_value = saved;
    }
  }

  if (state.compute_desired_size == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.compute_desired_size, &HookComputeDesiredSize),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.compute_desired_size = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra scene_texture_early: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.compute_desired_size != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.compute_desired_size, &HookComputeDesiredSize),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra scene_texture_early: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::scene_texture_early
