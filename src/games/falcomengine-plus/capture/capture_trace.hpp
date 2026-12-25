#pragma once

// Lightweight 5-second unified capture trace recorder for falcomengine-plus.
// Idle overhead is a single relaxed atomic load in OnPresent. While recording, buffers one compact row per frame in
// memory (no per-frame disk I/O) and writes a single CSV file with an active-settings comment header when finished.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

#include "../../../utils/path.hpp"

namespace falcom_capture::trace {

inline constexpr double kTraceDurationSeconds = 5.0;

enum class Phase : uint8_t {
  Idle = 0u,
  Recording = 1u,
  Done = 2u,
  Failed = 3u,
};

struct TraceRow {
  uint64_t frame = 0u;
  double dt_ms = 0.0;
  uint32_t need_ext_shadows = 0u;
  uint32_t ext_static_fill = 0u;
  uint32_t need_voxels = 0u;
  uint32_t need_refl_probe = 0u;
  uint32_t refl_visible = 0u;
  uint32_t need_static_cache = 0u;
  uint32_t need_unculled = 0u;
  uint32_t budget_ext_replays = 0u;
  uint32_t budget_voxel_replays = 0u;
  uint32_t budget_probe_replays = 0u;
  uint32_t budget_unculled_indirect = 0u;
  uint32_t budget_unculled_instances = 0u;
  float cam_x = 0.f;
  float cam_y = 0.f;
  float cam_z = 0.f;
  uint32_t probe_fill_active = 0u;
  uint32_t probe_remote_active = 0u;
  uint32_t probe_captures = 0u;
  uint32_t probe_deferred = 0u;
  double gpu_probe_capture_ms = 0.0;
  double gpu_voxelize_shadow_ms = 0.0;
  double gpu_voxelize_camera_ms = 0.0;
  double gpu_refl_trace_ms = 0.0;
  uint32_t probe_cap_shadow = 0u;
  uint32_t probe_cap_camera = 0u;
  uint32_t probe_cap_indirect = 0u;
  uint32_t probe_miss_new_geom = 0u;
  uint32_t probe_miss_key_churn = 0u;
  uint32_t probe_static_cache_replays = 0u;
  uint64_t probe_tris = 0u;
  double gpu_probe_cache_replay_ms = 0.0;
};

struct TraceStatus {
  Phase phase = Phase::Idle;
  double elapsed_s = 0.0;
  uint32_t frame_count = 0u;
  std::string filename = {};
  std::string error = {};
};

namespace internal {

inline std::atomic<bool> g_recording{false};
inline std::atomic<bool> g_requested{false};
inline std::shared_mutex g_mutex;
inline TraceStatus g_status = {};
inline std::vector<TraceRow> g_rows;
inline std::chrono::steady_clock::time_point g_start_time = {};
inline std::chrono::steady_clock::time_point g_last_frame_time = {};
inline std::string g_settings_header = {};

inline std::string MakeTimestampFilename() {
  const std::time_t now = std::time(nullptr);
  std::tm local_tm = {};
  localtime_s(&local_tm, &now);
  return std::format("wrv_capture_trace_{:04d}{:02d}{:02d}_{:02d}{:02d}{:02d}.csv",
                     local_tm.tm_year + 1900, local_tm.tm_mon + 1, local_tm.tm_mday,
                     local_tm.tm_hour, local_tm.tm_min, local_tm.tm_sec);
}

inline void FlushTraceFileLocked() {
  const std::filesystem::path output_dir = renodx::utils::path::GetOutputPath() / "falcomengine-plus";
  std::error_code ec;
  std::filesystem::create_directories(output_dir, ec);
  if (ec) {
    g_status.phase = Phase::Failed;
    g_status.error = "failed to create output directory";
    g_rows.clear();
    return;
  }
  const std::string filename = MakeTimestampFilename();
  const std::filesystem::path file_path = output_dir / filename;
  std::ofstream out(file_path, std::ios::trunc);
  if (!out.is_open()) {
    g_status.phase = Phase::Failed;
    g_status.error = "failed to open trace csv";
    g_rows.clear();
    return;
  }
  out << "# falcomengine-plus 5s unified capture trace\n";
  size_t pos = 0u;
  while (pos < g_settings_header.size()) {
    const size_t newline = g_settings_header.find('\n', pos);
    const std::string line = (newline == std::string::npos)
        ? g_settings_header.substr(pos)
        : g_settings_header.substr(pos, newline - pos);
    if (!line.empty()) {
      out << "# " << line << "\n";
    }
    if (newline == std::string::npos) break;
    pos = newline + 1u;
  }
  out << "frame,dt_ms,need_ext_shadows,ext_static_fill,need_voxels,need_refl_probe,refl_visible,"
         "need_static_cache,need_unculled,budget_ext_replays,budget_voxel_replays,budget_probe_replays,"
         "budget_unculled_indirect,budget_unculled_instances,cam_x,cam_y,cam_z,probe_fill_active,"
         "probe_remote_active,probe_captures,probe_deferred,gpu_probe_capture_ms,gpu_voxelize_shadow_ms,"
         "gpu_voxelize_camera_ms,gpu_refl_trace_ms,probe_cap_shadow,probe_cap_camera,"
         "probe_cap_indirect,probe_miss_new_geom,probe_miss_key_churn,probe_static_cache_replays,"
         "probe_tris,gpu_probe_cache_replay_ms\n";
  for (const TraceRow& row : g_rows) {
    out << std::format(
        "{},{:.3f},{},{},{},{},{},{},{},{},{},{},{},{},{:.4f},{:.4f},{:.4f},{},{},{},{},{:.4f},{:.4f},{:.4f},{:.4f},"
        "{},{},{},{},{},{},{},{:.4f}\n",
        row.frame, row.dt_ms, row.need_ext_shadows, row.ext_static_fill, row.need_voxels, row.need_refl_probe,
        row.refl_visible, row.need_static_cache, row.need_unculled, row.budget_ext_replays,
        row.budget_voxel_replays, row.budget_probe_replays, row.budget_unculled_indirect,
        row.budget_unculled_instances, row.cam_x, row.cam_y, row.cam_z, row.probe_fill_active,
        row.probe_remote_active, row.probe_captures, row.probe_deferred, row.gpu_probe_capture_ms,
        row.gpu_voxelize_shadow_ms, row.gpu_voxelize_camera_ms, row.gpu_refl_trace_ms,
        row.probe_cap_shadow, row.probe_cap_camera, row.probe_cap_indirect,
        row.probe_miss_new_geom, row.probe_miss_key_churn, row.probe_static_cache_replays,
        row.probe_tris, row.gpu_probe_cache_replay_ms);
  }
  g_status.phase = Phase::Done;
  g_status.filename = filename;
  g_status.frame_count = static_cast<uint32_t>(g_rows.size());
  g_status.error.clear();
  g_rows.clear();
}

}  // namespace internal

inline bool IsActive() {
  return internal::g_recording.load(std::memory_order_relaxed)
      || internal::g_requested.load(std::memory_order_relaxed);
}

inline void RequestStart(const std::string& settings_header) {
  if (internal::g_recording.load(std::memory_order_relaxed)) return;
  const std::unique_lock lock(internal::g_mutex);
  internal::g_settings_header = settings_header;
  internal::g_rows.clear();
  internal::g_rows.reserve(600u);
  internal::g_status = TraceStatus{.phase = Phase::Recording};
  internal::g_requested.store(true, std::memory_order_release);
}

inline TraceStatus GetStatus() {
  const std::shared_lock lock(internal::g_mutex);
  return internal::g_status;
}

inline void OnPresent(const TraceRow& row) {
  if (!IsActive()) return;
  const auto now = std::chrono::steady_clock::now();
  const std::unique_lock lock(internal::g_mutex);
  if (internal::g_requested.exchange(false, std::memory_order_acq_rel)) {
    internal::g_start_time = now;
    internal::g_last_frame_time = now;
    internal::g_recording.store(true, std::memory_order_release);
    return;
  }
  if (!internal::g_recording.load(std::memory_order_relaxed)) return;
  TraceRow stamped = row;
  stamped.dt_ms = std::chrono::duration<double, std::milli>(now - internal::g_last_frame_time).count();
  internal::g_last_frame_time = now;
  internal::g_rows.push_back(stamped);
  const double elapsed_s = std::chrono::duration<double>(now - internal::g_start_time).count();
  internal::g_status.elapsed_s = elapsed_s;
  internal::g_status.frame_count = static_cast<uint32_t>(internal::g_rows.size());
  if (elapsed_s >= kTraceDurationSeconds) {
    internal::g_recording.store(false, std::memory_order_release);
    internal::FlushTraceFileLocked();
  }
}

}  // namespace falcom_capture::trace
