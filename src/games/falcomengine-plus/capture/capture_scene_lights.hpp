#pragma once

// Shared dynamicLights_g (t11) GPU->CPU readback snapshot for falcomengine-plus.
// When Extended Shadows is active and maps t11, it publishes the decoded LightParamCpu array here so WRV's lamp
// cache reuses the same staging readback instead of issuing a second GPU->CPU copy/map for the same buffer.

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <vector>

#include "../world/game_lights.hpp"

namespace falcom_capture {

struct SceneLightsSnapshot {
  std::shared_mutex mutex;
  uint64_t frame_serial = 0u;
  uint64_t version = 0u;
  uint64_t publish_tick_ms = 0u;
  std::vector<falcom_world::game_lights::LightParamCpu> records;
};

namespace internal {

inline SceneLightsSnapshot g_scene_lights = {};
inline std::atomic<uint64_t> g_scene_lights_last_publish_ms{0u};

}  // namespace internal

inline void PublishSceneLights(uint64_t frame_serial, const falcom_world::game_lights::LightParamCpu* records,
                               uint32_t record_count) {
  if (records == nullptr || record_count == 0u) return;
  const uint64_t now = GetTickCount64();
  {
    const std::unique_lock lock(internal::g_scene_lights.mutex);
    internal::g_scene_lights.frame_serial = frame_serial;
    internal::g_scene_lights.version += 1u;
    internal::g_scene_lights.publish_tick_ms = now;
    internal::g_scene_lights.records.assign(records, records + record_count);
  }
  internal::g_scene_lights_last_publish_ms.store(now, std::memory_order_release);
}

inline bool HasRecentSceneLights(uint64_t max_age_ms) {
  const uint64_t last_ms = internal::g_scene_lights_last_publish_ms.load(std::memory_order_acquire);
  if (last_ms == 0u) return false;
  const uint64_t now = GetTickCount64();
  return now >= last_ms && (now - last_ms) <= max_age_ms;
}

inline bool TryConsumeSceneLights(uint64_t* last_seen_version,
                                  std::vector<falcom_world::game_lights::LightParamCpu>* out_records) {
  if (last_seen_version == nullptr || out_records == nullptr) return false;
  const std::shared_lock lock(internal::g_scene_lights.mutex);
  if (internal::g_scene_lights.version == 0u || internal::g_scene_lights.version <= *last_seen_version) {
    return false;
  }
  *last_seen_version = internal::g_scene_lights.version;
  *out_records = internal::g_scene_lights.records;
  return !out_records->empty();
}

}  // namespace falcom_capture
