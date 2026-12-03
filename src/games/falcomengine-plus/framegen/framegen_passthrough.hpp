#pragma once

// Frame generation M2: pass-through presenter (layout A). Presents the game's final frame, after ReShade's effects and
// overlay, through the add-on's own D3D12 flip swapchain on a disabled child window over the game's client area, fed by
// a shared texture and fence. Off by default. Frame generation (M4-M6) builds on this swapchain.

#include <include/reshade.hpp>

#include <Windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <memory>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include "../../../utils/directx.hpp"
#include "./framegen_presenter.hpp"
#include "./framegen_camera.hpp"
#include "./framegen_runtime.hpp"
#include "./framegen_mfg.hpp"
#include "./nvidia/streamline/include/sl_dlss_g.h"
#include "./nvidia/streamline/include/sl_pcl.h"
#include "./nvidia/streamline/include/sl_reflex.h"
#include "./amd/ffx/api/include/dx12/ffx_api_dx12.h"
#include "./amd/ffx/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h"
#include <embed/framegen_difference.h>
#include <embed/framegen_ui_layer.h>

namespace falcom_framegen::passthrough {

inline constexpr wchar_t CHILD_WINDOW_CLASS[] = L"FalcomFramegenPresenter";

inline float g_framegen_mode = 0.f;  // 0 = off, 1 = presenter only (test), 2 = DLSS Frame Generation, 3 = FSR Frame Generation

// DLSS Frame Generation runs only on RTX 40/50; the mode combo and the setup paths use this classification.
enum class GpuKind : uint32_t {
  UNKNOWN = 0u,
  NVIDIA_DLSSG = 1u,
  NVIDIA_OTHER = 2u,
  AMD = 3u,
  OTHER = 4u,
};

inline std::atomic<uint32_t> g_gpu_kind = static_cast<uint32_t>(GpuKind::UNKNOWN);

// Before detection the adapter is trusted so an existing DLSS selection is not torn down on the first frame.
inline bool GpuAllowsDlssg() {
  const auto kind = static_cast<GpuKind>(g_gpu_kind.load(std::memory_order_relaxed));
  return kind == GpuKind::UNKNOWN || kind == GpuKind::NVIDIA_DLSSG;
}

inline const char* GpuKindName(GpuKind kind) {
  switch (kind) {
    case GpuKind::UNKNOWN:      return "unknown";
    case GpuKind::NVIDIA_DLSSG: return "nvidia-dlssg";
    case GpuKind::NVIDIA_OTHER: return "nvidia-other";
    case GpuKind::AMD:          return "amd";
    case GpuKind::OTHER:        return "other";
  }
  return "unknown";
}

inline bool DlssgRequested() { return g_framegen_mode >= 1.5f && g_framegen_mode < 2.5f && GpuAllowsDlssg(); }
inline bool FsrfgRequested() { return g_framegen_mode >= 2.5f; }

inline float g_framegen_debug = 0.f;  // "Frame generation debug log": draw trace and periodic summaries for the report

// Recent frame generation events, for the report and ReShade.log. Leaf lock: taken last, never while waiting for another.
struct LogRing {
  std::shared_mutex mutex;
  std::array<std::string, 128> lines;
  size_t next = 0u;
  size_t count = 0u;
};

inline LogRing g_log_ring;

inline void NoteLog(const std::string& line, reshade::log::level level = reshade::log::level::info) {
  reshade::log::message(level, ("[Falcom Engine+] [framegen] " + line).c_str());
  const std::unique_lock lock(g_log_ring.mutex);
  g_log_ring.lines[g_log_ring.next] = std::format("{} {}", GetTickCount64(), line);
  g_log_ring.next = (g_log_ring.next + 1u) % g_log_ring.lines.size();
  g_log_ring.count = std::min(g_log_ring.count + 1u, g_log_ring.lines.size());
}

// Streamline warnings and errors go to ReShade's log; info lines are dropped.
inline void OnStreamlineLog(sl::LogType type, const char* message) {
  if (type == sl::LogType::eInfo || message == nullptr) return;
  NoteLog(std::format("[streamline] {}", message),
          (type == sl::LogType::eError ? reshade::log::level::error : reshade::log::level::warning));
}

// Classifies the game's adapter once, from its D3D11 device, before any frame generation setup and outside the state
// mutex. XeSS/Intel and other vendors are OTHER; only NVIDIA RTX 40/50 (Ada or newer) may run DLSS-G.
inline void DetectGpuKindOnce(reshade::api::device* device) {
  static std::atomic<bool> detected = false;
  if (detected.load(std::memory_order_relaxed)) return;
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* const d3d11_device = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (d3d11_device == nullptr) return;
  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter1;
  DXGI_ADAPTER_DESC1 desc = {};
  if (FAILED(d3d11_device->QueryInterface(IID_PPV_ARGS(dxgi_device.GetAddressOf())))
      || FAILED(dxgi_device->GetAdapter(adapter.GetAddressOf()))
      || FAILED(adapter->QueryInterface(IID_PPV_ARGS(adapter1.GetAddressOf()))) || FAILED(adapter1->GetDesc1(&desc))) {
    return;
  }
  uint32_t architecture = 0u;
  GpuKind kind = GpuKind::OTHER;
  switch (desc.VendorId) {
    case 0x10DEu:
      architecture = mfg::AdapterArchitecture(desc.AdapterLuid);
      kind = (architecture >= mfg::ARCHITECTURE_ADA ? GpuKind::NVIDIA_DLSSG : GpuKind::NVIDIA_OTHER);
      break;
    case 0x1002u:
      kind = GpuKind::AMD;
      break;
    default:
      break;
  }
  g_gpu_kind.store(static_cast<uint32_t>(kind), std::memory_order_relaxed);
  detected.store(true, std::memory_order_relaxed);
  NoteLog(std::format("gpu kind={} vendor=0x{:04x} architecture=0x{:x}", GpuKindName(kind), desc.VendorId,
                      architecture));
}

inline float g_dlssg_multiplier = 0.f;  // 0..4 = 2x..6x, 5 = Dynamic
// Dynamic MFG's target frame rate (DLSSGOptions::dynamicTargetFrameRate); 0 = the display's refresh rate.
inline float g_dlssg_dynamic_target = 0.f;
inline float g_presenter_vsync = 0.f;
inline float g_presenter_view = 0.f;
// Depth, motion, the scene copy and the HUD-less replay are needed by a frame generation backend or the HUD-less view;
// "Presenter only" with the Frame view skips them.
inline bool InputsRequested() { return DlssgRequested() || FsrfgRequested() || g_presenter_view >= 0.5f; }
// HUD-less input for frame generation (debug A/B of its cost); the HUD-less view always needs it.
inline float g_hudless_input = 1.f;
inline bool HudlessRequested() { return g_hudless_input >= 0.5f || g_presenter_view >= 0.5f; }
// M16: how the HUD-less image is made. Copy (default) = the M10 copy before the HUD plus the replay at present (A/B and
// fallback). Direct = the final pass recorded at the previous frame's final draw, replayed on its t0 before the frame's
// first HUD draw (no 1440p scene copy).
inline float g_hudless_direct = 0.f;

// The ReShade overlay is drawn into the frame, never into the HUD-less image: the HUD-less view is shown only while the
// overlay is closed, so opening it always shows the frame with the menu.
inline std::atomic<bool> g_overlay_open{false};

inline bool OnReShadeOpenOverlay(reshade::api::effect_runtime* /*runtime*/, bool open, reshade::api::input_source /*source*/) {
  g_overlay_open.store(open, std::memory_order_relaxed);
  return false;
}

// Which of the game's motion varyings is the previous position is unproven (motion_blur_common.hlsli says prev - cur,
// addon.cpp's motion notes and the motion blur Camera Direction default say cur - prev). Reversed flips both backends.
inline float g_motion_reversed = 0.f;
inline float MotionSign() { return g_motion_reversed >= 0.5f ? -1.f : 1.f; }

// Whether the game's motion vectors carry the frame's jitter. The writers add a jitter term (Sora +jitterDiff_g c79,
// Kai -motionJitterOffset_g c93) whose sign convention is unproven; DLSS-G and FSR are told the same thing.
inline float g_motion_jittered = 1.f;

// DLSS-G UI recomposition: DLSS-G interpolates the HUD-less scene and recomposes the UI layer (S2) instead of generating
// UI pixels itself (sl_dlss_g.h DLSSGOptions::enableUserInterfaceRecomposition). Off = HUD-less input only (M12 behaviour).
inline float g_dlssg_ui_recomposition = 1.f;

// M10/M11: the game's own swapchain is covered by the presenter window. For every frame the presenter showed, its DXGI
// Present is skipped: ReShade's present events, effects and overlay already ran before it, so only one swapchain presents.
// Only the game's swapchain object is redirected, through its own copy of its vtable: DXGI's shared swapchain vtable
// stays untouched, because overlays (the Steam overlay) hook every new swapchain by patching the function its Present
// slot points to, and a patched shared slot made them hook our function and crash (M10, Sora 2nd).
inline float g_skip_game_present = 1.f;
// M15: how a frame waits for the presenter to release the shared set it is about to overwrite. CPU (default): the present
// thread waits on the presenter's frame fence, so the D3D11 queue never carries a cross-device wait (Windows' scheduler
// resolves those between the two devices; M14 measured +1.0 ms per frame where the wait sits). GPU: the M12 D3D11 Wait.
inline float g_slot_wait_gpu = 0.f;
// M16 (experimental): FSR FG on async compute (FFX_FRAMEGENERATION_ENABLE_ASYNC_WORKLOAD_SUPPORT + allowAsyncWorkloads).
// The FFX swapchain owns any async queue it uses; toggling rebuilds the FSR swapchain and FG context (FFX stays loaded).
inline float g_fsr_async = 0.f;
inline std::atomic<void*> g_skip_present_of{nullptr};
inline std::atomic<HRESULT> g_skipped_present_result{S_OK};
inline std::atomic<uint64_t> g_game_presents_skipped{0u};
using NativePresent = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using NativePresent1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
inline NativePresent g_native_present = nullptr;
inline NativePresent1 g_native_present1 = nullptr;
// DXGI's swapchain vtable has 47 entries (10.0.26100); the copy covers it with room to spare.
inline constexpr size_t GAME_VTABLE_COPY_SIZE = 64u;
// Copies handed to game swapchain objects; never freed (an object may outlive the frame that redirected it).
inline std::vector<std::unique_ptr<std::array<void*, GAME_VTABLE_COPY_SIZE>>> g_game_vtables;

// Consumes this frame's skip when it names swapchain; test presents always pass through.
inline bool SkipGamePresent(void* swapchain, UINT flags) {
  if ((flags & DXGI_PRESENT_TEST) != 0u) return false;
  void* expected = swapchain;
  if (!g_skip_present_of.compare_exchange_strong(expected, nullptr)) return false;
  g_game_presents_skipped.fetch_add(1u, std::memory_order_relaxed);
  return true;
}

inline HRESULT STDMETHODCALLTYPE OnNativePresent(IDXGISwapChain* swapchain, UINT sync_interval, UINT flags) {
  if (SkipGamePresent(swapchain, flags)) return g_skipped_present_result.load(std::memory_order_relaxed);
  return g_native_present(swapchain, sync_interval, flags);
}

inline HRESULT STDMETHODCALLTYPE OnNativePresent1(IDXGISwapChain1* swapchain, UINT sync_interval, UINT flags,
                                                   const DXGI_PRESENT_PARAMETERS* parameters) {
  if (SkipGamePresent(swapchain, flags)) return g_skipped_present_result.load(std::memory_order_relaxed);
  return g_native_present1(swapchain, sync_interval, flags, parameters);
}

// Set by the tonemap hook, cleared at present: draws before the tonemap skip all frame-generation work.
inline std::atomic<bool> g_after_tonemap{false};

// DLSS-G / FSR FG turn on after this many complete frames (as the M1b probe and Far Cry 6 do) and off on the first
// incomplete one: generating without that frame's constants and tags makes Streamline error ("Unable to find 'common'
// constants", missing global depth/motion tags).
inline constexpr uint32_t DLSSG_ENABLE_STREAK = 8u;
inline constexpr uint32_t DLSSG_DISABLE_STREAK = 1u;

enum class DlssgReason : uint8_t {
  OFF,
  STREAMLINE_FAILED,
  DEVICE_FAILED,
  UNSUPPORTED,
  WAITING_FOR_INPUTS,
  ACTIVE,
  OPTIONS_FAILED,
  STATUS_ERROR,
};

inline const char* DlssgReasonName(DlssgReason reason) {
  switch (reason) {
    case DlssgReason::OFF:                return "off";
    case DlssgReason::STREAMLINE_FAILED:  return "streamline_failed";
    case DlssgReason::DEVICE_FAILED:      return "device_failed";
    case DlssgReason::UNSUPPORTED:        return "unsupported";
    case DlssgReason::WAITING_FOR_INPUTS: return "waiting_for_inputs";
    case DlssgReason::ACTIVE:             return "active";
    case DlssgReason::OPTIONS_FAILED:     return "options_failed";
    case DlssgReason::STATUS_ERROR:       return "status_error";
  }
  return "unknown";
}

enum class FsrfgReason : uint8_t {
  OFF,
  FFX_FAILED,
  WAITING_FOR_INPUTS,
  ACTIVE,
  DISPATCH_FAILED,
};

inline const char* FsrfgReasonName(FsrfgReason reason) {
  switch (reason) {
    case FsrfgReason::OFF:                return "off";
    case FsrfgReason::FFX_FAILED:         return "ffx_failed";
    case FsrfgReason::WAITING_FOR_INPUTS: return "waiting_for_inputs";
    case FsrfgReason::ACTIVE:             return "active";
    case FsrfgReason::DISPATCH_FAILED:    return "dispatch_failed";
  }
  return "unknown";
}

enum class Reason : uint8_t {
  OFF,
  PRESENTING,
  NOT_D3D11,
  SCRGB_UNSUPPORTED,
  UNSUPPORTED_COLOR_SPACE,
  UNSUPPORTED_FORMAT,
  EXCLUSIVE_FULLSCREEN,
  NOT_WINDOW_THREAD,
  DEVICE_FAILED,
  PRESENTER_DEVICE_WRAPPED,
  WINDOW_FAILED,
  SWAPCHAIN_FAILED,
  SHARED_FRAME_FAILED,
  PRESENT_FAILED,
};

inline const char* ReasonName(Reason reason) {
  switch (reason) {
    case Reason::OFF:                      return "off";
    case Reason::PRESENTING:               return "presenting";
    case Reason::NOT_D3D11:                return "not_d3d11";
    case Reason::SCRGB_UNSUPPORTED:        return "scrgb_unsupported";
    case Reason::UNSUPPORTED_COLOR_SPACE:  return "unsupported_color_space";
    case Reason::UNSUPPORTED_FORMAT:       return "unsupported_format";
    case Reason::EXCLUSIVE_FULLSCREEN:     return "exclusive_fullscreen";
    case Reason::NOT_WINDOW_THREAD:        return "not_window_thread";
    case Reason::DEVICE_FAILED:            return "device_failed";
    case Reason::PRESENTER_DEVICE_WRAPPED: return "presenter_device_wrapped";
    case Reason::WINDOW_FAILED:            return "window_failed";
    case Reason::SWAPCHAIN_FAILED:         return "swapchain_failed";
    case Reason::SHARED_FRAME_FAILED:      return "shared_frame_failed";
    case Reason::PRESENT_FAILED:           return "present_failed";
  }
  return "unknown";
}

inline const char* CompositionModeName(uint32_t mode) {
  switch (mode) {
    case DXGI_FRAME_PRESENTATION_MODE_COMPOSED:            return "composed";
    case DXGI_FRAME_PRESENTATION_MODE_OVERLAY:             return "overlay";
    case DXGI_FRAME_PRESENTATION_MODE_NONE:                return "not composed";
    case DXGI_FRAME_PRESENTATION_MODE_COMPOSITION_FAILURE: return "composition failure";
    default:                                               return "unavailable";
  }
}

// M13: GPU time of the add-on's own D3D11 work, from timestamp queries read GPU_TIMER_FRAMES - 1 presents later with
// D3D11_ASYNC_GETDATA_DONOTFLUSH: never a flush or a wait; results not ready by then are dropped. A span is timed up to
// GPU_SPAN_OCCURRENCES times per frame (the inputs copy can run twice, the HUD-less work is a copy plus a replay).
enum class GpuSpan : uint32_t {
  INPUTS,
  HUDLESS,
  PRESENT_WORK,
  COUNT,
};
inline constexpr uint32_t GPU_SPAN_COUNT = static_cast<uint32_t>(GpuSpan::COUNT);
inline constexpr uint32_t GPU_SPAN_OCCURRENCES = 2u;
inline constexpr uint32_t GPU_TIMER_FRAMES = 4u;

struct GpuTimerFrame11 {
  Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
  std::array<Microsoft::WRL::ComPtr<ID3D11Query>, GPU_SPAN_COUNT * GPU_SPAN_OCCURRENCES * 2u> stamps;
  std::array<uint32_t, GPU_SPAN_COUNT> ended = {};
  bool begun = false;
  bool pending = false;
};

// M14: the game's own D3D11 frame on the GPU, also with frame generation off. Each frame is stamped at its start (the
// previous present event), at its first draw and at its present event: between = first draw - start (ReShade's work,
// the add-on's present-time work, handoff waits, idle), game = present - first draw (the game's frame, plus any mid-frame
// add-on work). Read GAME_TIMER_FRAMES - 1 presents later with D3D11_ASYNC_GETDATA_DONOTFLUSH: never a flush or a wait.
inline constexpr uint32_t GAME_TIMER_FRAMES = 4u;
inline constexpr uint32_t GAME_STAMP_START = 0u;
inline constexpr uint32_t GAME_STAMP_FIRST_DRAW = 1u;
inline constexpr uint32_t GAME_STAMP_PRESENT = 2u;

struct GameTimerFrame11 {
  Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
  std::array<Microsoft::WRL::ComPtr<ID3D11Query>, 3> stamps;
  bool begun = false;
  bool has_first_draw = false;
  bool pending = false;
};

// Set by the frame's first stamped draw, cleared at its present: after the first draw, a draw costs one relaxed load.
inline std::atomic<bool> g_game_frame_open{false};

// What the panel and the log show; width, height, format and color space also identify the swapchain being mirrored.
struct Status {
  Reason reason = Reason::OFF;
  uint32_t width = 0u;
  uint32_t height = 0u;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint32_t last_hr = 0u;
  uint64_t presented_frames = 0u;
  uint64_t presenter_wait_pending = 0u;  // frames whose shared set the presenter had not yet released (a wait followed)
  float slot_wait_ms = 0.f;  // smoothed CPU time the present thread waited for the presenter to release a shared set
  float real_fps = 0.f;    // Presenter presents per second (what external overlays on the game swapchain also show).
  float output_fps = 0.f;  // Frames shown per second, real plus generated.
  float present_cpu_ms = 0.f;  // average CPU time of the presenter's reshade_present work
  std::array<float, GPU_SPAN_COUNT> gpu_span_ms = {};  // smoothed GPU ms per frame: inputs, HUD-less, present work
  float gpu_presenter_copy_ms = 0.f;                   // smoothed GPU ms of the presenter's copy (D3D12)
  uint32_t composition_mode = UINT32_MAX;              // DXGI_FRAME_PRESENTATION_MODE of the presenter, UINT32_MAX = n/a
  uint32_t media_query_hr = 0u;       // QueryInterface(IDXGISwapChainMedia) on the presenter swapchain
  uint32_t media_statistics_hr = 0u;  // IDXGISwapChainMedia::GetFrameStatisticsMedia
  uint32_t frame_statistics_hr = 0u;  // IDXGISwapChain::GetFrameStatistics
  float game_frame_ms = 0.f;    // smoothed wall time between present events (CPU clock)
  float game_gpu_ms = 0.f;      // smoothed GPU time, first draw -> present event
  float game_between_ms = 0.f;  // smoothed GPU time, previous present event -> first draw
  std::string failure;
  std::string present_hook_failure;
  uint64_t hudless_replays = 0u;
  uint64_t hudless_direct_replays = 0u;
  uint32_t hudless_snapshot_buffers = 0u;  // M17: buffers in the last Direct snapshot
  uint64_t hudless_snapshot_bytes = 0u;    // M17: their total size
  uint64_t frames_without_tonemap = 0u;
  uint64_t frames_without_final_draw = 0u;
  uint32_t depth_width = 0u;
  uint32_t depth_height = 0u;
  DXGI_FORMAT depth_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT depth_source_format = DXGI_FORMAT_UNKNOWN;
  uint32_t motion_width = 0u;
  uint32_t motion_height = 0u;
  DXGI_FORMAT motion_format = DXGI_FORMAT_UNKNOWN;
  uint32_t inputs_hr = 0u;
  std::string inputs_failure;
  std::string replay_detail;
  std::string last_replay_failure;
  bool hudless_presented = false;
  std::string compute_failure;  // last Difference or UI-layer failure
  bool difference_presented = false;
  DlssgReason dlssg_reason = DlssgReason::OFF;
  uint32_t dlssg_frames_max = 0u;
  bool dlssg_dynamic_supported = false;
  uint32_t mfg_architecture = 0u;                                  // NV_GPU_ARCHITECTURE_* of the presenter's GPU
  mfg::PatchState mfg_plugin = mfg::PatchState::NOT_APPLICABLE;    // Streamline DLSS-G plug-in cap
  uint32_t mfg_plugin_maximum = 0u;                                // its compiled generated-frame maximum
  mfg::PatchState mfg_provider = mfg::PatchState::NOT_APPLICABLE;  // DLSS-G provider count check
  std::string mfg_provider_version;
  mfg::PatchState mfg_midpoint = mfg::PatchState::NOT_APPLICABLE;  // M17: provider temporal kernel (midpoint fix)
  std::string mfg_midpoint_detail;
  std::string mfg_hold;  // why RTX 40 is held at 2x ("" = not held)
  uint32_t dlssg_last_presented = 0u;
  uint64_t dlssg_generated_presents = 0u;
  uint32_t dlssg_status_bits = 0u;
  int32_t dlssg_last_result = 0;
  std::string dlssg_failure;
  bool ui_recomposition_applied = false;
  bool ui_tagged = false;
  FsrfgReason fsrfg_reason = FsrfgReason::OFF;
  uint64_t fsrfg_dispatched = 0u;
  uint64_t fsrfg_failed = 0u;
  uint32_t fsrfg_first_failure = 0u;
  uint32_t fsrfg_configure_result = 0u;
  uint32_t fsrfg_prepare_result = 0u;
  std::string fsrfg_failure;
  // Provider telemetry: every version the loader can serve for each create type, and the provider the created context
  // chose. Empty when the loader is not ready or the context does not exist.
  std::string fsrfg_swapchain_versions;
  std::string fsrfg_fg_versions;
  std::string fsrfg_swapchain_provider;
  std::string fsrfg_fg_provider;
};

// Enumerates the FidelityFX providers the loader can serve for one create type, as "name (0xid)" pairs.
inline std::string QueryFfxVersions(const FfxRuntime& ffx, ID3D12Device* device, uint64_t create_desc_type) {
  if (ffx.query == nullptr || device == nullptr) return "unavailable";
  uint64_t count = 0u;
  ffxQueryDescGetVersions query = {
      .header = {.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS, .pNext = nullptr},
      .createDescType = create_desc_type,
      .device = device,
      .outputCount = &count,
      .versionIds = nullptr,
      .versionNames = nullptr,
  };
  ffxReturnCode_t result = ffx.query(nullptr, &query.header);
  if (result != FFX_API_RETURN_OK) return std::format("query_rc={}", result);
  if (count == 0u) return "none";
  std::vector<uint64_t> version_ids(static_cast<size_t>(count));
  std::vector<const char*> version_names(static_cast<size_t>(count));
  query.versionIds = version_ids.data();
  query.versionNames = version_names.data();
  result = ffx.query(nullptr, &query.header);
  if (result != FFX_API_RETURN_OK) return std::format("query_rc={}", result);
  std::string versions;
  for (size_t index = 0u; index < version_ids.size(); ++index) {
    if (!versions.empty()) versions += ", ";
    versions += std::format("{} (0x{:x})", (version_names[index] != nullptr ? version_names[index] : "?"),
                            version_ids[index]);
  }
  return versions;
}

// The provider a created FidelityFX context chose, as "name (0xid)".
inline std::string QueryFfxProviderVersion(const FfxRuntime& ffx, ffxContext* context) {
  if (ffx.query == nullptr || context == nullptr || *context == nullptr) return "unavailable";
  ffxQueryGetProviderVersion query = {
      .header = {.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION, .pNext = nullptr},
      .versionId = 0u,
      .versionName = nullptr,
  };
  const ffxReturnCode_t result = ffx.query(context, &query.header);
  if (result != FFX_API_RETURN_OK) return std::format("query_rc={}", result);
  return std::format("{} (0x{:x})", (query.versionName != nullptr ? query.versionName : "?"), query.versionId);
}

// A frame-generation input: a D3D11 texture shared through an NT handle and its counterpart on the presenter device.
struct SharedInput {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  UniqueHandle handle;
  Microsoft::WRL::ComPtr<ID3D12Resource> texture12;
  HRESULT create_hr = S_OK;
  bool open_failed = false;
  uint32_t width = 0u;
  uint32_t height = 0u;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

// M16: a D3D11 pipeline state, captured with references. Slot counts cover the Falcom final passes (b0, RenoDX's b13,
// s0, t0, one vertex buffer) with margin. Targets (RTVs, DSV, PS t0) are captured only for a state restored within the
// same call: a kept reference to a back buffer view would block ResizeBuffers.
inline constexpr uint32_t PIPELINE_CB_SLOTS = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
inline constexpr uint32_t PIPELINE_SAMPLER_SLOTS = 4u;
inline constexpr uint32_t PIPELINE_VB_SLOTS = 2u;

struct PipelineState11 {
  Microsoft::WRL::ComPtr<ID3D11InputLayout> input_layout;
  D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, PIPELINE_VB_SLOTS> vertex_buffers;
  std::array<UINT, PIPELINE_VB_SLOTS> vertex_strides = {};
  std::array<UINT, PIPELINE_VB_SLOTS> vertex_offsets = {};
  Microsoft::WRL::ComPtr<ID3D11Buffer> index_buffer;
  DXGI_FORMAT index_format = DXGI_FORMAT_UNKNOWN;
  UINT index_offset = 0u;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader;
  Microsoft::WRL::ComPtr<ID3D11HullShader> hull_shader;
  Microsoft::WRL::ComPtr<ID3D11DomainShader> domain_shader;
  Microsoft::WRL::ComPtr<ID3D11GeometryShader> geometry_shader;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_shader;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, PIPELINE_CB_SLOTS> vs_constant_buffers;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, PIPELINE_CB_SLOTS> ps_constant_buffers;
  std::array<Microsoft::WRL::ComPtr<ID3D11SamplerState>, PIPELINE_SAMPLER_SLOTS> ps_samplers;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer;
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
  std::array<FLOAT, 4> blend_factor = {};
  UINT sample_mask = 0xFFFFFFFFu;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_stencil;
  UINT stencil_ref = 0u;
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
  UINT viewport_count = 0u;
  std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors = {};
  UINT scissor_count = 0u;
  bool has_targets = false;
  std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_target;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ps_t0;
};

struct DrawArgs {
  bool indexed = false;
  uint32_t count = 0u;
  uint32_t instance_count = 0u;
  uint32_t first = 0u;
  int32_t vertex_offset = 0;
  uint32_t first_instance = 0u;
};

// One post-tonemap draw of the frame, for the report (recorded only while the debug log is on).
struct TraceDraw {
  uint32_t ordinal = 0u;  // index among the frame's post-tonemap draws
  uint32_t pixel_hash = 0u;
  uint64_t target = 0u;
  uint64_t source = 0u;
  bool final_candidate = false;
};

inline constexpr size_t TRACE_DRAW_LIMIT = 32u;

// The last frame whose HUD-less replay failed, for the report. Lives in State, not FrameInputs, so a swapchain teardown
// (mode switch, resize) does not erase it.
struct ReplayFailure {
  std::array<TraceDraw, TRACE_DRAW_LIMIT> trace = {};
  uint32_t trace_count = 0u;
  uint32_t draws_after_tonemap = 0u;
  uint32_t draws_after_final = 0u;
  uint64_t frame = 0u;
  uint64_t tonemap_target = 0u;
  uint64_t back_buffer = 0u;
  std::string reason;
};

// M3 inputs (framegen_inputs.hpp). Members under "per frame" are reset at every present.
struct FrameInputs {
  SharedInput hudless;  // final draw replayed on the pre-UI scene; back-buffer size, typeless back-buffer format
  SharedInput depth;    // internal-resolution depth, source size and format
  SharedInput motion;   // internal-resolution motion vectors (GBuffer RTV4/RTV3), source size and format
  SharedInput difference;  // "Difference" view source: |frame - HUD-less| x8 (debug, single-buffered)
  Microsoft::WRL::ComPtr<ID3D11Texture2D> scene_copy;  // the final pass's t0 before the frame's first HUD draw into it: the replay's t0
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_copy_srv;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> hudless_rtv;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> depth_uav;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> depth_convert_cs;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> difference_uav;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> difference_cs;
  uint64_t replayed_frame = UINT64_MAX;
  // Bumped whenever a shared input is reallocated: frame generation reapplies its options and resets history.
  uint64_t generation = 0u;
  // M12: the spare set of the double-buffered shared inputs. AcquireFrameSlot swaps it with the members above once per
  // frame, so D3D11 writes one set while the presenter may still read the other.
  SharedInput spare_hudless;
  SharedInput spare_depth;
  SharedInput spare_motion;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> spare_hudless_rtv;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> spare_depth_uav;
  // M13: shader views of the HUD-less image (this set / spare set), read by the Difference view and the UI layer.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> hudless_srv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> spare_hudless_srv;
  // M13: DLSS-G UI layer (premultiplied UI colour and alpha, FP16), double-buffered like the other shared inputs.
  SharedInput ui;
  SharedInput spare_ui;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> ui_uav;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> spare_ui_uav;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> ui_cs;
  uint64_t ui_frame = UINT64_MAX;  // presented_frames value of the last UI layer extraction
  // Presenter frame-fence value after the last present that read each set; D3D11 waits for it before rewriting the set.
  uint64_t release_value = 0u;
  uint64_t spare_release_value = 0u;
  uint64_t difference_frame = UINT64_MAX;  // presented_frames value of the last "Difference" dispatch
  // The final pass's t0, learned at each final draw; the next frame copies it before its first HUD draw into it.
  uint64_t hudless_source = 0u;
  uint64_t copied_frame = UINT64_MAX;  // presented_frames value of the last depth/motion copy
  // M16 Direct: the final pass as recorded at the last final draw (no targets) and the source SRV it is replayed on.
  PipelineState11 final_pipeline;
  bool final_pipeline_valid = false;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> source_srv;
  // M17 Direct: the final pass's buffer contents as they were at present (persistent, recreated only when a source buffer's
  // description changes). final_pipeline points at them after each snapshot; inputs = {} releases them.
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, PIPELINE_CB_SLOTS> vs_cb_snapshots;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, PIPELINE_CB_SLOTS> ps_cb_snapshots;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, PIPELINE_VB_SLOTS> vb_snapshots;
  Microsoft::WRL::ComPtr<ID3D11Buffer> ib_snapshot;
  std::string logged_replay_detail;
  // The last presented frame, for the report.
  std::array<TraceDraw, TRACE_DRAW_LIMIT> last_trace = {};
  uint32_t last_trace_count = 0u;
  std::array<TraceDraw, TRACE_DRAW_LIMIT> last_head_trace = {};
  uint32_t last_head_count = 0u;
  uint32_t last_draws_after_tonemap = 0u;
  uint64_t last_tonemap_target = 0u;
  uint64_t last_back_buffer = 0u;
  bool last_final_seen = false;
  uint32_t last_draws_after_final = 0u;
  DrawArgs last_final_args;
  DXGI_FORMAT last_final_rtv_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT last_final_srv_format = DXGI_FORMAT_UNKNOWN;
  D3D11_VIEWPORT last_final_viewport = {};
  bool last_present_rtv_bound = false;
  bool last_present_srv_bound = false;
  bool last_present_ps_bound = false;
  // Per frame.
  Microsoft::WRL::ComPtr<ID3D11Resource> tonemap_target;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pending_depth_srv;
  Microsoft::WRL::ComPtr<ID3D11Resource> pending_motion;
  uint32_t tonemap_hash = 0u;
  bool copy_pending = false;
  bool scene_copied = false;
  uint64_t scene_copy_source = 0u;
  bool direct_replayed = false;   // M16: this frame's HUD-less image was replayed before the HUD
  bool direct_mismatch = false;   // M16: this frame's final draw used other shaders than the replayed ones
  uint64_t final_source = 0u;
  bool final_seen = false;
  DrawArgs final_args;
  uint32_t draws_after_final = 0u;
  // The final draw's render target, t0 and viewport, recorded at the draw: the game may unbind them before present.
  D3D11_RENDER_TARGET_VIEW_DESC final_rtv_desc = {};
  D3D11_SHADER_RESOURCE_VIEW_DESC final_srv_desc = {};
  D3D11_VIEWPORT final_viewport = {};
  bool final_views_valid = false;
  std::array<TraceDraw, TRACE_DRAW_LIMIT> trace = {};
  std::array<TraceDraw, TRACE_DRAW_LIMIT> head_trace = {};
  uint32_t trace_count = 0u;
  uint32_t draws_after_tonemap = 0u;
};

struct State {
  std::shared_mutex mutex;
  // Device, queue and fences live for the process once created: M4 binds Streamline to this device once and never shuts
  // Streamline down. Only the swapchain and the shared frame follow the game swapchain.
  Presenter presenter;
  Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
  Microsoft::WRL::ComPtr<ID3D11Device5> device11;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context11;
  SharedFrame11 shared;
  // M12: the spare shared frame texture and its presenter-side opening, swapped with shared.texture and
  // presenter.shared_texture together with the input sets. slot_frame: presented_frames value of the last swap.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> shared_spare_texture;
  UniqueHandle shared_spare_handle;
  Microsoft::WRL::ComPtr<ID3D12Resource> shared_spare_texture12;
  // M13: shader views of the shared frame copy (current / spare set); the swapchain buffer itself has no shader usage.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shared_srv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shared_spare_srv;
  uint64_t slot_frame = UINT64_MAX;
  UniqueHandle slot_event;  // signalled by the presenter's frame fence for the CPU slot wait (created on first use)
  // The presenter's frame fence opened on D3D11 (created with the device, lives with it). The D3D11 queue waits on it
  // before overwriting a shared texture the presenter may still be reading.
  Microsoft::WRL::ComPtr<ID3D11Fence> consumed_fence11;
  // The game's back buffer: under the D3D11 flip model the application always renders to buffer 0. Identity only.
  ID3D11Resource* back_buffer11 = nullptr;
  FrameInputs inputs;
  // M4b: NVIDIA Streamline on the presenter device. Loaded on the first DLSS-G request and never shut down (Q10).
  StreamlineRuntime streamline;
  bool streamline_attempted = false;
  Microsoft::WRL::ComPtr<ID3D12Device> streamline_device;    // Streamline's device proxy; set only when DLSS-G is usable
  Microsoft::WRL::ComPtr<IDXGIFactory2> streamline_factory;  // Streamline's proxy of the System32 factory
  bool swapchain_from_streamline = false;
  PFun_slDLSSGSetOptions* dlssg_set_options = nullptr;
  PFun_slDLSSGGetState* dlssg_get_state = nullptr;
  PFun_slReflexSetOptions* reflex_set_options = nullptr;
  PFun_slReflexSleep* reflex_sleep = nullptr;
  PFun_slPCLSetMarker* pcl_set_marker = nullptr;
  sl::FrameToken* frame_token = nullptr;  // the coming frame's token, taken at the end of the previous present
  uint32_t frame_token_index = 0u;
  uint32_t complete_streak = 0u;
  uint32_t incomplete_streak = 0u;
  bool dlssg_on = false;
  bool dlssg_tagged = false;
  bool dlssg_ui_tagged = false;
  uint32_t applied_frames_to_generate = 0u;
  bool applied_dynamic = false;
  float applied_dynamic_target = 0.f;
  HMODULE mfg_provider_module = nullptr;  // provider whose version is in status.mfg_provider_version
  HMODULE mfg_midpoint_module = nullptr;  // M17: provider whose temporal kernel was rewritten
  bool mfg_midpoint_closed = false;       // M17: DLSS-G was turned on (kernels compiled): no later midpoint attempt
  bool applied_ui_recomposition = false;
  uint64_t applied_inputs_generation = 0u;
  bool reflex_low_latency = false;
  bool history_reset = true;
  float applied_motion_sign = 1.f;
  float applied_motion_jittered = 1.f;
  DlssgReason logged_dlssg_reason = DlssgReason::OFF;
  // M6: AMD FidelityFX frame generation on the presenter device and queue (M5). The loader is loaded on the first FSR
  // request and stays loaded; the swapchain and FG contexts follow the presenter swapchain.
  FfxRuntime ffx;
  bool ffx_attempted = false;
  bool ffx_ready = false;
  bool swapchain_from_ffx = false;
  bool ffx_async = false;  // async workloads of the current FFX FG context
  ffxContext ffx_swapchain_context = nullptr;
  ffxContext ffx_fg_context = nullptr;
  FfxDispatchCounter ffx_counter;
  ReplayFailure replay_failure;
  std::array<Microsoft::WRL::ComPtr<ID3D12CommandAllocator>, PRESENT_BUFFER_COUNT> ffx_prepare_allocators;
  std::array<uint64_t, PRESENT_BUFFER_COUNT> ffx_prepare_allocator_values = {};
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> ffx_prepare_list;
  Microsoft::WRL::ComPtr<ID3D12Fence> ffx_prepare_fence;
  UniqueHandle ffx_prepare_event;
  uint64_t ffx_prepare_fence_value = 0u;
  uint64_t ffx_frame_id = 0u;
  std::chrono::steady_clock::time_point ffx_last_frame_time;
  // One-second frame-rate window for the panel.
  std::chrono::steady_clock::time_point rate_window_start;
  uint64_t rate_window_real = 0u;
  uint64_t rate_window_shown = 0u;
  uint64_t rate_window_ffx_generated = 0u;  // ffx_counter.generated at the window start.
  double rate_window_cpu_ms = 0.0;
  bool fsrfg_enabled = false;
  FsrfgReason logged_fsrfg_reason = FsrfgReason::OFF;
  void* game_swapchain = nullptr;
  HWND game_hwnd = nullptr;
  HWND child_hwnd = nullptr;
  // Set by a failure; cleared when the setting is turned off or the game swapchain is destroyed, so a failing setup is
  // not retried every frame.
  bool failed = false;
  std::array<GpuTimerFrame11, GPU_TIMER_FRAMES> gpu_timer_frames;
  uint32_t gpu_timer_index = 0u;
  bool gpu_timer_failed = false;
  std::array<GameTimerFrame11, GAME_TIMER_FRAMES> game_timer_frames;
  uint32_t game_timer_index = 0u;
  bool game_timer_failed = false;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> game_timer_context;
  std::chrono::steady_clock::time_point game_timer_last_present;
  Status status;
  Reason logged_reason = Reason::OFF;
  // The game swapchain's color space, recorded by OnPresent: effect_runtime has no color space getter in ReShade API 18.
  void* color_space_swapchain = nullptr;
  reshade::api::color_space game_color_space = reshade::api::color_space::unknown;
};

// Called before the frame's first D3D11 write to a shared texture (inputs copy, HUD-less replay or frame copy); later
// calls in the same frame return at once. Swaps in the spare set, then makes the D3D11 queue wait for the presenter's
// release of it (two presents ago), issuing the wait only when the fence has not passed already. Caller holds the mutex.
inline void AcquireFrameSlot(State* state) {
  if (state->slot_frame == state->status.presented_frames) return;
  state->slot_frame = state->status.presented_frames;
  auto& inputs = state->inputs;
  std::swap(inputs.hudless, inputs.spare_hudless);
  std::swap(inputs.depth, inputs.spare_depth);
  std::swap(inputs.motion, inputs.spare_motion);
  std::swap(inputs.hudless_rtv, inputs.spare_hudless_rtv);
  std::swap(inputs.depth_uav, inputs.spare_depth_uav);
  std::swap(inputs.hudless_srv, inputs.spare_hudless_srv);
  std::swap(inputs.ui, inputs.spare_ui);
  std::swap(inputs.ui_uav, inputs.spare_ui_uav);
  std::swap(state->shared_srv, state->shared_spare_srv);
  std::swap(inputs.release_value, inputs.spare_release_value);
  std::swap(state->shared.texture, state->shared_spare_texture);
  std::swap(state->presenter.shared_texture, state->shared_spare_texture12);
  if (state->presenter.frame_fence->GetCompletedValue() >= inputs.release_value) return;
  state->status.presenter_wait_pending += 1u;
  if (g_slot_wait_gpu < 0.5f) {
    if (state->slot_event == nullptr) {
      state->slot_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    }
    // CPU wait: D3D11 work submitted after this runs after the presenter's release, with no cross-device wait on the
    // D3D11 queue. Bounded: a presenter that stops progressing falls back to the GPU wait below.
    const auto wait_start = std::chrono::steady_clock::now();
    const bool released =
        state->slot_event != nullptr
        && SUCCEEDED(state->presenter.frame_fence->SetEventOnCompletion(inputs.release_value, state->slot_event.get()))
        && WaitForSingleObject(state->slot_event.get(), 1000u) == WAIT_OBJECT_0;
    const auto wait_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - wait_start).count();
    state->status.slot_wait_ms += 0.1f * (wait_ms - state->status.slot_wait_ms);
    if (released) return;
  }
  state->context11->Wait(state->consumed_fence11.Get(), inputs.release_value);
}

inline State g_state;

// (Re)creates a shared input when its size or format changed; the presenter opens the new texture at its next present.
// A failed creation is not retried until the size or format changes. Caller holds g_state.mutex.
inline HRESULT EnsureSharedInput(passthrough::SharedInput* input, uint32_t width, uint32_t height, DXGI_FORMAT format,
                                 UINT bind_flags) {
  auto& state = passthrough::g_state;
  if (input->width == width && input->height == height && input->format == format
      && (input->texture != nullptr || FAILED(input->create_hr))) {
    return input->create_hr;
  }
  // The presenter may still have the old texture in flight.
  if (input->texture12 != nullptr) {
    WaitPresenterIdle(&state.presenter);
  }
  *input = {};
  state.inputs.generation += 1u;
  input->width = width;
  input->height = height;
  input->format = format;
  input->create_hr = CreateSharedTexture11(state.device11.Get(), width, height, format, bind_flags, &input->texture, &input->handle);
  if (FAILED(input->create_hr)) {
    input->texture.Reset();
    input->handle.reset();
  }
  return input->create_hr;
}

// (Re)creates a shader-resource view of resource when the cached one views something else. format: the view format
// (needed for typeless textures). Caller holds g_state.mutex.
inline HRESULT EnsureShaderResourceView11(ID3D11Device* device, ID3D11Resource* resource, DXGI_FORMAT format,
                                          Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>* view) {
  Microsoft::WRL::ComPtr<ID3D11Resource> viewed;
  if (*view != nullptr) {
    (*view)->GetResource(viewed.GetAddressOf());
  }
  if (*view != nullptr && viewed.Get() == resource) return S_OK;
  const D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {
      .Format = format,
      .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
      .Texture2D = {.MostDetailedMip = 0u, .MipLevels = 1u},
  };
  return device->CreateShaderResourceView(resource, &view_desc, view->ReleaseAndGetAddressOf());
}

// (Re)creates an unordered-access view of resource (its own format) when the cached one views something else.
inline HRESULT EnsureUnorderedAccessView11(ID3D11Device* device, ID3D11Resource* resource,
                                           Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>* view) {
  Microsoft::WRL::ComPtr<ID3D11Resource> viewed;
  if (*view != nullptr) {
    (*view)->GetResource(viewed.GetAddressOf());
  }
  if (*view != nullptr && viewed.Get() == resource) return S_OK;
  return device->CreateUnorderedAccessView(resource, nullptr, view->ReleaseAndGetAddressOf());
}

// One compute dispatch on the game's immediate context with t0, t1 and u0 bound; the game's compute shader and those
// slots are restored afterwards.
inline void DispatchCompute11(ID3D11DeviceContext* context, ID3D11ComputeShader* shader,
                              const std::array<ID3D11ShaderResourceView*, 2>& sources, ID3D11UnorderedAccessView* output,
                              uint32_t groups_x, uint32_t groups_y) {
  ID3D11ComputeShader* game_shader = nullptr;
  context->CSGetShader(&game_shader, nullptr, nullptr);
  std::array<ID3D11ShaderResourceView*, 2> game_sources = {};
  context->CSGetShaderResources(0u, static_cast<UINT>(game_sources.size()), game_sources.data());
  ID3D11UnorderedAccessView* game_output = nullptr;
  context->CSGetUnorderedAccessViews(0u, 1u, &game_output);
  context->CSSetShader(shader, nullptr, 0u);
  context->CSSetShaderResources(0u, static_cast<UINT>(sources.size()), sources.data());
  context->CSSetUnorderedAccessViews(0u, 1u, &output, nullptr);
  context->Dispatch(groups_x, groups_y, 1u);
  context->CSSetShader(game_shader, nullptr, 0u);
  context->CSSetShaderResources(0u, static_cast<UINT>(game_sources.size()), game_sources.data());
  context->CSSetUnorderedAccessViews(0u, 1u, &game_output, nullptr);
  if (game_shader != nullptr) {
    game_shader->Release();
  }
  for (ID3D11ShaderResourceView* game_source : game_sources) {
    if (game_source != nullptr) {
      game_source->Release();
    }
  }
  if (game_output != nullptr) {
    game_output->Release();
  }
}

// Captures context's pipeline state into *state (released and replaced); with_targets also the RTVs, DSV and PS t0.
inline void CapturePipelineState11(ID3D11DeviceContext* context, bool with_targets, PipelineState11* state) {
  *state = {};
  context->IAGetInputLayout(state->input_layout.GetAddressOf());
  context->IAGetPrimitiveTopology(&state->topology);
  std::array<ID3D11Buffer*, PIPELINE_VB_SLOTS> vertex_buffers = {};
  context->IAGetVertexBuffers(0u, PIPELINE_VB_SLOTS, vertex_buffers.data(), state->vertex_strides.data(),
                              state->vertex_offsets.data());
  context->IAGetIndexBuffer(state->index_buffer.GetAddressOf(), &state->index_format, &state->index_offset);
  context->VSGetShader(state->vertex_shader.GetAddressOf(), nullptr, nullptr);
  context->HSGetShader(state->hull_shader.GetAddressOf(), nullptr, nullptr);
  context->DSGetShader(state->domain_shader.GetAddressOf(), nullptr, nullptr);
  context->GSGetShader(state->geometry_shader.GetAddressOf(), nullptr, nullptr);
  context->PSGetShader(state->pixel_shader.GetAddressOf(), nullptr, nullptr);
  std::array<ID3D11Buffer*, PIPELINE_CB_SLOTS> vs_constant_buffers = {};
  context->VSGetConstantBuffers(0u, PIPELINE_CB_SLOTS, vs_constant_buffers.data());
  std::array<ID3D11Buffer*, PIPELINE_CB_SLOTS> ps_constant_buffers = {};
  context->PSGetConstantBuffers(0u, PIPELINE_CB_SLOTS, ps_constant_buffers.data());
  std::array<ID3D11SamplerState*, PIPELINE_SAMPLER_SLOTS> ps_samplers = {};
  context->PSGetSamplers(0u, PIPELINE_SAMPLER_SLOTS, ps_samplers.data());
  // The Get* calls above returned references; the ComPtrs take them over without another AddRef.
  for (uint32_t slot = 0u; slot < PIPELINE_VB_SLOTS; ++slot) {
    state->vertex_buffers[slot].Attach(vertex_buffers[slot]);
  }
  for (uint32_t slot = 0u; slot < PIPELINE_CB_SLOTS; ++slot) {
    state->vs_constant_buffers[slot].Attach(vs_constant_buffers[slot]);
    state->ps_constant_buffers[slot].Attach(ps_constant_buffers[slot]);
  }
  for (uint32_t slot = 0u; slot < PIPELINE_SAMPLER_SLOTS; ++slot) {
    state->ps_samplers[slot].Attach(ps_samplers[slot]);
  }
  context->RSGetState(state->rasterizer.GetAddressOf());
  context->OMGetBlendState(state->blend.GetAddressOf(), state->blend_factor.data(), &state->sample_mask);
  context->OMGetDepthStencilState(state->depth_stencil.GetAddressOf(), &state->stencil_ref);
  state->viewport_count = static_cast<UINT>(state->viewports.size());
  context->RSGetViewports(&state->viewport_count, state->viewports.data());
  state->scissor_count = static_cast<UINT>(state->scissors.size());
  context->RSGetScissorRects(&state->scissor_count, state->scissors.data());
  state->has_targets = with_targets;
  if (!with_targets) return;
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets = {};
  context->OMGetRenderTargets(static_cast<UINT>(render_targets.size()), render_targets.data(),
                              state->depth_target.GetAddressOf());
  for (size_t slot = 0u; slot < render_targets.size(); ++slot) {
    state->render_targets[slot].Attach(render_targets[slot]);
  }
  context->PSGetShaderResources(0u, 1u, state->ps_t0.GetAddressOf());
}

// Binds state on context. Targets (if captured) go before PS t0, so a resource bound as both ends up as the RTV the
// state names and the SRV the state names, in that order.
inline void ApplyPipelineState11(ID3D11DeviceContext* context, const PipelineState11& state) {
  context->IASetInputLayout(state.input_layout.Get());
  context->IASetPrimitiveTopology(state.topology);
  std::array<ID3D11Buffer*, PIPELINE_VB_SLOTS> vertex_buffers = {};
  for (uint32_t slot = 0u; slot < PIPELINE_VB_SLOTS; ++slot) {
    vertex_buffers[slot] = state.vertex_buffers[slot].Get();
  }
  context->IASetVertexBuffers(0u, PIPELINE_VB_SLOTS, vertex_buffers.data(), state.vertex_strides.data(),
                              state.vertex_offsets.data());
  context->IASetIndexBuffer(state.index_buffer.Get(), state.index_format, state.index_offset);
  context->VSSetShader(state.vertex_shader.Get(), nullptr, 0u);
  context->HSSetShader(state.hull_shader.Get(), nullptr, 0u);
  context->DSSetShader(state.domain_shader.Get(), nullptr, 0u);
  context->GSSetShader(state.geometry_shader.Get(), nullptr, 0u);
  context->PSSetShader(state.pixel_shader.Get(), nullptr, 0u);
  std::array<ID3D11Buffer*, PIPELINE_CB_SLOTS> vs_constant_buffers = {};
  std::array<ID3D11Buffer*, PIPELINE_CB_SLOTS> ps_constant_buffers = {};
  for (uint32_t slot = 0u; slot < PIPELINE_CB_SLOTS; ++slot) {
    vs_constant_buffers[slot] = state.vs_constant_buffers[slot].Get();
    ps_constant_buffers[slot] = state.ps_constant_buffers[slot].Get();
  }
  context->VSSetConstantBuffers(0u, PIPELINE_CB_SLOTS, vs_constant_buffers.data());
  context->PSSetConstantBuffers(0u, PIPELINE_CB_SLOTS, ps_constant_buffers.data());
  std::array<ID3D11SamplerState*, PIPELINE_SAMPLER_SLOTS> ps_samplers = {};
  for (uint32_t slot = 0u; slot < PIPELINE_SAMPLER_SLOTS; ++slot) {
    ps_samplers[slot] = state.ps_samplers[slot].Get();
  }
  context->PSSetSamplers(0u, PIPELINE_SAMPLER_SLOTS, ps_samplers.data());
  context->RSSetState(state.rasterizer.Get());
  context->OMSetBlendState(state.blend.Get(), state.blend_factor.data(), state.sample_mask);
  context->OMSetDepthStencilState(state.depth_stencil.Get(), state.stencil_ref);
  context->RSSetViewports(state.viewport_count, state.viewports.data());
  context->RSSetScissorRects(state.scissor_count, state.scissors.data());
  if (!state.has_targets) return;
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets = {};
  for (size_t slot = 0u; slot < render_targets.size(); ++slot) {
    render_targets[slot] = state.render_targets[slot].Get();
  }
  context->OMSetRenderTargets(static_cast<UINT>(render_targets.size()), render_targets.data(), state.depth_target.Get());
  ID3D11ShaderResourceView* const ps_t0 = state.ps_t0.Get();
  context->PSSetShaderResources(0u, 1u, &ps_t0);
}

// Marks the start (end = false) or end of a GPU span on the immediate context. Caller holds g_state.mutex.
inline void MarkGpuSpan(State* state, GpuSpan span, bool end) {
  if (state->gpu_timer_failed) return;
  if (state->gpu_timer_frames[0].disjoint == nullptr) {
    const D3D11_QUERY_DESC disjoint_desc = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0u};
    const D3D11_QUERY_DESC stamp_desc = {.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0u};
    HRESULT hr = S_OK;
    for (GpuTimerFrame11& frame : state->gpu_timer_frames) {
      if (SUCCEEDED(hr)) {
        hr = state->device11->CreateQuery(&disjoint_desc, frame.disjoint.ReleaseAndGetAddressOf());
      }
      for (Microsoft::WRL::ComPtr<ID3D11Query>& stamp : frame.stamps) {
        if (SUCCEEDED(hr)) {
          hr = state->device11->CreateQuery(&stamp_desc, stamp.ReleaseAndGetAddressOf());
        }
      }
    }
    if (FAILED(hr)) {
      state->gpu_timer_failed = true;
      return;
    }
  }
  GpuTimerFrame11& frame = state->gpu_timer_frames[state->gpu_timer_index];
  if (!frame.begun) {
    state->context11->Begin(frame.disjoint.Get());
    frame.begun = true;
    frame.pending = false;
    frame.ended = {};
  }
  const auto span_index = static_cast<uint32_t>(span);
  const uint32_t occurrence = frame.ended[span_index];
  if (occurrence >= GPU_SPAN_OCCURRENCES) return;
  state->context11->End(frame.stamps[((span_index * GPU_SPAN_OCCURRENCES) + occurrence) * 2u + (end ? 1u : 0u)].Get());
  if (end) {
    frame.ended[span_index] = occurrence + 1u;
  }
}

// (Re)creates the game-frame queries for this immediate context. Caller holds g_state.mutex.
inline bool EnsureGameTimer(State* state, ID3D11DeviceContext* context) {
  if (state->game_timer_failed) return false;
  if (state->game_timer_context.Get() == context) return true;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(device.GetAddressOf());
  const D3D11_QUERY_DESC disjoint_desc = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0u};
  const D3D11_QUERY_DESC stamp_desc = {.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0u};
  HRESULT hr = S_OK;
  for (GameTimerFrame11& frame : state->game_timer_frames) {
    frame = {};
    if (SUCCEEDED(hr)) {
      hr = device->CreateQuery(&disjoint_desc, frame.disjoint.GetAddressOf());
    }
    for (Microsoft::WRL::ComPtr<ID3D11Query>& stamp : frame.stamps) {
      if (SUCCEEDED(hr)) {
        hr = device->CreateQuery(&stamp_desc, stamp.GetAddressOf());
      }
    }
  }
  state->game_timer_failed = FAILED(hr);
  state->game_timer_context = (SUCCEEDED(hr) ? Microsoft::WRL::ComPtr<ID3D11DeviceContext>(context) : nullptr);
  state->game_timer_index = 0u;
  return SUCCEEDED(hr);
}

// Opens frame: its disjoint query and its start stamp. Caller holds g_state.mutex.
inline void BeginGameFrame(State* state, GameTimerFrame11* frame) {
  state->game_timer_context->Begin(frame->disjoint.Get());
  state->game_timer_context->End(frame->stamps[GAME_STAMP_START].Get());
  frame->begun = true;
  frame->has_first_draw = false;
  frame->pending = false;
}

// Called by the add-on's draw hooks (framegen_inputs.hpp OnDraw / OnDrawIndexed) before anything else.
inline void StampFirstGameDraw(reshade::api::command_list* cmd_list) {
  if (g_game_frame_open.load(std::memory_order_relaxed)) return;
  if (cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  auto* const context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  const std::unique_lock lock(g_state.mutex);
  if (!EnsureGameTimer(&g_state, context)) return;
  GameTimerFrame11& frame = g_state.game_timer_frames[g_state.game_timer_index];
  if (!frame.begun) {
    BeginGameFrame(&g_state, &frame);
  }
  context->End(frame.stamps[GAME_STAMP_FIRST_DRAW].Get());
  frame.has_first_draw = true;
  g_game_frame_open.store(true, std::memory_order_relaxed);
}

// Present event callback, registered before the add-on's own present handler (addon.cpp), so it runs before the HUD-less
// replay and ReShade's effects: closes this frame, reads the oldest frame without flushing or waiting, opens the next.
inline void OnGameFramePresent(reshade::api::command_queue* queue, reshade::api::swapchain* /*swapchain*/,
                               const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                               uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  if (queue->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  auto* const context =
      reinterpret_cast<ID3D11DeviceContext*>(queue->get_immediate_command_list()->get_native());  // NOLINT(performance-no-int-to-ptr)
  const auto now = std::chrono::steady_clock::now();
  const std::unique_lock lock(g_state.mutex);
  g_game_frame_open.store(false, std::memory_order_relaxed);
  if (g_state.game_timer_last_present != std::chrono::steady_clock::time_point{}) {
    const auto frame_ms = std::chrono::duration<float, std::milli>(now - g_state.game_timer_last_present).count();
    g_state.status.game_frame_ms += 0.1f * (frame_ms - g_state.status.game_frame_ms);
  }
  g_state.game_timer_last_present = now;
  if (!EnsureGameTimer(&g_state, context)) return;
  GameTimerFrame11& frame = g_state.game_timer_frames[g_state.game_timer_index];
  if (!frame.begun) {
    BeginGameFrame(&g_state, &frame);
    return;
  }
  if (!frame.has_first_draw) return;  // no game draw since the last present: the frame stays open
  context->End(frame.stamps[GAME_STAMP_PRESENT].Get());
  context->End(frame.disjoint.Get());
  frame.begun = false;
  frame.pending = true;
  g_state.game_timer_index = (g_state.game_timer_index + 1u) % GAME_TIMER_FRAMES;
  GameTimerFrame11& oldest = g_state.game_timer_frames[g_state.game_timer_index];
  D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint_data = {};
  bool complete = oldest.pending
                  && context->GetData(oldest.disjoint.Get(), &disjoint_data, sizeof(disjoint_data),
                                      D3D11_ASYNC_GETDATA_DONOTFLUSH)
                         == S_OK
                  && disjoint_data.Disjoint == FALSE && disjoint_data.Frequency != 0u;
  std::array<uint64_t, 3> stamps = {};
  for (size_t stamp = 0u; complete && stamp < stamps.size(); ++stamp) {
    complete = context->GetData(oldest.stamps[stamp].Get(), &stamps[stamp], sizeof(uint64_t), D3D11_ASYNC_GETDATA_DONOTFLUSH)
               == S_OK;
  }
  if (complete) {
    const double ticks_to_ms = 1000.0 / static_cast<double>(disjoint_data.Frequency);
    const auto between_ms = static_cast<float>(static_cast<double>(stamps[GAME_STAMP_FIRST_DRAW] - stamps[GAME_STAMP_START]) * ticks_to_ms);
    const auto game_ms = static_cast<float>(static_cast<double>(stamps[GAME_STAMP_PRESENT] - stamps[GAME_STAMP_FIRST_DRAW]) * ticks_to_ms);
    g_state.status.game_between_ms += 0.1f * (between_ms - g_state.status.game_between_ms);
    g_state.status.game_gpu_ms += 0.1f * (game_ms - g_state.status.game_gpu_ms);
  }
  BeginGameFrame(&g_state, &oldest);  // the oldest slot becomes the next frame; results not ready by now are dropped
}

// The presenter's child window never takes input: mouse and keyboard stay with the game window under it.
inline LRESULT CALLBACK ChildWindowProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param) {
  switch (message) {
    case WM_NCHITTEST:
      return HTTRANSPARENT;
    case WM_ERASEBKGND:
      return 1;
    default:
      break;
  }
  return DefWindowProcW(hwnd, message, w_param, l_param);
}

// Reflex low latency belongs to DLSS-G only: it is switched off whenever DLSS-G is not the selected mode (Streamline
// stays loaded, Q10).
inline void ReflexOffUnlessDlssg(State* state) {
  if (!state->reflex_low_latency || state->reflex_set_options == nullptr || DlssgRequested()) return;
  sl::ReflexOptions reflex_options = {};
  reflex_options.mode = sl::ReflexMode::eOff;
  if (state->reflex_set_options(reflex_options) == sl::Result::eOk) {
    state->reflex_low_latency = false;
  }
}

// M17: applies the RTX 40 midpoint fix once the plug-in cap and the provider check are lifted, until DLSS-G first turns
// on (the provider compiles its kernels then). Retries only while the provider is not loaded or not filled in yet.
// Present thread; Win32 calls only.
inline void ApplyMidpointFix() {
  auto& status = g_state.status;
  if (g_state.mfg_midpoint_closed || status.mfg_plugin != mfg::PatchState::PATCHED
      || (status.mfg_midpoint != mfg::PatchState::NOT_LOADED && status.mfg_midpoint != mfg::PatchState::NOT_READY)
      || static_cast<mfg::PatchState>(mfg::g_provider_state.load(std::memory_order_acquire))
             != mfg::PatchState::PATCHED) {
    return;
  }
  const HMODULE provider = mfg::g_provider_module.load(std::memory_order_relaxed);
  status.mfg_midpoint = mfg::PatchTemporalKernel(provider, &status.mfg_midpoint_detail);
  if (status.mfg_midpoint == mfg::PatchState::PATCHED) {
    g_state.mfg_midpoint_module = provider;
  }
}

// Releases everything tied to one game swapchain. The presenter device and queue stay (see State).
inline void TeardownSwapchain(State* state) {
  ReflexOffUnlessDlssg(state);
  // DLSS-G is switched off before its swapchain goes, as on a mode change; Streamline itself stays loaded (Q10).
  if (state->dlssg_on && state->dlssg_set_options != nullptr) {
    sl::DLSSGOptions off_options = {};
    off_options.mode = sl::DLSSGMode::eOff;
    state->dlssg_set_options(sl::ViewportHandle(0u), off_options);
  }
  state->dlssg_on = false;
  state->complete_streak = 0u;
  state->history_reset = true;
  state->fsrfg_enabled = false;
  // The contexts are gone: their chosen providers no longer apply (the enumerated versions stay for the next setup).
  state->status.fsrfg_swapchain_provider.clear();
  state->status.fsrfg_fg_provider.clear();
  if (state->presenter.swapchain != nullptr) {
    WaitPresenterIdle(&state->presenter);
  }
  // FSR frame generation in the M5 order: generation off, its context, the swapchain's queued presents, the swapchain
  // context; the swapchain reference is released below.
  if (state->ffx_fg_context != nullptr) {
    ffxConfigureDescFrameGeneration disable = {
        .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION, .pNext = nullptr},
        .swapChain = state->presenter.swapchain.Get(),
        .frameGenerationEnabled = false,
    };
    state->ffx.configure(&state->ffx_fg_context, &disable.header);
    state->ffx.destroy_context(&state->ffx_fg_context, nullptr);
    state->ffx_fg_context = nullptr;
  }
  if (state->ffx_swapchain_context != nullptr) {
    ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait_for_presents = {
        .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12, .pNext = nullptr},
    };
    state->ffx.dispatch(&state->ffx_swapchain_context, &wait_for_presents.header);
    state->ffx.destroy_context(&state->ffx_swapchain_context, nullptr);
    state->ffx_swapchain_context = nullptr;
  }
  state->swapchain_from_ffx = false;
  state->ffx_async = false;
  state->presenter.swapchain.Reset();
  state->swapchain_from_streamline = false;
  state->presenter.shared_texture.Reset();
  state->presenter.shared_fence.Reset();
  if (state->child_hwnd != nullptr) {
    // DestroyWindow works only on the window's own thread; elsewhere the game's message loop destroys it on WM_CLOSE.
    if (GetWindowThreadProcessId(state->child_hwnd, nullptr) == GetCurrentThreadId()) {
      DestroyWindow(state->child_hwnd);
    } else {
      PostMessageW(state->child_hwnd, WM_CLOSE, 0u, 0);
    }
  }
  state->child_hwnd = nullptr;
  state->shared = {};
  state->shared_spare_texture.Reset();
  state->shared_spare_handle.reset();
  state->shared_spare_texture12.Reset();
  state->shared_srv.Reset();
  state->shared_spare_srv.Reset();
  state->slot_frame = UINT64_MAX;
  state->inputs = {};
  state->back_buffer11 = nullptr;
  state->game_swapchain = nullptr;
  state->game_hwnd = nullptr;
  state->status.width = 0u;
  state->status.height = 0u;
  state->status.format = DXGI_FORMAT_UNKNOWN;
}

// destroy_swapchain fires before ResizeBuffers and before the final release; the presenter rebuilds on the next present.
inline void OnDestroySwapchain(reshade::api::swapchain* swapchain) {
  void* const game_swapchain = reinterpret_cast<void*>(swapchain->get_native());  // NOLINT(performance-no-int-to-ptr)
  const std::unique_lock lock(g_state.mutex);
  if (g_state.game_swapchain != game_swapchain) return;
  TeardownSwapchain(&g_state);
  g_state.failed = false;
}

// The present event runs on the present thread before ReShade renders its effects, so before reshade_present.
inline void OnPresent(reshade::api::swapchain* swapchain) {
  if (g_framegen_mode < 0.5f) return;
  const reshade::api::color_space color_space = swapchain->get_color_space();
  void* const game_swapchain = reinterpret_cast<void*>(swapchain->get_native());  // NOLINT(performance-no-int-to-ptr)
  const std::unique_lock lock(g_state.mutex);
  g_state.color_space_swapchain = game_swapchain;
  g_state.game_color_space = color_space;
}

inline void OnReShadePresent(reshade::api::effect_runtime* runtime) {
  // A skip is armed only by this frame's successful presenter present (below); anything earlier fails open.
  g_skip_present_of.store(nullptr, std::memory_order_relaxed);
  // GPU gating must know the adapter even while frame generation is off (a saved DLSS selection migrates to FSR).
  reshade::api::device* const device = runtime->get_device();
  DetectGpuKindOnce(device);
  if (g_framegen_mode < 0.5f) {
    const std::unique_lock lock(g_state.mutex);
    if (g_state.child_hwnd != nullptr || g_state.presenter.swapchain != nullptr) {
      TeardownSwapchain(&g_state);
    }
    ReflexOffUnlessDlssg(&g_state);
    g_state.failed = false;
    g_state.status.reason = Reason::OFF;
    return;
  }
  const auto present_start = std::chrono::steady_clock::now();
  // Lock rule: every ReShade API call happens before the lock; under it only native D3D11/D3D12/DXGI and window calls.
  const bool is_d3d11 = device->get_api() == reshade::api::device_api::d3d11;
  const reshade::api::resource back_buffer = runtime->get_current_back_buffer();
  const reshade::api::resource_desc back_buffer_desc = device->get_resource_desc(back_buffer);
  auto* const game_swapchain = reinterpret_cast<IDXGISwapChain*>(runtime->get_native());  // NOLINT(performance-no-int-to-ptr)
  const auto game_hwnd = static_cast<HWND>(runtime->get_hwnd());
  auto* const native_device = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
  auto* const back_buffer11 = reinterpret_cast<ID3D11Resource*>(back_buffer.handle);  // NOLINT(performance-no-int-to-ptr)

  // Flip-model formats; the presenter and the shared texture use the UNORM member of an sRGB back buffer's group.
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  switch (static_cast<DXGI_FORMAT>(back_buffer_desc.texture.format)) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      format = DXGI_FORMAT_B8G8R8A8_UNORM;
      break;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      format = DXGI_FORMAT_R8G8B8A8_UNORM;
      break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
      format = DXGI_FORMAT_R10G10B10A2_UNORM;
      break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      break;
    default:
      break;
  }
  BOOL exclusive_fullscreen = FALSE;
  if (is_d3d11) {
    game_swapchain->GetFullscreenState(&exclusive_fullscreen, nullptr);
  }
  // The child window must be created and destroyed on the game window's thread (Sora 2nd presents on it).
  const bool on_window_thread = GetWindowThreadProcessId(game_hwnd, nullptr) == GetCurrentThreadId();
  const bool minimized = IsIconic(game_hwnd) != FALSE;
  RECT client_rect = {};
  GetClientRect(game_hwnd, &client_rect);
  const uint32_t width = back_buffer_desc.texture.width;
  const uint32_t height = back_buffer_desc.texture.height;

  struct DeferredLogs {
    std::vector<std::string> lines;
    ~DeferredLogs() {
      for (const auto& line : lines) {
        NoteLog(line);
      }
    }
  } deferred_logs;
  const std::unique_lock lock(g_state.mutex);
  // No present event seen for this swapchain yet (first frame after creation): wait one frame for its color space.
  if (g_state.color_space_swapchain != game_swapchain) return;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  Reason unsupported_color_space = Reason::PRESENTING;
  switch (g_state.game_color_space) {
    case reshade::api::color_space::hdr10_st2084:
      color_space = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
      break;
    case reshade::api::color_space::extended_srgb_linear:
      unsupported_color_space = Reason::SCRGB_UNSUPPORTED;
      break;
    case reshade::api::color_space::hdr10_hlg:
      unsupported_color_space = Reason::UNSUPPORTED_COLOR_SPACE;
      break;
    default:
      // sRGB and unknown present as SDR.
      break;
  }
  const auto set_reason = [](Reason reason, HRESULT hr) {
    g_state.status.reason = reason;
    g_state.status.last_hr = static_cast<uint32_t>(hr);
    g_state.status.failure = g_state.presenter.failure;
    if (reason == g_state.logged_reason) return;
    g_state.logged_reason = reason;
    NoteLog(std::format("presenter {} hr=0x{:08x} {}x{} format={} color_space={} failure={}",
                        ReasonName(reason), static_cast<uint32_t>(hr), g_state.status.width, g_state.status.height,
                        static_cast<uint32_t>(g_state.status.format), static_cast<uint32_t>(g_state.status.color_space),
                        g_state.presenter.failure));
  };
  const auto fail = [&](Reason reason, HRESULT hr) {
    TeardownSwapchain(&g_state);
    g_state.failed = true;
    set_reason(reason, hr);
  };
  if (g_state.failed) return;
  Reason blocked = Reason::PRESENTING;
  if (!is_d3d11) {
    blocked = Reason::NOT_D3D11;
  } else if (unsupported_color_space != Reason::PRESENTING) {
    blocked = unsupported_color_space;
  } else if (format == DXGI_FORMAT_UNKNOWN) {
    blocked = Reason::UNSUPPORTED_FORMAT;
  } else if (exclusive_fullscreen != FALSE) {
    blocked = Reason::EXCLUSIVE_FULLSCREEN;
  } else if (!on_window_thread) {
    blocked = Reason::NOT_WINDOW_THREAD;
  }
  if (blocked != Reason::PRESENTING) {
    TeardownSwapchain(&g_state);
    set_reason(blocked, S_OK);
    return;
  }
  if (minimized) return;

  const bool mirrors_swapchain = g_state.presenter.swapchain != nullptr && g_state.game_swapchain == game_swapchain
                                 && g_state.game_hwnd == game_hwnd && g_state.status.width == width
                                 && g_state.status.height == height && g_state.status.format == format
                                 && g_state.status.color_space == color_space
                                 && !(DlssgRequested() && !g_state.streamline_attempted)
                                 && !(FsrfgRequested() && !g_state.ffx_attempted)
                                 && g_state.swapchain_from_ffx == (FsrfgRequested() && g_state.ffx_ready)
                                 && (!g_state.swapchain_from_ffx || g_state.ffx_async == (g_fsr_async >= 0.5f))
                                 && g_state.swapchain_from_streamline
                                        == (g_state.streamline_factory != nullptr && !(FsrfgRequested() && g_state.ffx_ready));
  if (!mirrors_swapchain) {
    TeardownSwapchain(&g_state);
    if (g_state.presenter.device == nullptr) {
      Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
      Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
      HRESULT hr = native_device->QueryInterface(IID_PPV_ARGS(dxgi_device.GetAddressOf()));
      if (SUCCEEDED(hr)) {
        hr = dxgi_device->GetAdapter(adapter.GetAddressOf());
      }
      if (SUCCEEDED(hr)) {
        hr = native_device->QueryInterface(IID_PPV_ARGS(g_state.device11.ReleaseAndGetAddressOf()));
      }
      if (SUCCEEDED(hr)) {
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        g_state.device11->GetImmediateContext(context.GetAddressOf());
        hr = context.As(&g_state.context11);
      }
      if (SUCCEEDED(hr)) {
        hr = CreatePresenterDevice(adapter.Get(), &g_state.presenter);
      }
      // ReShade's D3D12GetInterface hook only forwards; a ReShade-wrapped device here would let ReShade wrap the
      // presenter's queue and swapchain, so it is refused.
      ID3D12Device* presenter_device = g_state.presenter.device.Get();
      if (SUCCEEDED(hr) && renodx::utils::directx::NativeFromReShadeProxy(&presenter_device)) {
        g_state.presenter = {};
        fail(Reason::PRESENTER_DEVICE_WRAPPED, E_NOINTERFACE);
        return;
      }
      if (SUCCEEDED(hr)) {
        // The game folder's dxgi.dll is ReShade. A factory from System32's dxgi.dll, loaded by full path (a bare name
        // returns the loaded ReShade module), keeps ReShade off the presenter's swapchain. The module stays loaded.
        hr = E_NOINTERFACE;
        std::array<wchar_t, MAX_PATH> system_directory = {};
        const UINT system_length = GetSystemDirectoryW(system_directory.data(), static_cast<UINT>(system_directory.size()));
        HMODULE system_dxgi = nullptr;
        if (system_length != 0u && system_length < system_directory.size()) {
          system_dxgi = LoadLibraryExW((std::filesystem::path(system_directory.data()) / L"dxgi.dll").c_str(), nullptr,
                                       LOAD_LIBRARY_SEARCH_SYSTEM32);
        }
        if (system_dxgi != nullptr) {
          const auto create_factory =
              reinterpret_cast<decltype(&CreateDXGIFactory2)>(GetProcAddress(system_dxgi, "CreateDXGIFactory2"));
          if (create_factory != nullptr) {
            hr = create_factory(0u, IID_PPV_ARGS(g_state.factory.ReleaseAndGetAddressOf()));
          }
        }
      }
      if (SUCCEEDED(hr)) {
        HANDLE consumed_handle = nullptr;
        hr = g_state.presenter.device->CreateSharedHandle(g_state.presenter.frame_fence.Get(), nullptr, GENERIC_ALL, nullptr,
                                                          &consumed_handle);
        const UniqueHandle consumed_handle_owner(consumed_handle);
        if (SUCCEEDED(hr)) {
          hr = g_state.device11->OpenSharedFence(consumed_handle, IID_PPV_ARGS(g_state.consumed_fence11.ReleaseAndGetAddressOf()));
        }
      }
      if (FAILED(hr)) {
        g_state.presenter = {};
        g_state.consumed_fence11.Reset();
        fail(Reason::DEVICE_FAILED, hr);
        return;
      }
    }
    // DLSS-G requested: Streamline loads once from the add-on's folder, binds to the presenter device and is never shut
    // down (Q10). The presenting queue is recreated through Streamline's device proxy, the only queue DLSS-G tracks
    // (M1b). On any failure the presenter keeps presenting without frame generation.
    if (DlssgRequested() && !g_state.streamline_attempted) {
      g_state.streamline_attempted = true;
      const auto streamline_failed = [](DlssgReason reason, const std::string& failure) {
        g_state.status.dlssg_reason = reason;
        g_state.status.dlssg_failure = failure;
      };
      // MFG-1: RTX 40 (Ada) only. The plug-in cap is lifted after slInit loads the plug-ins and before slSetD3DDevice
      // starts them; the provider's check when NGX loads it (notification) or right after slSetD3DDevice (already loaded);
      // the midpoint fix right after, or lazily before DLSS-G first turns on.
      g_state.status.mfg_architecture = mfg::AdapterArchitecture(g_state.presenter.device->GetAdapterLuid());
      const bool mfg_ada = g_state.status.mfg_architecture == mfg::ARCHITECTURE_ADA;
      if (mfg_ada) {
        g_state.status.mfg_midpoint = mfg::PatchState::NOT_LOADED;
        mfg::WatchProviderLoads();
      }
      g_state.streamline = LoadStreamline({}, &OnStreamlineLog, sl::LogLevel::eDefault);
      if (!g_state.streamline.failure.empty()) {
        streamline_failed(DlssgReason::STREAMLINE_FAILED, g_state.streamline.failure);
      } else {
        if (mfg_ada) {
          g_state.status.mfg_plugin = mfg::PatchStreamlinePlugin(&g_state.status.mfg_plugin_maximum);
        }
        const sl::Result device_result = g_state.streamline.set_d3d_device(g_state.presenter.device.Get());
        if (mfg_ada) {
          mfg::InspectLoadedProviders();
          ApplyMidpointFix();
        }
        LUID luid = g_state.presenter.device->GetAdapterLuid();
        sl::AdapterInfo adapter_info = {};
        adapter_info.deviceLUID = reinterpret_cast<uint8_t*>(&luid);
        adapter_info.deviceLUIDSizeInBytes = sizeof(luid);
        const sl::Result support_result = g_state.streamline.is_feature_supported(sl::kFeatureDLSS_G, adapter_info);
        if (device_result != sl::Result::eOk) {
          streamline_failed(DlssgReason::DEVICE_FAILED, std::format("slSetD3DDevice result={}", static_cast<int>(device_result)));
        } else if (support_result != sl::Result::eOk) {
          streamline_failed(DlssgReason::UNSUPPORTED, std::format("slIsFeatureSupported(DLSS-G) result={}", static_cast<int>(support_result)));
        } else {
          void* device_interface = g_state.presenter.device.Get();
          Microsoft::WRL::ComPtr<ID3D12Device> device_proxy;
          if (g_state.streamline.upgrade_interface(&device_interface) == sl::Result::eOk
              && device_interface != g_state.presenter.device.Get()) {
            device_proxy.Attach(static_cast<ID3D12Device*>(device_interface));
          }
          void* native_queue = nullptr;
          if (device_proxy != nullptr) {
            const D3D12_COMMAND_QUEUE_DESC queue_desc = {
                .Type = D3D12_COMMAND_LIST_TYPE_DIRECT,
                .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
                .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
                .NodeMask = 0u,
            };
            Microsoft::WRL::ComPtr<ID3D12CommandQueue> proxy_queue;
            if (SUCCEEDED(device_proxy->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(proxy_queue.GetAddressOf())))
                && g_state.streamline.get_native_interface(proxy_queue.Get(), &native_queue) != sl::Result::eOk) {
              native_queue = nullptr;
            }
          }
          void* factory_interface = g_state.factory.Get();
          Microsoft::WRL::ComPtr<IDXGIFactory2> factory_proxy;
          if (native_queue != nullptr && g_state.streamline.upgrade_interface(&factory_interface) == sl::Result::eOk
              && factory_interface != g_state.factory.Get()) {
            factory_proxy.Attach(static_cast<IDXGIFactory2*>(factory_interface));
          }
          const auto resolve = [](sl::Feature feature, const char* function_name) {
            void* function = nullptr;
            const sl::Result function_result = g_state.streamline.get_feature_function(feature, function_name, function);
            return (function_result == sl::Result::eOk ? function : nullptr);
          };
          g_state.dlssg_set_options = reinterpret_cast<PFun_slDLSSGSetOptions*>(resolve(sl::kFeatureDLSS_G, "slDLSSGSetOptions"));
          g_state.dlssg_get_state = reinterpret_cast<PFun_slDLSSGGetState*>(resolve(sl::kFeatureDLSS_G, "slDLSSGGetState"));
          g_state.reflex_set_options = reinterpret_cast<PFun_slReflexSetOptions*>(resolve(sl::kFeatureReflex, "slReflexSetOptions"));
          g_state.reflex_sleep = reinterpret_cast<PFun_slReflexSleep*>(resolve(sl::kFeatureReflex, "slReflexSleep"));
          g_state.pcl_set_marker = reinterpret_cast<PFun_slPCLSetMarker*>(resolve(sl::kFeaturePCL, "slPCLSetMarker"));
          const bool functions_ready = g_state.dlssg_set_options != nullptr && g_state.dlssg_get_state != nullptr
                                       && g_state.reflex_set_options != nullptr && g_state.reflex_sleep != nullptr
                                       && g_state.pcl_set_marker != nullptr;
          if (native_queue != nullptr) {
            // The queue made by CreatePresenterDevice is idle (no swapchain exists here); the native queue returned with a
            // reference the caller owns replaces it for the process.
            WaitPresenterIdle(&g_state.presenter);
            g_state.presenter.queue.Attach(static_cast<ID3D12CommandQueue*>(native_queue));
          }
          if (device_proxy == nullptr || native_queue == nullptr || factory_proxy == nullptr || !functions_ready) {
            streamline_failed(DlssgReason::DEVICE_FAILED,
                              std::format("proxy device={} queue={} factory={} functions={}", device_proxy != nullptr,
                                          native_queue != nullptr, factory_proxy != nullptr, functions_ready));
          } else {
            g_state.streamline_device = device_proxy;
            g_state.streamline_factory = factory_proxy;
            sl::DLSSGState caps = {};
            if (g_state.dlssg_get_state(sl::ViewportHandle(0u), caps, nullptr) == sl::Result::eOk) {
              g_state.status.dlssg_frames_max = caps.numFramesToGenerateMax;
              g_state.status.dlssg_dynamic_supported = caps.bIsDynamicMFGSupported == sl::Boolean::eTrue;
            }
          }
        }
      }
    }
    // FSR requested: the FidelityFX loader loads once from the add-on's folder (signature-checked, no preload: M1b) and
    // stays loaded. The prepare dispatch gets its own command list on the presenter device (M5).
    if (FsrfgRequested() && !g_state.ffx_attempted) {
      g_state.ffx_attempted = true;
      g_state.ffx = LoadFfx({}, false);
      HRESULT ffx_hr = (g_state.ffx.failure.empty() ? S_OK : E_FAIL);
      for (auto& allocator : g_state.ffx_prepare_allocators) {
        if (FAILED(ffx_hr)) break;
        ffx_hr = g_state.presenter.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                                  IID_PPV_ARGS(allocator.GetAddressOf()));
      }
      if (SUCCEEDED(ffx_hr)) {
        ffx_hr = g_state.presenter.device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                             g_state.ffx_prepare_allocators[0].Get(), nullptr,
                                                             IID_PPV_ARGS(g_state.ffx_prepare_list.GetAddressOf()));
      }
      if (SUCCEEDED(ffx_hr)) {
        ffx_hr = g_state.ffx_prepare_list->Close();
      }
      if (SUCCEEDED(ffx_hr)) {
        ffx_hr = g_state.presenter.device->CreateFence(0u, D3D12_FENCE_FLAG_NONE,
                                                       IID_PPV_ARGS(g_state.ffx_prepare_fence.GetAddressOf()));
      }
      g_state.ffx_prepare_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
      g_state.ffx_ready = SUCCEEDED(ffx_hr) && g_state.ffx_prepare_event != nullptr;
      if (g_state.ffx_ready) {
        g_state.ffx_counter.dispatch = g_state.ffx.dispatch;
        g_state.ffx_counter.context = &g_state.ffx_fg_context;
        g_state.status.fsrfg_swapchain_versions =
            QueryFfxVersions(g_state.ffx, g_state.presenter.device.Get(),
                             FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12);
        g_state.status.fsrfg_fg_versions = QueryFfxVersions(
            g_state.ffx, g_state.presenter.device.Get(), FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION);
        deferred_logs.lines.push_back(std::format("ffx versions swapchain='{}' fg='{}'",
                                                  g_state.status.fsrfg_swapchain_versions, g_state.status.fsrfg_fg_versions));
      } else {
        g_state.status.fsrfg_failure =
            (g_state.ffx.failure.empty() ? std::format("prepare list hr=0x{:08x}", static_cast<uint32_t>(ffx_hr)) : g_state.ffx.failure);
      }
    }
    static const HMODULE window_module = [] {
      HMODULE module = nullptr;
      GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&ChildWindowProc), &module);
      const WNDCLASSEXW window_class = {
          .cbSize = sizeof(WNDCLASSEXW),
          .style = 0u,
          .lpfnWndProc = ChildWindowProc,
          .cbClsExtra = 0,
          .cbWndExtra = 0,
          .hInstance = module,
          .hIcon = nullptr,
          .hCursor = nullptr,
          .hbrBackground = nullptr,
          .lpszMenuName = nullptr,
          .lpszClassName = CHILD_WINDOW_CLASS,
          .hIconSm = nullptr,
      };
      RegisterClassExW(&window_class);
      return module;
    }();
    g_state.child_hwnd = CreateWindowExW(WS_EX_NOPARENTNOTIFY, CHILD_WINDOW_CLASS, L"",
                                         WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPSIBLINGS, 0, 0, client_rect.right,
                                         client_rect.bottom, game_hwnd, nullptr, window_module, nullptr);
    if (g_state.child_hwnd == nullptr) {
      fail(Reason::WINDOW_FAILED, HRESULT_FROM_WIN32(GetLastError()));
      return;
    }
    // Swapchain kind: FSR uses its frame interpolation swapchain on the System32 factory and the presenter queue (M5);
    // otherwise Streamline's factory proxy once Streamline is usable (DLSS-G switched with slDLSSGSetOptions), else the
    // plain factory.
    const bool use_ffx = FsrfgRequested() && g_state.ffx_ready;
    const bool use_streamline = !use_ffx && g_state.streamline_factory != nullptr;
    HRESULT hr = S_OK;
    if (use_ffx) {
      if (g_state.status.fsrfg_swapchain_versions.empty()) {
        g_state.status.fsrfg_swapchain_versions =
            QueryFfxVersions(g_state.ffx, g_state.presenter.device.Get(),
                             FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12);
      }
      if (g_state.status.fsrfg_fg_versions.empty()) {
        g_state.status.fsrfg_fg_versions = QueryFfxVersions(
            g_state.ffx, g_state.presenter.device.Get(), FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION);
      }
      DXGI_SWAP_CHAIN_DESC1 swapchain_desc = PresenterSwapchainDesc(g_state.factory.Get(), width, height, format, &g_state.presenter);
      IDXGISwapChain4* ffx_swapchain = nullptr;
      ffxCreateContextDescFrameGenerationSwapChainVersionDX12 swapchain_version = {
          .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12, .pNext = nullptr},
          .version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION,
      };
      ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 swapchain_create = {
          .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12,
                     .pNext = &swapchain_version.header},
          .swapchain = &ffx_swapchain,
          .hwnd = g_state.child_hwnd,
          .desc = &swapchain_desc,
          .fullscreenDesc = nullptr,
          .dxgiFactory = g_state.factory.Get(),
          .gameQueue = g_state.presenter.queue.Get(),
      };
      ffxReturnCode_t ffx_result = g_state.ffx.create_context(&g_state.ffx_swapchain_context, &swapchain_create.header, nullptr);
      if (ffx_result == FFX_API_RETURN_OK) {
        g_state.presenter.swapchain.Attach(ffx_swapchain);
        g_state.status.fsrfg_swapchain_provider =
            QueryFfxProviderVersion(g_state.ffx, &g_state.ffx_swapchain_context);
        hr = ApplyPresenterColorSpace(color_space, &g_state.presenter);
      }
      if (ffx_result == FFX_API_RETURN_OK && SUCCEEDED(hr)) {
        // The games' depth is inverted (their DLSS init reports it); the camera module's reading is used once it has one.
        bool depth_inverted = true;
        {
          const std::shared_lock camera_lock(camera::g_state.mutex);
          if (camera::g_state.promotions != 0u) {
            depth_inverted = camera::g_state.current.depth_inverted;
          }
        }
        ffxCreateContextDescFrameGenerationVersion frame_generation_version = {
            .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION, .pNext = nullptr},
            .version = FFX_FRAMEGENERATION_VERSION,
        };
        ffxCreateBackendDX12Desc backend = {
            .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12, .pNext = &frame_generation_version.header},
            .device = g_state.presenter.device.Get(),
        };
        // The HUD-less input is a typeless texture; its view format is the back buffer's.
        ffxCreateContextDescFrameGenerationHudless hudless_format = {
            .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS, .pNext = &backend.header},
            .hudlessBackBufferFormat = ffxApiGetSurfaceFormatDX12(format),
        };
        g_state.ffx_async = g_fsr_async >= 0.5f;
        ffxCreateContextDescFrameGeneration frame_generation_create = {
            .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, .pNext = &hudless_format.header},
            .flags = (depth_inverted ? static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED) : 0u)
                     | (color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                            ? static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE)
                            : 0u)
                     | (g_motion_jittered >= 0.5f
                            ? static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION)
                            : 0u)
                     | (g_state.ffx_async ? static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_ASYNC_WORKLOAD_SUPPORT)
                                          : 0u),
            .displaySize = {.width = width, .height = height},
            .maxRenderSize = {.width = width, .height = height},
            .backBufferFormat = ffxApiGetSurfaceFormatDX12(format),
        };
        ffx_result = g_state.ffx.create_context(&g_state.ffx_fg_context, &frame_generation_create.header, nullptr);
        if (ffx_result == FFX_API_RETURN_OK) {
          g_state.status.fsrfg_fg_provider = QueryFfxProviderVersion(g_state.ffx, &g_state.ffx_fg_context);
          deferred_logs.lines.push_back(std::format("ffx providers swapchain='{}' fg='{}'",
                                                    g_state.status.fsrfg_swapchain_provider, g_state.status.fsrfg_fg_provider));
        }
      }
      if (ffx_result != FFX_API_RETURN_OK) {
        g_state.status.fsrfg_failure = std::format("ffxCreateContext result={}", ffx_result);
        hr = E_FAIL;
      }
    } else {
      IDXGIFactory2* const swapchain_factory = (use_streamline ? g_state.streamline_factory.Get() : g_state.factory.Get());
      hr = CreatePresenterSwapchain(swapchain_factory, g_state.child_hwnd, width, height, format, color_space, &g_state.presenter);
    }
    if (FAILED(hr)) {
      fail(Reason::SWAPCHAIN_FAILED, hr);
      return;
    }
    g_state.swapchain_from_streamline = use_streamline;
    g_state.swapchain_from_ffx = use_ffx;
    hr = CreateSharedFrame11(g_state.device11.Get(), width, height, format, &g_state.shared);
    if (SUCCEEDED(hr)) {
      hr = OpenSharedFrame(g_state.shared.texture_handle.get(), g_state.shared.fence_handle.get(), &g_state.presenter);
    }
    if (SUCCEEDED(hr)) {
      hr = CreateSharedTexture11(g_state.device11.Get(), width, height, format,
                                 static_cast<UINT>(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE),
                                 &g_state.shared_spare_texture, &g_state.shared_spare_handle);
    }
    if (SUCCEEDED(hr)) {
      hr = g_state.presenter.device->OpenSharedHandle(g_state.shared_spare_handle.get(),
                                                      IID_PPV_ARGS(g_state.shared_spare_texture12.ReleaseAndGetAddressOf()));
    }
    if (FAILED(hr)) {
      fail(Reason::SHARED_FRAME_FAILED, hr);
      return;
    }
    g_state.game_swapchain = game_swapchain;
    g_state.game_hwnd = game_hwnd;
    g_state.status.width = width;
    g_state.status.height = height;
    g_state.status.format = format;
    g_state.status.color_space = color_space;
  }
  // The child follows the game's client area; DXGI stretches the presenter swapchain to it as it does the game's own.
  RECT child_rect = {};
  GetClientRect(g_state.child_hwnd, &child_rect);
  if (child_rect.right != client_rect.right || child_rect.bottom != client_rect.bottom) {
    SetWindowPos(g_state.child_hwnd, nullptr, 0, 0, client_rect.right, client_rect.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
  }
  g_state.back_buffer11 = back_buffer11;
  // The frame and this frame's inputs use the set the presenter released two presents ago.
  AcquireFrameSlot(&g_state);
  MarkGpuSpan(&g_state, GpuSpan::PRESENT_WORK, false);
  g_state.context11->CopyResource(g_state.shared.texture.Get(), back_buffer11);
  // M13: the Difference view and DLSS-G's UI layer compare this frame's copy with its HUD-less image (the swapchain buffer
  // has no shader usage, BufferUsage 0x20). Both run before the signal, so the presenter sees them with the frame.
  const bool difference_wanted = g_presenter_view >= 1.5f;
  const bool ui_wanted = DlssgRequested() && g_dlssg_ui_recomposition >= 0.5f;
  if ((difference_wanted || ui_wanted) && g_state.inputs.replayed_frame == g_state.status.presented_frames) {
    auto& inputs = g_state.inputs;
    HRESULT views_hr = EnsureShaderResourceView11(g_state.device11.Get(), g_state.shared.texture.Get(), g_state.status.format,
                                                  &g_state.shared_srv);
    if (SUCCEEDED(views_hr)) {
      views_hr = EnsureShaderResourceView11(g_state.device11.Get(), inputs.hudless.texture.Get(), g_state.status.format,
                                            &inputs.hudless_srv);
    }
    const auto extract = [&](const char* what, SharedInput* output, DXGI_FORMAT output_format,
                             Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>* output_uav,
                             Microsoft::WRL::ComPtr<ID3D11ComputeShader>* shader, const auto& shader_code) {
      HRESULT hr = views_hr;
      if (SUCCEEDED(hr)) {
        hr = EnsureSharedInput(output, g_state.status.width, g_state.status.height, output_format,
                               static_cast<UINT>(D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE));
      }
      if (SUCCEEDED(hr)) {
        hr = EnsureUnorderedAccessView11(g_state.device11.Get(), output->texture.Get(), output_uav);
      }
      if (SUCCEEDED(hr) && *shader == nullptr) {
        hr = g_state.device11->CreateComputeShader(shader_code.data(), shader_code.size(), nullptr,
                                                   shader->ReleaseAndGetAddressOf());
      }
      if (FAILED(hr)) {
        g_state.status.compute_failure = std::format("{} hr=0x{:08x}", what, static_cast<uint32_t>(hr));
        return false;
      }
      DispatchCompute11(g_state.context11.Get(), shader->Get(), {g_state.shared_srv.Get(), inputs.hudless_srv.Get()},
                        output_uav->Get(), (g_state.status.width + 7u) / 8u, (g_state.status.height + 7u) / 8u);
      return true;
    };
    if (difference_wanted
        && extract("difference", &inputs.difference, g_state.status.format, &inputs.difference_uav, &inputs.difference_cs,
                   __framegen_difference)) {
      inputs.difference_frame = g_state.status.presented_frames;
    }
    if (ui_wanted
        && extract("UI layer", &inputs.ui, DXGI_FORMAT_R16G16B16A16_FLOAT, &inputs.ui_uav, &inputs.ui_cs,
                   __framegen_ui_layer)) {
      inputs.ui_frame = g_state.status.presented_frames;
    }
  }
  MarkGpuSpan(&g_state, GpuSpan::PRESENT_WORK, true);
  g_state.shared.fence_value += 1u;
  HRESULT present_hr = g_state.context11->Signal(g_state.shared.fence.Get(), g_state.shared.fence_value);
  g_state.context11->Flush();
  for (SharedInput* input :
       {&g_state.inputs.hudless, &g_state.inputs.depth, &g_state.inputs.motion, &g_state.inputs.difference, &g_state.inputs.ui}) {
    if (input->texture == nullptr || input->texture12 != nullptr || input->open_failed) continue;
    const HRESULT open_hr = g_state.presenter.device->OpenSharedHandle(input->handle.get(), IID_PPV_ARGS(input->texture12.GetAddressOf()));
    if (FAILED(open_hr)) {
      input->open_failed = true;
      g_state.status.inputs_hr = static_cast<uint32_t>(open_hr);
      g_state.status.inputs_failure = "open shared input on the presenter device";
    }
  }
  // Presenter view "HUD-less" (debug) shows this frame's replayed HUD-less image instead of the frame, also while frame
  // generation runs (the presenter then generates from it; HUD-less is the tagged input as well, so they stay consistent),
  // and only while the ReShade overlay is closed (the overlay is part of the frame).
  const bool present_hudless = g_presenter_view >= 0.5f && !g_overlay_open.load(std::memory_order_relaxed)
                               && g_state.inputs.replayed_frame == g_state.status.presented_frames
                               && g_state.inputs.hudless.texture12 != nullptr;
  g_state.status.hudless_presented = present_hudless;
  const bool present_difference = g_presenter_view >= 1.5f && !g_overlay_open.load(std::memory_order_relaxed)
                                  && g_state.inputs.difference_frame == g_state.status.presented_frames
                                  && g_state.inputs.difference.texture12 != nullptr;
  g_state.status.difference_presented = present_difference;
  ID3D12Resource* const present_source =
      (present_difference ? g_state.inputs.difference.texture12.Get()
                          : (present_hudless ? g_state.inputs.hudless.texture12.Get() : g_state.presenter.shared_texture.Get()));
  // The frame's camera, taken once by whichever frame generation backend presents this frame.
  const auto take_camera_frame = []() {
    const std::unique_lock camera_lock(camera::g_state.mutex);
    camera::Constants camera_frame = camera::g_state.current;
    camera::g_state.current.fresh = false;
    return camera_frame;
  };
  // HUD-less is optional per frame: when the final pass could not be replayed this frame (something drew after it), frame
  // generation keeps running on depth, motion and camera, without the HUD-less input for that frame.
  const bool hudless_ready = g_state.inputs.replayed_frame == g_state.status.presented_frames
                             && g_state.inputs.hudless.texture12 != nullptr;
  if (g_state.applied_motion_sign != MotionSign() || g_state.applied_motion_jittered != g_motion_jittered) {
    g_state.applied_motion_sign = MotionSign();
    g_state.applied_motion_jittered = g_motion_jittered;
    g_state.history_reset = true;
  }
  // DLSS Frame Generation (Streamline, manual hooking, as in the M1b probe). The frame's token was taken at the end of
  // the previous present, where Reflex slept and the simulation-start marker was set.
  const bool streamline_ready = g_state.streamline_device != nullptr;
  const bool dlssg_requested = DlssgRequested();
  sl::FrameToken* const frame_token = g_state.frame_token;
  const sl::ViewportHandle viewport(0u);
  g_state.dlssg_tagged = false;
  g_state.dlssg_ui_tagged = false;
  if (streamline_ready && g_state.swapchain_from_streamline && frame_token != nullptr) {
    auto& inputs = g_state.inputs;
    const camera::Constants camera_frame = take_camera_frame();
    g_state.pcl_set_marker(sl::PCLMarker::eSimulationEnd, *frame_token);
    g_state.pcl_set_marker(sl::PCLMarker::eRenderSubmitStart, *frame_token);
    // Depth and motion must be this frame's: on frames without the tonemap hook they were not copied.
    const bool inputs_complete = dlssg_requested && camera_frame.fresh && inputs.depth.texture12 != nullptr
                                 && inputs.motion.texture12 != nullptr
                                 && inputs.copied_frame == g_state.status.presented_frames;
    if (inputs_complete) {
      const auto to_sl = [](const camera::Matrix& matrix, sl::float4x4* output) {
        for (uint32_t row = 0u; row < 4u; ++row) {
          output->setRow(row, sl::float4(matrix[row][0], matrix[row][1], matrix[row][2], matrix[row][3]));
        }
      };
      sl::Constants constants = {};
      to_sl(camera_frame.view_to_clip, &constants.cameraViewToClip);
      to_sl(camera_frame.clip_to_view, &constants.clipToCameraView);
      to_sl(camera::IDENTITY, &constants.clipToLensClip);
      to_sl(camera_frame.clip_to_prev_clip, &constants.clipToPrevClip);
      to_sl(camera_frame.prev_clip_to_clip, &constants.prevClipToClip);
      const auto render_width = static_cast<float>(inputs.depth.width);
      const auto render_height = static_cast<float>(inputs.depth.height);
      // Pixel jitter from the projection's clip-space jitter (clip y points up, pixel y down).
      constants.jitterOffset = sl::float2(camera_frame.jitter_x_clip * render_width * 0.5f,
                                          -camera_frame.jitter_y_clip * render_height * 0.5f);
      // The game's motion is (previous pixel - current pixel) at the motion texture's size plus the frame's jitter delta
      // (customshaders/motionblur/motion_blur_common.hlsli MBGameMotionToUV).
      constants.mvecScale = sl::float2(MotionSign() / static_cast<float>(inputs.motion.width),
                                       MotionSign() / static_cast<float>(inputs.motion.height));
      constants.cameraPinholeOffset = sl::float2(0.f, 0.f);
      constants.cameraPos = sl::float3(camera_frame.position[0], camera_frame.position[1], camera_frame.position[2]);
      constants.cameraUp = sl::float3(camera_frame.up[0], camera_frame.up[1], camera_frame.up[2]);
      constants.cameraRight = sl::float3(camera_frame.right[0], camera_frame.right[1], camera_frame.right[2]);
      constants.cameraFwd = sl::float3(camera_frame.forward[0], camera_frame.forward[1], camera_frame.forward[2]);
      constants.cameraNear = camera_frame.near_plane;
      constants.cameraFar = camera_frame.far_plane;
      constants.cameraFOV = camera_frame.fov_y;
      constants.cameraAspectRatio = camera_frame.aspect;
      constants.depthInverted = (camera_frame.depth_inverted ? sl::Boolean::eTrue : sl::Boolean::eFalse);
      constants.cameraMotionIncluded = sl::Boolean::eTrue;
      constants.motionVectors3D = sl::Boolean::eFalse;
      constants.motionVectorsJittered = (g_motion_jittered >= 0.5f ? sl::Boolean::eTrue : sl::Boolean::eFalse);
      constants.reset = (g_state.history_reset ? sl::Boolean::eTrue : sl::Boolean::eFalse);
      g_state.history_reset = false;
      // Shared inputs stay in COMMON; nativeFormat is the view format (the HUD-less texture is typeless).
      sl::Resource depth_resource(sl::ResourceType::eTex2d, inputs.depth.texture12.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_COMMON));
      depth_resource.width = inputs.depth.width;
      depth_resource.height = inputs.depth.height;
      depth_resource.nativeFormat = static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT);
      sl::Resource motion_resource(sl::ResourceType::eTex2d, inputs.motion.texture12.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_COMMON));
      motion_resource.width = inputs.motion.width;
      motion_resource.height = inputs.motion.height;
      motion_resource.nativeFormat = static_cast<uint32_t>(inputs.motion.format);
      sl::Resource hudless_resource(sl::ResourceType::eTex2d, inputs.hudless.texture12.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_COMMON));
      hudless_resource.width = g_state.status.width;
      hudless_resource.height = g_state.status.height;
      hudless_resource.nativeFormat = static_cast<uint32_t>(g_state.status.format);
      const sl::Extent depth_extent = {.top = 0u, .left = 0u, .width = inputs.depth.width, .height = inputs.depth.height};
      const sl::Extent motion_extent = {.top = 0u, .left = 0u, .width = inputs.motion.width, .height = inputs.motion.height};
      const sl::Extent display_extent = {.top = 0u, .left = 0u, .width = g_state.status.width, .height = g_state.status.height};
      const bool ui_ready = hudless_ready && g_state.inputs.ui_frame == g_state.status.presented_frames
                            && inputs.ui.texture12 != nullptr;
      sl::Resource ui_resource(sl::ResourceType::eTex2d, inputs.ui.texture12.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_COMMON));
      ui_resource.width = g_state.status.width;
      ui_resource.height = g_state.status.height;
      ui_resource.nativeFormat = static_cast<uint32_t>(DXGI_FORMAT_R16G16B16A16_FLOAT);
      const std::array<sl::ResourceTag, 4> tags = {{
          {&depth_resource, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent, &depth_extent},
          {&motion_resource, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent, &motion_extent},
          {&hudless_resource, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent, &display_extent},
          {&ui_resource, sl::kBufferTypeUIColorAndAlpha, sl::ResourceLifecycle::eValidUntilPresent, &display_extent},
      }};
      const sl::Result constants_result = g_state.streamline.set_constants(constants, *frame_token, viewport);
      const sl::Result tag_result =
          g_state.streamline.set_tag_for_frame(*frame_token, viewport, tags.data(), (ui_ready ? 4u : (hudless_ready ? 3u : 2u)),
                                               nullptr);
      g_state.dlssg_tagged = tag_result == sl::Result::eOk;
      g_state.dlssg_ui_tagged = g_state.dlssg_tagged && ui_ready;
      if (constants_result != sl::Result::eOk || tag_result != sl::Result::eOk) {
        g_state.status.dlssg_last_result =
            static_cast<int32_t>(constants_result != sl::Result::eOk ? constants_result : tag_result);
        g_state.status.dlssg_failure = "slSetConstants / slSetTagForFrame";
      }
    }
    if (inputs_complete && g_state.dlssg_tagged) {
      g_state.complete_streak += 1u;
      g_state.incomplete_streak = 0u;
    } else {
      g_state.incomplete_streak += 1u;
      g_state.complete_streak = 0u;
    }
    // Options: on after DLSSG_ENABLE_STREAK complete frames, off after DLSSG_DISABLE_STREAK incomplete ones or when not
    // requested; reapplied when the multiplier, the Dynamic target or an input allocation changes. The multiplier is
    // clamped to what Streamline reports. MFG-1: on RTX 40 more than one generated frame needs all three changes
    // (plug-in cap, provider check, midpoint fix); until they are confirmed (the provider may load only with the first
    // frame-generation feature) DLSS-G runs at 2x.
    if (g_state.status.mfg_architecture == mfg::ARCHITECTURE_ADA) {
      g_state.status.mfg_provider = static_cast<mfg::PatchState>(mfg::g_provider_state.load(std::memory_order_acquire));
      ApplyMidpointFix();
      if (g_state.status.mfg_plugin != mfg::PatchState::PATCHED) {
        g_state.status.mfg_hold = std::format("Streamline plug-in cap {}", mfg::PatchStateName(g_state.status.mfg_plugin));
      } else if (g_state.status.mfg_provider != mfg::PatchState::PATCHED) {
        g_state.status.mfg_hold = std::format("DLSS-G provider check {}", mfg::PatchStateName(g_state.status.mfg_provider));
      } else if (g_state.status.mfg_midpoint != mfg::PatchState::PATCHED) {
        g_state.status.mfg_hold = std::format("DLSS-G midpoint fix {}", mfg::PatchStateName(g_state.status.mfg_midpoint));
      } else if (mfg::g_provider_module.load(std::memory_order_relaxed) != g_state.mfg_midpoint_module) {
        g_state.status.mfg_hold = "DLSS-G provider changed after the midpoint fix";
      } else {
        g_state.status.mfg_hold.clear();
      }
    }
    const bool mfg_held = !g_state.status.mfg_hold.empty();
    const uint32_t frames_cap = (mfg_held ? 1u : std::max(g_state.status.dlssg_frames_max, 1u));
    const uint32_t wanted_frames = std::clamp(static_cast<uint32_t>(g_dlssg_multiplier) + 1u, 1u, frames_cap);
    const bool wanted_dynamic = g_dlssg_multiplier >= 4.5f && g_state.status.dlssg_dynamic_supported && !mfg_held;
    const float wanted_dynamic_target = (wanted_dynamic ? g_dlssg_dynamic_target : 0.f);
    const bool want_on = dlssg_requested
                         && (g_state.dlssg_on ? g_state.incomplete_streak < DLSSG_DISABLE_STREAK
                                              : g_state.complete_streak >= DLSSG_ENABLE_STREAK);
    const bool ui_recomposition = g_dlssg_ui_recomposition >= 0.5f;
    const bool reapply = want_on
                         && (g_state.applied_frames_to_generate != wanted_frames || g_state.applied_dynamic != wanted_dynamic
                             || g_state.applied_dynamic_target != wanted_dynamic_target
                             || g_state.applied_inputs_generation != inputs.generation
                             || g_state.applied_ui_recomposition != ui_recomposition);
    if (want_on != g_state.dlssg_on || reapply) {
      sl::DLSSGOptions options = {};
      options.mode = (want_on ? (wanted_dynamic ? sl::DLSSGMode::eDynamic : sl::DLSSGMode::eOn) : sl::DLSSGMode::eOff);
      options.numFramesToGenerate = wanted_frames;
      options.dynamicTargetFrameRate = wanted_dynamic_target;
      options.numBackBuffers = PRESENT_BUFFER_COUNT;
      options.mvecDepthWidth = inputs.depth.width;
      options.mvecDepthHeight = inputs.depth.height;
      options.colorWidth = g_state.status.width;
      options.colorHeight = g_state.status.height;
      options.colorBufferFormat = static_cast<uint32_t>(g_state.status.format);
      options.mvecBufferFormat = static_cast<uint32_t>(inputs.motion.format);
      options.depthBufferFormat = static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT);
      options.hudLessBufferFormat = static_cast<uint32_t>(g_state.status.format);
      options.uiBufferFormat = static_cast<uint32_t>(DXGI_FORMAT_R16G16B16A16_FLOAT);
      options.enableUserInterfaceRecomposition = (ui_recomposition ? sl::Boolean::eTrue : sl::Boolean::eFalse);
      const sl::Result options_result = g_state.dlssg_set_options(viewport, options);
      if (options_result == sl::Result::eOk) {
        if (want_on && !g_state.mfg_midpoint_closed) {
          g_state.mfg_midpoint_closed = true;
          if (g_state.status.mfg_architecture == mfg::ARCHITECTURE_ADA
              && g_state.status.mfg_midpoint != mfg::PatchState::PATCHED) {
            g_state.status.mfg_midpoint_detail =
                std::format("{}{}DLSS-G turned on first: 2x until restart", g_state.status.mfg_midpoint_detail,
                            (g_state.status.mfg_midpoint_detail.empty() ? "" : "; "));
          }
        }
        if (want_on && (!g_state.dlssg_on || g_state.applied_inputs_generation != inputs.generation || g_state.applied_ui_recomposition != ui_recomposition)) {
          g_state.history_reset = true;
        }
        g_state.dlssg_on = want_on;
        g_state.applied_frames_to_generate = wanted_frames;
        g_state.applied_dynamic = wanted_dynamic;
        g_state.applied_dynamic_target = wanted_dynamic_target;
        g_state.applied_ui_recomposition = ui_recomposition;
        g_state.applied_inputs_generation = inputs.generation;
      } else {
        g_state.dlssg_on = false;
        g_state.status.dlssg_last_result = static_cast<int32_t>(options_result);
        g_state.status.dlssg_failure = "slDLSSGSetOptions";
      }
    }
    if (const HMODULE provider = mfg::g_provider_module.load(std::memory_order_relaxed); provider != g_state.mfg_provider_module) {
      g_state.mfg_provider_module = provider;
      g_state.status.mfg_provider_version = (provider != nullptr ? mfg::ModuleVersion(provider) : std::string());
    }
    // DLSS-G needs Reflex low latency; it is off whenever DLSS-G is not requested.
    if (dlssg_requested != g_state.reflex_low_latency) {
      sl::ReflexOptions reflex_options = {};
      reflex_options.mode = (dlssg_requested ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff);
      if (g_state.reflex_set_options(reflex_options) == sl::Result::eOk) {
        g_state.reflex_low_latency = dlssg_requested;
      }
    }
    g_state.pcl_set_marker(sl::PCLMarker::eRenderSubmitEnd, *frame_token);
    g_state.pcl_set_marker(sl::PCLMarker::ePresentStart, *frame_token);
  }
  // FSR Frame Generation (M5, prepare V2): configure every frame; the prepare dispatch runs on its own list on the
  // presenter queue before the present; the swapchain's generation callback dispatches on the FG context. Enabling uses
  // the same complete/incomplete streaks as DLSS-G.
  // FSR's prepare list for this frame, submitted with the present's copy (one ExecuteCommandLists; M16).
  ID3D12GraphicsCommandList* prepare_list = nullptr;
  size_t prepare_index = 0u;
  if (g_state.swapchain_from_ffx) {
    auto& inputs = g_state.inputs;
    const camera::Constants camera_frame = take_camera_frame();
    const bool inputs_complete = camera_frame.fresh && inputs.depth.texture12 != nullptr && inputs.motion.texture12 != nullptr
                                 && inputs.copied_frame == g_state.status.presented_frames;
    if (inputs_complete) {
      g_state.complete_streak += 1u;
      g_state.incomplete_streak = 0u;
    } else {
      g_state.incomplete_streak += 1u;
      g_state.complete_streak = 0u;
    }
    const bool generation_enabled = (g_state.fsrfg_enabled ? g_state.incomplete_streak < DLSSG_DISABLE_STREAK
                                                           : g_state.complete_streak >= DLSSG_ENABLE_STREAK);
    if (generation_enabled && !g_state.fsrfg_enabled) {
      g_state.history_reset = true;
    }
    g_state.fsrfg_enabled = generation_enabled;
    g_state.ffx_frame_id += 1u;
    FfxApiResource hudless_ffx = {};
    if (hudless_ready) {
      hudless_ffx = ffxApiGetResourceDX12(inputs.hudless.texture12.Get(), FFX_API_RESOURCE_STATE_COMMON);
      hudless_ffx.description.format = ffxApiGetSurfaceFormatDX12(g_state.status.format);
    }
    ffxConfigureDescFrameGeneration configure = {
        .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION, .pNext = nullptr},
        .swapChain = g_state.presenter.swapchain.Get(),
        .presentCallback = nullptr,
        .presentCallbackUserContext = nullptr,
        .frameGenerationCallback = &ForwardFrameGenerationDispatch,
        .frameGenerationCallbackUserContext = &g_state.ffx_counter,
        .frameGenerationEnabled = generation_enabled,
        .allowAsyncWorkloads = g_state.ffx_async,
        .HUDLessColor = hudless_ffx,
        .flags = 0u,
        .onlyPresentGenerated = false,
        .generationRect = {.left = 0, .top = 0, .width = static_cast<int32_t>(g_state.status.width),
                           .height = static_cast<int32_t>(g_state.status.height)},
        .frameID = g_state.ffx_frame_id,
    };
    g_state.status.fsrfg_configure_result = g_state.ffx.configure(&g_state.ffx_fg_context, &configure.header);
    if (inputs_complete) {
      // Three allocators in turn: the CPU waits only if the one it reuses is still in use three prepares later.
      prepare_index = static_cast<size_t>(g_state.ffx_frame_id % PRESENT_BUFFER_COUNT);
      const uint64_t prepare_release = g_state.ffx_prepare_allocator_values[prepare_index];
      if (g_state.ffx_prepare_fence->GetCompletedValue() < prepare_release) {
        g_state.ffx_prepare_fence->SetEventOnCompletion(prepare_release, g_state.ffx_prepare_event.get());
        WaitForSingleObject(g_state.ffx_prepare_event.get(), INFINITE);
      }
      g_state.ffx_prepare_allocators[prepare_index]->Reset();
      g_state.ffx_prepare_list->Reset(g_state.ffx_prepare_allocators[prepare_index].Get(), nullptr);
      const auto now = std::chrono::steady_clock::now();
      const float frame_time_ms =
          std::clamp(std::chrono::duration<float, std::milli>(now - g_state.ffx_last_frame_time).count(), 1.f, 100.f);
      g_state.ffx_last_frame_time = now;
      const auto render_width = static_cast<float>(inputs.depth.width);
      const auto render_height = static_cast<float>(inputs.depth.height);
      // The game's motion is in pixels (previous - current + jitter delta), so its scale is (1, 1); the jitter
      // conversion matches the DLSS-G constants.
      ffxDispatchDescFrameGenerationPrepareV2 prepare = {
          .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2, .pNext = nullptr},
          .frameID = g_state.ffx_frame_id,
          .flags = 0u,
          .commandList = g_state.ffx_prepare_list.Get(),
          .renderSize = {.width = inputs.depth.width, .height = inputs.depth.height},
          .jitterOffset = {.x = camera_frame.jitter_x_clip * render_width * 0.5f,
                           .y = -camera_frame.jitter_y_clip * render_height * 0.5f},
          .motionVectorScale = {.x = MotionSign(), .y = MotionSign()},
          .frameTimeDelta = frame_time_ms,
          .reset = g_state.history_reset,
          .cameraNear = camera_frame.near_plane,
          .cameraFar = camera_frame.far_plane,
          .cameraFovAngleVertical = camera_frame.fov_y,
          .viewSpaceToMetersFactor = 1.f,
          .depth = ffxApiGetResourceDX12(inputs.depth.texture12.Get(), FFX_API_RESOURCE_STATE_COMMON),
          .motionVectors = ffxApiGetResourceDX12(inputs.motion.texture12.Get(), FFX_API_RESOURCE_STATE_COMMON),
          .cameraPosition = {camera_frame.position[0], camera_frame.position[1], camera_frame.position[2]},
          .cameraUp = {camera_frame.up[0], camera_frame.up[1], camera_frame.up[2]},
          .cameraRight = {camera_frame.right[0], camera_frame.right[1], camera_frame.right[2]},
          .cameraForward = {camera_frame.forward[0], camera_frame.forward[1], camera_frame.forward[2]},
      };
      g_state.history_reset = false;
      g_state.status.fsrfg_prepare_result = g_state.ffx.dispatch(&g_state.ffx_fg_context, &prepare.header);
      g_state.ffx_prepare_list->Close();
      // Submitted by PresentSharedFrame after its wait for the D3D11 signal that follows depth and motion.
      prepare_list = g_state.ffx_prepare_list.Get();
    }
  }
  FsrfgReason fsrfg_reason = FsrfgReason::OFF;
  if (FsrfgRequested()) {
    if (!g_state.ffx_ready) {
      fsrfg_reason = FsrfgReason::FFX_FAILED;
    } else if (g_state.fsrfg_enabled) {
      fsrfg_reason = (g_state.ffx_counter.failed.load(std::memory_order_relaxed) != 0u ? FsrfgReason::DISPATCH_FAILED
                                                                                       : FsrfgReason::ACTIVE);
    } else {
      fsrfg_reason = FsrfgReason::WAITING_FOR_INPUTS;
    }
  }
  g_state.status.fsrfg_reason = fsrfg_reason;
  g_state.status.fsrfg_dispatched = g_state.ffx_counter.dispatched.load(std::memory_order_relaxed);
  g_state.status.fsrfg_failed = g_state.ffx_counter.failed.load(std::memory_order_relaxed);
  g_state.status.fsrfg_first_failure = g_state.ffx_counter.first_failure.load(std::memory_order_relaxed);
  if (fsrfg_reason != g_state.logged_fsrfg_reason) {
    g_state.logged_fsrfg_reason = fsrfg_reason;
    NoteLog(std::format("FSR FG {} dispatched={} failed={} first_failure={} configure={} prepare={} "
                        "failure={}",
                        FsrfgReasonName(fsrfg_reason), g_state.status.fsrfg_dispatched, g_state.status.fsrfg_failed,
                        g_state.status.fsrfg_first_failure, g_state.status.fsrfg_configure_result,
                        g_state.status.fsrfg_prepare_result, g_state.status.fsrfg_failure));
  }
  if (SUCCEEDED(present_hr)) {
    present_hr = PresentSharedFrame(present_source, g_state.shared.fence_value, (g_presenter_vsync >= 0.5f ? 1u : 0u),
                                    prepare_list, &g_state.presenter);
  }
  if (FAILED(present_hr)) {
    fail(Reason::PRESENT_FAILED, present_hr);
    return;
  }
  if (prepare_list != nullptr) {
    // The prepare list went out with this present's copy: its allocator is reusable once this signal passes.
    g_state.ffx_prepare_fence_value += 1u;
    g_state.presenter.queue->Signal(g_state.ffx_prepare_fence.Get(), g_state.ffx_prepare_fence_value);
    g_state.ffx_prepare_allocator_values[prepare_index] = g_state.ffx_prepare_fence_value;
  }
  // This present (and the generation work queued before it) read the current set: it is free once the frame fence passes.
  g_state.inputs.release_value = g_state.presenter.frame_fence_value;
  uint32_t frames_shown = 1u;
  if (streamline_ready && g_state.swapchain_from_streamline) {
    if (frame_token != nullptr) {
      g_state.pcl_set_marker(sl::PCLMarker::ePresentEnd, *frame_token);
      if (g_state.dlssg_tagged) {
        // Tags are cleared after every present (as Far Cry 6 and the probe do): no input stays referenced past its frame.
        const std::array<sl::ResourceTag, 4> clear_tags = {{
            {nullptr, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent},
            {nullptr, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent},
            {nullptr, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent},
            {nullptr, sl::kBufferTypeUIColorAndAlpha, sl::ResourceLifecycle::eValidUntilPresent},
        }};
        g_state.streamline.set_tag_for_frame(*frame_token, viewport, clear_tags.data(), static_cast<uint32_t>(clear_tags.size()), nullptr);
      }
    }
    // numFramesActuallyPresented describes the latest present only (M1b-fix), so it is read once per present.
    sl::DLSSGState dlssg_state = {};
    if (g_state.dlssg_get_state(viewport, dlssg_state, nullptr) == sl::Result::eOk) {
      g_state.status.dlssg_last_presented = dlssg_state.numFramesActuallyPresented;
      frames_shown = std::max(dlssg_state.numFramesActuallyPresented, 1u);
      if (dlssg_state.numFramesActuallyPresented > 1u) {
        g_state.status.dlssg_generated_presents += 1u;
      }
      g_state.status.dlssg_status_bits = static_cast<uint32_t>(dlssg_state.status);
      g_state.status.dlssg_frames_max = dlssg_state.numFramesToGenerateMax;
      g_state.status.dlssg_dynamic_supported = dlssg_state.bIsDynamicMFGSupported == sl::Boolean::eTrue;
    }
    // The next frame's token: Reflex sleeps here, before the game starts that frame.
    sl::FrameToken* next_token = nullptr;
    g_state.frame_token_index += 1u;
    if (g_state.streamline.get_new_frame_token(next_token, &g_state.frame_token_index) == sl::Result::eOk && next_token != nullptr) {
      g_state.reflex_sleep(*next_token);
      g_state.pcl_set_marker(sl::PCLMarker::eSimulationStart, *next_token);
    }
    g_state.frame_token = next_token;
    DlssgReason dlssg_reason = DlssgReason::OFF;
    if (g_state.dlssg_on) {
      dlssg_reason = (g_state.status.dlssg_status_bits != 0u ? DlssgReason::STATUS_ERROR : DlssgReason::ACTIVE);
    } else if (dlssg_requested) {
      dlssg_reason = (g_state.status.dlssg_failure == "slDLSSGSetOptions" ? DlssgReason::OPTIONS_FAILED
                                                                          : DlssgReason::WAITING_FOR_INPUTS);
    }
    g_state.status.dlssg_reason = dlssg_reason;
  } else {
    // Not presenting through Streamline this frame: no token is carried over; DLSS-G reports off.
    g_state.frame_token = nullptr;
    g_state.status.dlssg_reason = DlssgReason::OFF;
  }
  g_state.status.ui_recomposition_applied = g_state.applied_ui_recomposition;
  g_state.status.ui_tagged = g_state.dlssg_ui_tagged;
  if (g_state.status.dlssg_reason != g_state.logged_dlssg_reason) {
    g_state.logged_dlssg_reason = g_state.status.dlssg_reason;
    NoteLog(std::format("DLSS-G {} status=0x{:x} frames_max={} dynamic={} result={} failure={}",
                        DlssgReasonName(g_state.status.dlssg_reason), g_state.status.dlssg_status_bits,
                        g_state.status.dlssg_frames_max, g_state.status.dlssg_dynamic_supported,
                        g_state.status.dlssg_last_result, g_state.status.dlssg_failure));
  }
  if (g_skip_game_present >= 0.5f) {
    auto** const game_vtable = *reinterpret_cast<void***>(game_swapchain);
    if (game_vtable[8] != reinterpret_cast<void*>(&OnNativePresent) && g_state.status.present_hook_failure.empty()) {
      // The copied range must be readable (a wrapper's vtable may be shorter than DXGI's).
      MEMORY_BASIC_INFORMATION memory = {};
      const bool readable =
          VirtualQuery(game_vtable, &memory, sizeof(memory)) != 0u && memory.State == MEM_COMMIT
          && (memory.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) != 0u
          && reinterpret_cast<const uint8_t*>(game_vtable + GAME_VTABLE_COPY_SIZE)
                 <= static_cast<const uint8_t*>(memory.BaseAddress) + memory.RegionSize;
      const auto original_present = reinterpret_cast<NativePresent>(game_vtable[8]);
      const auto original_present1 = (readable ? reinterpret_cast<NativePresent1>(game_vtable[22]) : nullptr);
      if (!readable) {
        g_state.status.present_hook_failure = "game swapchain vtable not readable";
      } else if ((g_native_present != nullptr && g_native_present != original_present)
                 || (g_native_present1 != nullptr && g_native_present1 != original_present1)) {
        g_state.status.present_hook_failure = "game swapchain Present differs from the redirected one";
      } else {
        if (g_game_vtables.empty()) {
          // Pinned: a redirected object calls into this module for as long as it lives.
          HMODULE own_module = nullptr;
          GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                             reinterpret_cast<LPCWSTR>(&OnNativePresent), &own_module);
        }
        auto vtable_copy = std::make_unique<std::array<void*, GAME_VTABLE_COPY_SIZE>>();
        std::copy_n(game_vtable, GAME_VTABLE_COPY_SIZE, vtable_copy->begin());
        (*vtable_copy)[8] = reinterpret_cast<void*>(&OnNativePresent);
        (*vtable_copy)[22] = reinterpret_cast<void*>(&OnNativePresent1);
        g_native_present = original_present;
        g_native_present1 = original_present1;
        *reinterpret_cast<void***>(game_swapchain) = vtable_copy->data();
        g_game_vtables.push_back(std::move(vtable_copy));
        NoteLog("game swapchain present redirected (own vtable copy)");
      }
      if (!g_state.status.present_hook_failure.empty()) {
        NoteLog(std::format("game swapchain present not redirected: {}", g_state.status.present_hook_failure));
      }
    }
    if ((*reinterpret_cast<void***>(game_swapchain))[8] == reinterpret_cast<void*>(&OnNativePresent)) {
      g_skipped_present_result.store(present_hr, std::memory_order_relaxed);
      g_skip_present_of.store(game_swapchain, std::memory_order_relaxed);
    }
  }
  g_state.status.presented_frames += 1u;
  // GPU timing: close this frame's queries, then read the oldest frame's without flushing or waiting.
  if (GpuTimerFrame11& timer_frame = g_state.gpu_timer_frames[g_state.gpu_timer_index]; timer_frame.begun) {
    g_state.context11->End(timer_frame.disjoint.Get());
    timer_frame.begun = false;
    timer_frame.pending = true;
    g_state.gpu_timer_index = (g_state.gpu_timer_index + 1u) % GPU_TIMER_FRAMES;
    GpuTimerFrame11& oldest = g_state.gpu_timer_frames[g_state.gpu_timer_index];
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint_data = {};
    if (oldest.pending
        && g_state.context11->GetData(oldest.disjoint.Get(), &disjoint_data, sizeof(disjoint_data),
                                      D3D11_ASYNC_GETDATA_DONOTFLUSH)
               == S_OK
        && disjoint_data.Disjoint == FALSE && disjoint_data.Frequency != 0u) {
      for (uint32_t span_index = 0u; span_index < GPU_SPAN_COUNT; ++span_index) {
        uint64_t ticks = 0u;
        bool complete = true;
        for (uint32_t occurrence = 0u; occurrence < oldest.ended[span_index]; ++occurrence) {
          std::array<uint64_t, 2> edges = {};
          for (uint32_t edge = 0u; edge < 2u; ++edge) {
            complete = complete
                       && g_state.context11->GetData(
                              oldest.stamps[((span_index * GPU_SPAN_OCCURRENCES) + occurrence) * 2u + edge].Get(),
                              &edges[edge], sizeof(uint64_t), D3D11_ASYNC_GETDATA_DONOTFLUSH)
                              == S_OK;
          }
          ticks += (complete ? edges[1] - edges[0] : 0u);
        }
        if (complete) {
          const auto span_ms = static_cast<float>(static_cast<double>(ticks) * 1000.0 / static_cast<double>(disjoint_data.Frequency));
          g_state.status.gpu_span_ms[span_index] += 0.1f * (span_ms - g_state.status.gpu_span_ms[span_index]);
        }
      }
    }
    oldest.pending = false;
  }
  g_state.status.gpu_presenter_copy_ms = g_state.presenter.copy_ms;
  // Frame rates over one-second windows. External overlays hook the game's own swapchain and see only the real rate;
  // generated frames exist only on the presenter swapchain (DLSS-G: numFramesActuallyPresented per present, FSR FG: the
  // generated frames its dispatch callback reports).
  g_state.rate_window_real += 1u;
  g_state.rate_window_shown += frames_shown;
  const auto rate_now = std::chrono::steady_clock::now();
  g_state.rate_window_cpu_ms += std::chrono::duration<double, std::milli>(rate_now - present_start).count();
  const std::chrono::duration<float> rate_window = rate_now - g_state.rate_window_start;
  if (rate_window.count() >= 1.f) {
    const uint64_t ffx_generated = g_state.ffx_counter.generated.load(std::memory_order_relaxed);
    if (g_state.rate_window_start != std::chrono::steady_clock::time_point{}) {
      g_state.status.real_fps = static_cast<float>(g_state.rate_window_real) / rate_window.count();
      g_state.status.output_fps =
          static_cast<float>(g_state.rate_window_shown + (ffx_generated - g_state.rate_window_ffx_generated))
          / rate_window.count();
      g_state.status.present_cpu_ms = static_cast<float>(g_state.rate_window_cpu_ms / static_cast<double>(g_state.rate_window_real));
    }
    g_state.rate_window_start = rate_now;
    g_state.rate_window_real = 0u;
    g_state.rate_window_shown = 0u;
    g_state.rate_window_ffx_generated = ffx_generated;
    g_state.rate_window_cpu_ms = 0.0;
    // How the presenter swapchain is presented, with each call's raw result (M13 showed only "unavailable").
    Microsoft::WRL::ComPtr<IDXGISwapChainMedia> swapchain_media;
    DXGI_FRAME_STATISTICS_MEDIA media_statistics = {};
    const HRESULT media_query_hr = g_state.presenter.swapchain.As(&swapchain_media);
    const HRESULT media_statistics_hr =
        (SUCCEEDED(media_query_hr) ? swapchain_media->GetFrameStatisticsMedia(&media_statistics) : media_query_hr);
    DXGI_FRAME_STATISTICS frame_statistics = {};
    g_state.status.media_query_hr = static_cast<uint32_t>(media_query_hr);
    g_state.status.media_statistics_hr = static_cast<uint32_t>(media_statistics_hr);
    g_state.status.frame_statistics_hr = static_cast<uint32_t>(g_state.presenter.swapchain->GetFrameStatistics(&frame_statistics));
    g_state.status.composition_mode =
        (SUCCEEDED(media_statistics_hr) ? static_cast<uint32_t>(media_statistics.CompositionMode) : UINT32_MAX);
  }
  set_reason(Reason::PRESENTING, S_OK);
}

}  // namespace falcom_framegen::passthrough
