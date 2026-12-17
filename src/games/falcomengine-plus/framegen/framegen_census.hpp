#pragma once

// Frame generation discovery (M0). While the "Custom Shader Log" switch is on, writes one JSON snapshot of the game's
// swapchain, window, present thread, loaded graphics modules and the draws of one frame (the tonemap draw and the last
// draws before present). Diagnostic only: it never changes rendering.

#include <include/reshade.hpp>

#include <Windows.h>
#include <Psapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "../../../utils/path.hpp"
#include "../../../utils/state.hpp"

namespace falcom_framegen::census {

// The recorded frame starts on this present after the swapchain was created or resized, or after the switch was turned
// on, so loading screens and the first frames after a resize are not what gets recorded.
inline constexpr uint64_t SNAPSHOT_PRESENT = 300u;
// Draws kept from the end of the recorded frame: the final composite and the UI draws before it.
inline constexpr size_t LAST_DRAW_COUNT = 16u;
// Draws kept after the tonemap (everything between it and present): tells scene effects from UI for the HUD-less image.
inline constexpr size_t AFTER_TONEMAP_DRAW_LIMIT = 128u;
// Modules whose load paths decide the frame generation layout: ReShade as dxgi.dll or d3d11.dll, NGX and the frame
// generation runtimes. Every *.addon64 module (the HDR companion and other add-ons) is listed as well.
inline constexpr std::array<std::wstring_view, 10> MODULE_NAMES = {
    L"dxgi.dll", L"d3d11.dll", L"d3d12.dll", L"reshade64.dll", L"_nvngx.dll",
    L"nvngx_dlss.dll", L"nvngx_dlssd.dll", L"nvngx_dlssg.dll", L"sl.interposer.dll", L"amd_fidelityfx_loader_dx12.dll"};

struct DrawRecord {
  uint32_t draw_ordinal = 0u;
  uint32_t pixel_shader_hash = 0u;
  uint32_t vertex_or_index_count = 0u;
  uint64_t render_target = 0u;
  uint32_t render_target_format = 0u;
  uint32_t render_target_width = 0u;
  uint32_t render_target_height = 0u;
  uint64_t pixel_srv0 = 0u;
};

struct FrameRecords {
  uint32_t draw_count = 0u;
  bool tonemap_seen = false;
  DrawRecord tonemap_draw = {};
  std::array<DrawRecord, LAST_DRAW_COUNT> last_draws = {};
  size_t last_draw_next = 0u;
  std::vector<DrawRecord> after_tonemap;
};

struct State {
  std::shared_mutex mutex;
  bool log_enabled = false;
  bool written = false;
  uint64_t presents_since_arm = 0u;
  FrameRecords frame = {};
};

inline State g_census;
// The draw callbacks read only this outside the recorded frame.
inline std::atomic_bool g_recording{false};

struct PresentInputs {
  bool log_enabled = false;
  const char* game = "";
  uint64_t frame_index = 0u;
  uint32_t working_width = 0u;
  uint32_t working_height = 0u;
  std::string_view depth_dims;
  reshade::api::resource_view motion_view = {};
  bool rr_requested = false;
  bool rr_running = false;
  const char* rr_reason = "";
};

// Called from both draw events and from the tonemap hook. Bound state is read through ReShade before the census lock
// is taken (lock rule). The tonemap hook runs inside the tonemap's own draw event, so its ordinal can be off by one.
// Ordinals are command-recording order across all command lists, not GPU order.
inline void RecordDraw(reshade::api::command_list* cmd_list, uint32_t vertex_or_index_count, bool tonemap) {
  if (!g_recording.load(std::memory_order_relaxed)) return;
  renodx::utils::state::CommandListStateCache state_cache;
  DrawRecord record = {
      .pixel_shader_hash = renodx::utils::state::GetCurrentShaderHash(
          cmd_list, reshade::api::pipeline_stage::pixel_shader, &state_cache),
      .vertex_or_index_count = vertex_or_index_count,
  };
  auto* device = cmd_list->get_device();
  reshade::api::resource_view render_target_view = {};
  reshade::api::resource_view pixel_srv0 = {};
  if (device->get_api() == reshade::api::device_api::d3d11) {
    if (auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()); context != nullptr) {
      ID3D11RenderTargetView* rtv0 = nullptr;
      context->OMGetRenderTargets(1u, &rtv0, nullptr);
      if (rtv0 != nullptr) {
        render_target_view = {reinterpret_cast<uintptr_t>(rtv0)};
        rtv0->Release();
      }
      ID3D11ShaderResourceView* srv0 = nullptr;
      context->PSGetShaderResources(0u, 1u, &srv0);
      if (srv0 != nullptr) {
        pixel_srv0 = {reinterpret_cast<uintptr_t>(srv0)};
        srv0->Release();
      }
    }
  }
  if (render_target_view.handle != 0u) {
    const reshade::api::resource render_target = device->get_resource_from_view(render_target_view);
    const reshade::api::resource_desc render_target_desc = device->get_resource_desc(render_target);
    record.render_target = render_target.handle;
    record.render_target_format = static_cast<uint32_t>(render_target_desc.texture.format);
    record.render_target_width = render_target_desc.texture.width;
    record.render_target_height = render_target_desc.texture.height;
  }
  if (pixel_srv0.handle != 0u) {
    record.pixel_srv0 = device->get_resource_from_view(pixel_srv0).handle;
  }
  std::unique_lock lock(g_census.mutex);
  record.draw_ordinal = g_census.frame.draw_count;
  if (tonemap) {
    g_census.frame.tonemap_draw = record;
    g_census.frame.tonemap_seen = true;
    return;
  }
  g_census.frame.draw_count += 1u;
  g_census.frame.last_draws[g_census.frame.last_draw_next] = record;
  g_census.frame.last_draw_next = (g_census.frame.last_draw_next + 1u) % LAST_DRAW_COUNT;
  if (g_census.frame.tonemap_seen && g_census.frame.after_tonemap.size() < AFTER_TONEMAP_DRAW_LIMIT) {
    g_census.frame.after_tonemap.push_back(record);
  }
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t, uint32_t, uint32_t) {
  RecordDraw(cmd_list, vertex_count, false);
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t, uint32_t, int32_t, uint32_t) {
  RecordDraw(cmd_list, index_count, false);
  return false;
}

// A created or resized swapchain re-arms the snapshot, so each resolution and HDR mode the owner tests is recorded.
inline void OnInitSwapchain() {
  g_recording.store(false, std::memory_order_relaxed);
  std::unique_lock lock(g_census.mutex);
  g_census.presents_since_arm = 0u;
  g_census.written = false;
}

inline void OnPresent(reshade::api::swapchain* swapchain, const PresentInputs& inputs) {
  bool start_recording = false;
  std::optional<FrameRecords> snapshot;
  {
    std::unique_lock lock(g_census.mutex);
    if (inputs.log_enabled && !g_census.log_enabled) {
      g_census.presents_since_arm = 0u;
      g_census.written = false;
    }
    g_census.log_enabled = inputs.log_enabled;
    if (!inputs.log_enabled || g_census.written) {
      g_recording.store(false, std::memory_order_relaxed);
      return;
    }
    g_census.presents_since_arm += 1u;
    if (g_census.presents_since_arm == SNAPSHOT_PRESENT) {
      g_census.frame = {};
      start_recording = true;
    } else if (g_census.presents_since_arm == SNAPSHOT_PRESENT + 1u) {
      g_census.written = true;
      snapshot = g_census.frame;
    }
  }
  g_recording.store(start_recording, std::memory_order_relaxed);
  if (!snapshot.has_value()) return;

  auto* device = swapchain->get_device();
  std::vector<uint64_t> back_buffers;
  for (uint32_t index = 0u; index < swapchain->get_back_buffer_count(); ++index) {
    back_buffers.push_back(swapchain->get_back_buffer(index).handle);
  }
  const auto draw_json = [&](const DrawRecord& draw) {
    const bool is_back_buffer = std::ranges::find(back_buffers, draw.render_target) != back_buffers.end();
    return std::format(
        "{{\"ordinal\": {}, \"pixel_shader_hash\": \"0x{:08x}\", \"count\": {}, \"render_target\": \"0x{:x}\", "
        "\"render_target_is_back_buffer\": {}, \"format\": {}, \"width\": {}, \"height\": {}, \"pixel_srv0\": \"0x{:x}\"}}",
        draw.draw_ordinal, draw.pixel_shader_hash, draw.vertex_or_index_count, draw.render_target, is_back_buffer,
        draw.render_target_format, draw.render_target_width, draw.render_target_height, draw.pixel_srv0);
  };

  const reshade::api::resource_desc back_buffer_desc = device->get_resource_desc(swapchain->get_current_back_buffer());
  DXGI_SWAP_CHAIN_DESC1 native_desc = {};
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen_desc = {};
  Microsoft::WRL::ComPtr<IDXGISwapChain1> native_swapchain;
  HRESULT native_hr = reinterpret_cast<IUnknown*>(swapchain->get_native())->QueryInterface(IID_PPV_ARGS(native_swapchain.GetAddressOf()));
  if (SUCCEEDED(native_hr)) {
    native_hr = native_swapchain->GetDesc1(&native_desc);
  }
  if (SUCCEEDED(native_hr)) {
    native_hr = native_swapchain->GetFullscreenDesc(&fullscreen_desc);
  }

  const auto hwnd = static_cast<HWND>(swapchain->get_hwnd());
  RECT client_rect = {};
  GetClientRect(hwnd, &client_rect);
  const LONG_PTR window_style = GetWindowLongPtrW(hwnd, GWL_STYLE);
  const LONG_PTR window_ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  const DWORD window_thread = GetWindowThreadProcessId(hwnd, nullptr);

  const reshade::api::color_space color_space = swapchain->get_color_space();
  std::string_view color_space_name = "unknown";
  switch (color_space) {
    case reshade::api::color_space::srgb:      color_space_name = "srgb"; break;
    case reshade::api::color_space::scrgb:     color_space_name = "scrgb"; break;
    case reshade::api::color_space::hdr10_pq:  color_space_name = "hdr10_pq"; break;
    case reshade::api::color_space::hdr10_hlg: color_space_name = "hdr10_hlg"; break;
    default:                                   break;
  }

  std::string motion_json = "null";
  if (inputs.motion_view.handle != 0u) {
    const reshade::api::resource motion_resource = device->get_resource_from_view(inputs.motion_view);
    const reshade::api::resource_desc motion_desc = device->get_resource_desc(motion_resource);
    motion_json = std::format("{{\"format\": {}, \"width\": {}, \"height\": {}}}",
                              static_cast<uint32_t>(motion_desc.texture.format), motion_desc.texture.width, motion_desc.texture.height);
  }

  std::string modules_json;
  std::array<HMODULE, 1024> modules = {};
  DWORD modules_bytes = 0u;
  if (EnumProcessModules(GetCurrentProcess(), modules.data(), static_cast<DWORD>(sizeof(modules)), &modules_bytes) != FALSE) {
    const size_t module_count = std::min<size_t>(modules_bytes / sizeof(HMODULE), modules.size());
    for (size_t index = 0u; index < module_count; ++index) {
      std::array<wchar_t, 4096> module_path = {};
      const DWORD length = GetModuleFileNameW(modules[index], module_path.data(), static_cast<DWORD>(module_path.size()));
      if (length == 0u || length >= module_path.size()) continue;
      const std::filesystem::path path(std::wstring_view(module_path.data(), length));
      const std::wstring file_name = path.filename().wstring();
      const bool named = std::ranges::any_of(MODULE_NAMES, [&](std::wstring_view name) {
        return _wcsicmp(file_name.c_str(), name.data()) == 0;
      });
      const bool addon = _wcsicmp(path.extension().c_str(), L".addon64") == 0;
      if (!named && !addon) continue;
      const std::u8string path_utf8 = path.generic_u8string();
      if (!modules_json.empty()) {
        modules_json += ", ";
      }
      modules_json += std::format("\"{}\"", std::string_view(reinterpret_cast<const char*>(path_utf8.data()), path_utf8.size()));
    }
  }

  const FrameRecords& frame = *snapshot;
  const size_t used_draws = std::min<size_t>(frame.draw_count, LAST_DRAW_COUNT);
  std::string last_draws_json;
  for (size_t index = 0u; index < used_draws; ++index) {
    const DrawRecord& draw = frame.last_draws[(frame.last_draw_next + LAST_DRAW_COUNT - used_draws + index) % LAST_DRAW_COUNT];
    if (!last_draws_json.empty()) {
      last_draws_json += ", ";
    }
    last_draws_json += draw_json(draw);
  }
  const std::string tonemap_json = (frame.tonemap_seen ? draw_json(frame.tonemap_draw) : std::string("null"));
  std::string after_tonemap_json;
  for (const DrawRecord& draw : frame.after_tonemap) {
    if (!after_tonemap_json.empty()) {
      after_tonemap_json += ", ";
    }
    after_tonemap_json += draw_json(draw);
  }

  std::string text = "{\n";
  text += std::format("  \"schema\": 2,\n  \"game\": \"{}\",\n  \"frame_index\": {},\n", inputs.game, inputs.frame_index);
  text += std::format(
      "  \"swapchain\": {{\"reshade_back_buffer\": {{\"format\": {}, \"width\": {}, \"height\": {}}}, \"back_buffer_count\": {}, "
      "\"color_space\": \"{}\", \"color_space_value\": {},\n",
      static_cast<uint32_t>(back_buffer_desc.texture.format), back_buffer_desc.texture.width, back_buffer_desc.texture.height,
      back_buffers.size(), color_space_name, static_cast<uint32_t>(color_space));
  text += std::format(
      "    \"native_hr\": \"0x{:08x}\", \"native\": {{\"width\": {}, \"height\": {}, \"format\": {}, \"buffer_count\": {}, "
      "\"swap_effect\": {}, \"scaling\": {}, \"alpha_mode\": {}, \"flags\": \"0x{:x}\", \"windowed\": {}}}}},\n",
      static_cast<uint32_t>(native_hr), native_desc.Width, native_desc.Height, static_cast<uint32_t>(native_desc.Format),
      native_desc.BufferCount, static_cast<uint32_t>(native_desc.SwapEffect), static_cast<uint32_t>(native_desc.Scaling),
      static_cast<uint32_t>(native_desc.AlphaMode), native_desc.Flags, fullscreen_desc.Windowed != FALSE);
  text += std::format(
      "  \"window\": {{\"hwnd\": \"0x{:x}\", \"style\": \"0x{:x}\", \"ex_style\": \"0x{:x}\", \"client_width\": {}, "
      "\"client_height\": {}, \"window_thread\": {}, \"present_thread\": {}}},\n",
      reinterpret_cast<uintptr_t>(hwnd), static_cast<uint64_t>(window_style), static_cast<uint64_t>(window_ex_style),
      client_rect.right - client_rect.left, client_rect.bottom - client_rect.top, window_thread, GetCurrentThreadId());
  text += std::format("  \"render\": {{\"working_width\": {}, \"working_height\": {}, \"depth_dims\": \"{}\", \"motion_rtv4\": {}}},\n",
                      inputs.working_width, inputs.working_height, inputs.depth_dims, motion_json);
  text += std::format("  \"rr\": {{\"requested\": {}, \"running\": {}, \"reason\": \"{}\"}},\n",
                      inputs.rr_requested, inputs.rr_running, inputs.rr_reason);
  text += std::format("  \"frame\": {{\"draw_count\": {}, \"tonemap\": {}, \"last_draws\": [{}], \"after_tonemap\": [{}]}},\n",
                      frame.draw_count, tonemap_json, last_draws_json, after_tonemap_json);
  text += std::format("  \"modules\": [{}]\n}}\n", modules_json);

  const std::filesystem::path output_directory = renodx::utils::path::GetOutputPath() / "falcomengine-plus" / "framegen";
  std::error_code directory_error;
  std::filesystem::create_directories(output_directory, directory_error);
  renodx::utils::path::WriteTextFile(output_directory / "framegen_census.json", text);
  reshade::log::message(
      reshade::log::level::info,
      std::format("[framegen-census] wrote framegen_census.json game={} back_buffer_format={} color_space={} draws={} tonemap_ordinal={}",
                  inputs.game, static_cast<uint32_t>(back_buffer_desc.texture.format), color_space_name, frame.draw_count,
                  (frame.tonemap_seen ? static_cast<int64_t>(frame.tonemap_draw.draw_ordinal) : int64_t{-1}))
          .c_str());
}

}  // namespace falcom_framegen::census
