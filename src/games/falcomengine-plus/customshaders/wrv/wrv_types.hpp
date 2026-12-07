#pragma once

// Shared WRV state: tiers, ambient-occlusion composition modes, debug views,
// per-pass GPU timings, the M0 runtime census and the in-memory debug log ring.
//
// The ring buffer is the only WRV log. It is fixed size and lives in this
// process only; nothing here may call renodx::utils::log or reshade::log.

#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <shared_mutex>
#include <string>
#include <string_view>

namespace falcom_wrv {

enum class WrvTier : uint8_t {
  Off = 0,
  Low = 1,
  Mid = 2,
  High = 3,
};

enum class WrvAoMode : uint8_t {
  Off = 0,
  HybridMacro = 1,
  Unified = 2,
};

enum class WrvDebugView : uint8_t {
  OFF = 0,
  VOXEL_ALBEDO = 1,
  VOXEL_NORMAL = 2,
  CASCADE_ID = 3,
  VOXEL_RADIANCE = 4,
  ANISO_MIP = 5,
  RAYMARCH_VOLUME = 6,
  COUNT = 7,
};

enum class WrvReasonCode : uint8_t {
  NONE = 0,
  DEBUG_LOG_OFF,
  DEVICE_NOT_D3D11,
  NO_LIGHTING_DRAW,
  NO_WATER_SSR_DRAW,
  NO_SHADOW_DRAWS,
  NO_FORWARD_T17_DRAWS,
  KAI_SSGI_PRODUCER_UNKNOWN,
  LAMP_READBACK_UNAVAILABLE,
  SHADOW_AZIMUTH_UNAVAILABLE,
  LIGHTING_DEPTH_REGISTER_UNKNOWN,
  COUNT,
};

inline const char* WrvReasonName(WrvReasonCode code) {
  switch (code) {
    case WrvReasonCode::NONE: return "none";
    case WrvReasonCode::DEBUG_LOG_OFF: return "debug log is off";
    case WrvReasonCode::DEVICE_NOT_D3D11: return "device is not D3D11";
    case WrvReasonCode::NO_LIGHTING_DRAW: return "no lighting draw observed";
    case WrvReasonCode::NO_WATER_SSR_DRAW: return "no water SSR draw observed";
    case WrvReasonCode::NO_SHADOW_DRAWS: return "no shadow-candidate draws observed";
    case WrvReasonCode::NO_FORWARD_T17_DRAWS: return "no forward t17 draws observed";
    case WrvReasonCode::KAI_SSGI_PRODUCER_UNKNOWN: return "Kai t9 producer not identified";
    case WrvReasonCode::LAMP_READBACK_UNAVAILABLE: return "t11 lamp readback unavailable";
    case WrvReasonCode::SHADOW_AZIMUTH_UNAVAILABLE: return "no shadow frustum sampled (cb_shadow.shadowViewProj_g)";
    case WrvReasonCode::LIGHTING_DEPTH_REGISTER_UNKNOWN: return "lighting depth SRV register not supplied";
    case WrvReasonCode::COUNT: break;
  }
  return "unknown";
}

// 256 fixed lines, shared between the render thread and the overlay.
struct WrvLogRing {
  mutable std::shared_mutex mutex;
  std::array<std::string, 256> lines = {};
  size_t next = 0u;
  size_t count = 0u;
  std::atomic<bool> enabled{false};

  void Push(uint64_t frame, std::string_view tag, std::string_view msg) {
    if (!enabled.load(std::memory_order_relaxed)) return;
    const std::string line = std::format("#{} [{}] {}", frame, tag, msg);
    const std::unique_lock lock(mutex);
    lines[next] = line;
    next = (next + 1u) % lines.size();
    if (count < lines.size()) {
      count += 1u;
    }
  }
};

// M1-M5 fill these slots; M0 only publishes the frame total and the Kai SSGI
// producer measurement, so the report format never changes again.
struct WrvPassTimings {
  float total_ms = 0.f;
  float voxelize_ms = 0.f;
  float radiance_ms = 0.f;
  float inject_ms = 0.f;
  float relight_ms = 0.f;
  float mips_ms = 0.f;
  float diffuse_ao_ms = 0.f;
  float svgf_gi_ms = 0.f;
  float svgf_ao_ms = 0.f;
  float mat_extract_ms = 0.f;
  float hiz_ms = 0.f;
  float sssr_ms = 0.f;
  float dnsr_ms = 0.f;
  float water_ms = 0.f;
  float forward_ms = 0.f;
};

// Runtime facts M1-M5 need, gathered passively by wrv_report.hpp.
struct WrvM0Census {
  std::string game_name;
  std::string addon_build_stamp = std::string(__DATE__ " " __TIME__);
  uint32_t device_api = 0u;
  std::string adapter_desc;
  uint32_t swapchain_w = 0u;
  uint32_t swapchain_h = 0u;
  uint32_t swapchain_fmt = 0u;
  uint32_t depth_w = 0u;
  uint32_t depth_h = 0u;
  uint32_t depth_fmt = 0u;
  bool depth_inverted = false;
  uint32_t lighting_ps_hash = 0u;
  uint32_t water_ssr_ps_hash = 0u;
  // Bit 0 = t51, bit 1 = t52, bit 2 = t53 were unbound at the lighting draw.
  uint32_t free_srv_slots_verified = 0u;
  uint64_t kai_ssgi_t9_res_handle = 0u;
  uint32_t kai_ssgi_producer_hash = 0u;
  float kai_ssgi_producer_gpu_ms = 0.f;
  uint64_t shadow_draw_count = 0u;
  uint64_t gbuffer_draw_count = 0u;
  float vb_ib_overlap_ratio = 0.f;
  uint32_t shadow_azimuth_coverage_8octants = 0u;
  // Defect 5: the sun and lamp masks are informational only; shadow_octants comes from the shadow frustum alone.
  uint32_t sun_azimuth_mask = 0u;
  uint32_t lamp_azimuth_mask = 0u;
  // Frame of the shadow frustum sample behind shadow_octants; 0 means none was ever measured.
  uint64_t shadow_octants_sample_frame = 0u;
  // Distinct shadow DSV/viewport groups seen this frame and the first group's shape.
  uint32_t shadow_dsv_groups = 0u;
  uint32_t shadow_dsv_width = 0u;
  uint32_t shadow_dsv_height = 0u;
  uint32_t shadow_dsv_array_size = 0u;
  // Defect 1: draws whose geometry key is unavailable (indirect) and therefore excluded from the overlap ratio.
  uint64_t shadow_indirect_draws = 0u;
  uint64_t gbuffer_indirect_draws = 0u;
  uint64_t lamp_total_count = 0u;
  uint64_t lamp_off_frustum_count = 0u;
  uint64_t lamps_behind_cam = 0u;
  // Defect 2: 2-pass glass structure around the water SSR draw.
  uint64_t pre_water_glass_draws = 0u;
  uint64_t post_water_glass_draws = 0u;
  uint32_t fwd_t17_glass_rt0_variants = 0u;
  uint64_t fwd_t17_glass_draws = 0u;
  uint64_t fwd_t17_opaque_draws = 0u;
  uint32_t fwd_t17_glass_pass_count = 0u;
  uint32_t fwd_t17_rt0_fmt = 0u;
  uint32_t fwd_t17_max_rtvs = 0u;
  uint32_t fwd_t17_computed_o1w_shaders = 0u;
  // Defect 3: Kai t9 producer command, timing ring and target.
  uint64_t kai_ssgi_producer_draws = 0u;
  uint32_t kai_ssgi_producer_rtv_count = 0u;
  bool kai_ssgi_producer_before_lighting = false;
  uint32_t kai_ssgi_producer_samples = 0u;
  uint32_t kai_ssgi_producer_close_hash = 0u;
  const char* kai_ssgi_producer_close = "none";
  uint32_t kai_ssgi_t9_width = 0u;
  uint32_t kai_ssgi_t9_height = 0u;
  uint32_t kai_ssgi_t9_format = 0u;
  // Defect 4: cb_scene.resolutionScaling_g (c49), read past the old 512-byte cap.
  float resolution_scaling_g = 0.f;
  float resolution_scaling_g_y = 0.f;
  std::array<const char*, 9> reason_codes = {"none", "none", "none", "none", "none", "none", "none", "none", "none"};
};

// Published once per present for the overlay and the clipboard report.
struct WrvDiagSnapshot {
  mutable std::shared_mutex mutex;
  uint64_t version = 0u;
  uint64_t frame = 0u;
  WrvTier tier = WrvTier::Off;
  WrvAoMode ao_mode = WrvAoMode::Off;
  WrvDebugView debug_view = WrvDebugView::OFF;
  uint64_t draws_observed = 0u;
  uint64_t lighting_draws = 0u;
  uint64_t water_ssr_draws = 0u;
  uint64_t shadow_draws = 0u;
  uint64_t gbuffer_draws = 0u;
  uint64_t forward_t17_draws = 0u;
  WrvPassTimings timings = {};
  WrvM0Census census = {};
};

}  // namespace falcom_wrv
