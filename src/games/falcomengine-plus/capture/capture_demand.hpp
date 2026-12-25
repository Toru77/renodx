#pragma once

// Unified per-frame capture demand for falcomengine-plus (Extended Shadows + WRV Voxels + WRV Reflection Probe).
// Computed once per frame from active consumer settings and visibility signals, then read lock-free by draw hooks,
// compute dispatch hooks, and shared feeders so inactive or invisible techniques do zero capture work.

#include <atomic>
#include <cstdint>

namespace falcom_capture {

struct FrameDemand {
  bool need_ext_shadows = false;
  bool need_voxels = false;
  bool need_refl_probe = false;
  bool need_static_cache = false;
  bool need_unculled = false;
  bool reflective_surface_visible = false;
  bool ext_static_fill_active = false;
  bool unculled_enabled = false;

  bool AnyNeedsUnculled() const {
    return unculled_enabled && (need_unculled || ext_static_fill_active);
  }
};

namespace internal {

inline constexpr uint32_t kFlagExtShadows = 1u << 0u;
inline constexpr uint32_t kFlagVoxels = 1u << 1u;
inline constexpr uint32_t kFlagReflProbe = 1u << 2u;
inline constexpr uint32_t kFlagStaticCache = 1u << 3u;
inline constexpr uint32_t kFlagUnculled = 1u << 4u;
inline constexpr uint32_t kFlagReflVisible = 1u << 5u;
inline constexpr uint32_t kFlagExtStaticFill = 1u << 6u;
inline constexpr uint32_t kFlagUnculledEnabled = 1u << 7u;

inline std::atomic<uint32_t> g_demand_flags{0u};

}  // namespace internal

inline uint32_t PackFrameDemand(const FrameDemand& demand) {
  uint32_t bits = 0u;
  if (demand.need_ext_shadows) bits |= internal::kFlagExtShadows;
  if (demand.need_voxels) bits |= internal::kFlagVoxels;
  if (demand.need_refl_probe) bits |= internal::kFlagReflProbe;
  if (demand.need_static_cache) bits |= internal::kFlagStaticCache;
  if (demand.need_unculled) bits |= internal::kFlagUnculled;
  if (demand.reflective_surface_visible) bits |= internal::kFlagReflVisible;
  if (demand.ext_static_fill_active) bits |= internal::kFlagExtStaticFill;
  if (demand.unculled_enabled) bits |= internal::kFlagUnculledEnabled;
  return bits;
}

inline FrameDemand UnpackFrameDemand(uint32_t bits) {
  return FrameDemand{
      .need_ext_shadows = (bits & internal::kFlagExtShadows) != 0u,
      .need_voxels = (bits & internal::kFlagVoxels) != 0u,
      .need_refl_probe = (bits & internal::kFlagReflProbe) != 0u,
      .need_static_cache = (bits & internal::kFlagStaticCache) != 0u,
      .need_unculled = (bits & internal::kFlagUnculled) != 0u,
      .reflective_surface_visible = (bits & internal::kFlagReflVisible) != 0u,
      .ext_static_fill_active = (bits & internal::kFlagExtStaticFill) != 0u,
      .unculled_enabled = (bits & internal::kFlagUnculledEnabled) != 0u,
  };
}

inline void PublishWrvDemand(bool need_voxels, bool need_refl_probe, bool need_static_cache, bool need_unculled,
                             bool reflective_surface_visible, bool unculled_enabled) {
  const uint32_t wrv_mask = internal::kFlagVoxels | internal::kFlagReflProbe | internal::kFlagStaticCache
      | internal::kFlagUnculled | internal::kFlagReflVisible | internal::kFlagUnculledEnabled;
  uint32_t wrv_bits = 0u;
  if (need_voxels) wrv_bits |= internal::kFlagVoxels;
  if (need_refl_probe) wrv_bits |= internal::kFlagReflProbe;
  if (need_static_cache) wrv_bits |= internal::kFlagStaticCache;
  if (need_unculled) wrv_bits |= internal::kFlagUnculled;
  if (reflective_surface_visible) wrv_bits |= internal::kFlagReflVisible;
  if (unculled_enabled) wrv_bits |= internal::kFlagUnculledEnabled;

  uint32_t current = internal::g_demand_flags.load(std::memory_order_relaxed);
  while (!internal::g_demand_flags.compare_exchange_weak(
      current, (current & ~wrv_mask) | wrv_bits, std::memory_order_release, std::memory_order_relaxed)) {}
}

inline void PublishExtShadowsDemand(bool need_ext_shadows, bool ext_static_fill_active = false) {
  const uint32_t ext_mask = internal::kFlagExtShadows | internal::kFlagExtStaticFill;
  uint32_t ext_bits = 0u;
  if (need_ext_shadows) ext_bits |= internal::kFlagExtShadows;
  if (ext_static_fill_active) ext_bits |= internal::kFlagExtStaticFill;
  uint32_t current = internal::g_demand_flags.load(std::memory_order_relaxed);
  while (!internal::g_demand_flags.compare_exchange_weak(
      current, (current & ~ext_mask) | ext_bits,
      std::memory_order_release, std::memory_order_relaxed)) {}
}

inline FrameDemand CurrentFrameDemand() {
  return UnpackFrameDemand(internal::g_demand_flags.load(std::memory_order_acquire));
}

}  // namespace falcom_capture
