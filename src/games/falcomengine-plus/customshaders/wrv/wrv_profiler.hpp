#pragma once

// M2.10 WRV profiler: the one source of WRV GPU timestamps.
//
// A four-frame ring holds one TIMESTAMP_DISJOINT query and a pool of 512 TIMESTAMP queries per frame. Frame N's queries
// are polled at frame N+3 or later with D3D11_ASYNC_GETDATA_DONOTFLUSH, so a slow GPU sinks the sample into a later
// frame instead of stalling the CPU. Every pass bracket (ProfileBegin/ProfileEnd) records one begin/end pair into the
// current slot; a row may receive several pairs in a frame (the relight runs once per cascade, the AO spatial filter
// once per iteration), and they are summed with a call count. An exhausted pool drops the pair and flags the frame
// "overflow".
//
// Measuring is on while WRV Profiler or WRV Debug Log is on. With both off no query object is created or issued, so the
// fast path is the same one atomic load and return the Debug Log had.
//
// The sliding window (Profiler Window frames) and the per-second peak buckets feed one published snapshot. The overlay
// draws it and the clipboard report formats it; both read the same copy under g_profiler_snapshot.mutex.

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <new>
#include <string>

#include "./wrv_types.hpp"

namespace falcom_wrv {
namespace profiler {

// Row ids are shared with the backend and the report; the enum itself lives next to the other WRV publication types.
using WrvGpuRow = falcom_wrv::WrvGpuRow;
using WrvCpuRow = falcom_wrv::WrvCpuRow;

inline constexpr uint32_t kRingFrames = 4u;
inline constexpr uint32_t kMaxPairs = 256u;
inline constexpr uint32_t kMaxTimestampQueries = kMaxPairs * 2u;
inline constexpr uint32_t kMaxNesting = 64u;
inline constexpr uint32_t kMaxWindowFrames = 600u;
inline constexpr uint32_t kPeakSeconds = 30u;
inline constexpr uint32_t kWorstFrames = 5u;

// General WRV -> WRV Profiler settings, bound in addon.cpp.
inline float g_profiler_enabled = 0.f;
inline float g_profiler_window = 120.f;
inline float g_profiler_cpu = 1.f;
inline float g_profiler_counters = 1.f;
inline float g_profiler_memory = 1.f;
inline float g_profiler_opacity = 0.85f;
inline std::atomic<bool> g_paused{false};
inline std::atomic<bool> g_reset_requested{false};
inline std::atomic<bool> g_debug_log_measuring{false};

inline void SetDebugLogMeasuring(bool enabled) { g_debug_log_measuring.store(enabled, std::memory_order_relaxed); }

inline bool ProfilerOn() { return g_profiler_enabled >= 0.5f; }

inline bool Measuring() {
  return ProfilerOn() || g_debug_log_measuring.load(std::memory_order_relaxed);
}

inline uint32_t WindowFrames() {
  const long frames = std::lround(std::isfinite(g_profiler_window) ? g_profiler_window : 120.f);
  return static_cast<uint32_t>(std::clamp(frames, 10L, static_cast<long>(kMaxWindowFrames)));
}

inline constexpr std::array<const char*, kWrvGpuRowCount> kWrvGpuRowLabels = {
    "Clipmap clear",
    "Voxelize camera",
    "Voxelize shadow",
    "Radiance",
    "Inject G-buffer",
    "Relight C0",
    "Relight C1",
    "Relight C2",
    "Relight C3",
    "Relight C4",
    "Relight C5",
    "Relight C6",
    "Relight C7",
    "Aniso mips +X",
    "Aniso mips -X",
    "Aniso mips +Y",
    "Aniso mips -Y",
    "Aniso mips +Z",
    "Aniso mips -Z",
    "Diffuse AO",
    "AO temporal",
    "AO spatial",
    "AO upsample",
    "GI downsample",
    "GI SH trace",
    "GI SH temporal",
    "GI SH history copy",
    "GI SH upsample",
    "GI SH final",
    "Sky capture",
    "Sky resolve",
    "Refl guide",
    "Refl trace",
    "Refl resolve",
    "Hi-Z",
    "SSR classify",
    "SSR intersect",
    "DNSR spatial",
    "DNSR temporal",
    "DNSR blur",
    "Debug view",
    "Copy scene cb",
    "Scene colour copy",
    "Copy lamp readback",
    "Copy octant readback",
    "Water trace",
    "Refl cache write",
    "Refl probe capture",
    "Refl probe cache replay",
    "Refl probe seed",
    "Refl probe colour",
    "Refl probe gather",
    "Refl probe mips",
    "Refl hole fill",
    "Refl probe floor",
    "Water hole fill",
    "Water temporal",
    "Forward trace",
    "Forward replay",
    "Game lighting draw",
    "Kai reflective draw",
};

inline constexpr std::array<const char*, kWrvCpuRowCount> kWrvCpuRowLabels = {
    "Draw observation", "Static reissue", "Lighting setup", "Sky capture host",
    "Clipmap origin",   "Constant uploads", "Lamp poll",     "Present work",
};

// One frame's CPU and counter inputs, read from the spike recorder and backend state when the frame closes. GPU values
// arrive later, when the query ring resolves that frame.
struct WrvProfilerFrameInputs {
  std::array<double, kWrvCpuRowCount> cpu_us = {};
  WrvProfilerCounters counters = {};
  std::array<double, kWrvProfilerMemoryRows> memory_mb = {};
  double frame_time_ms = 0.0;
  double frame_gpu_ms = 0.0;
};

namespace internal {

inline int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

struct FrameSlot {
  ID3D11Query* disjoint = nullptr;
  std::array<ID3D11Query*, kMaxTimestampQueries> timestamps = {};
  std::array<WrvGpuRow, kMaxPairs> rows = {};
  std::array<uint32_t, kMaxNesting> stack = {};
  uint32_t depth = 0u;
  uint32_t pair_count = 0u;
  bool open = false;
  bool pending = false;
  bool overflow = false;
  uint64_t frame = 0u;
  int64_t end_ms = 0;
  WrvProfilerFrameInputs inputs = {};
};

struct FrameRecord {
  int64_t time_ms = 0;
  double frame_time_ms = 0.0;
  double frame_gpu_ms = 0.0;
  std::array<double, kWrvGpuRowCount> gpu = {};
  std::array<uint32_t, kWrvGpuRowCount> calls = {};
  std::array<double, kWrvCpuRowCount> cpu = {};
  WrvProfilerCounters counters = {};
  std::array<double, kWrvProfilerMemoryRows> memory_mb = {};
};

struct PeakBucket {
  int64_t second = -1;
  double value = 0.0;
};

struct CountBucket {
  int64_t second = -1;
  uint32_t count = 0u;
};

struct WorstRecord {
  WrvProfilerWorstFrame frame = {};
  int64_t time_ms = 0;
};

inline std::array<FrameSlot, kRingFrames> g_slots;
inline uint32_t g_current_slot = kRingFrames;
// True while the previous present ended measuring, so a present with measuring off can return without touching the stats.
inline bool g_was_measuring = false;
inline std::array<FrameRecord, kMaxWindowFrames> g_window;
inline uint32_t g_window_next = 0u;
inline uint32_t g_window_count = 0u;
inline uint64_t g_frames_sampled = 0u;
inline uint64_t g_overflow_frames = 0u;
inline uint64_t g_disjoint_frames = 0u;
inline double g_measuring_ms = 0.0;
inline std::array<std::array<PeakBucket, kPeakSeconds>, kWrvGpuRowCount> g_gpu_peaks;
inline std::array<std::array<PeakBucket, kPeakSeconds>, kWrvCpuRowCount> g_cpu_peaks;
inline std::array<PeakBucket, kPeakSeconds> g_frame_peaks;
inline std::array<CountBucket, kPeakSeconds> g_frame_over_2x;
inline std::array<WorstRecord, kWorstFrames> g_worst;
inline uint32_t g_worst_count = 0u;
inline uint64_t g_latest_frame = 0u;
inline std::shared_mutex g_snapshot_mutex;

inline void ReleaseSlotQueries(FrameSlot& slot) {
  if (slot.disjoint != nullptr) {
    slot.disjoint->Release();
    slot.disjoint = nullptr;
  }
  for (ID3D11Query*& query : slot.timestamps) {
    if (query != nullptr) {
      query->Release();
      query = nullptr;
    }
  }
  slot.open = false;
  slot.pending = false;
  slot.pair_count = 0u;
  slot.depth = 0u;
}

inline bool EnsureSlotQueries(FrameSlot& slot, ID3D11Device* device) {
  if (device == nullptr) return false;
  if (slot.disjoint == nullptr) {
    const D3D11_QUERY_DESC desc = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0u};
    if (FAILED(device->CreateQuery(&desc, &slot.disjoint))) {
      slot.disjoint = nullptr;
      return false;
    }
  }
  const D3D11_QUERY_DESC timestamp_desc = {.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0u};
  for (ID3D11Query*& query : slot.timestamps) {
    if (query != nullptr) continue;
    if (FAILED(device->CreateQuery(&timestamp_desc, &query))) {
      query = nullptr;
      return false;
    }
  }
  return true;
}

inline void ClearStats() {
  // Reset element by element: `g_window = {}` builds the whole 523 KB array as a temporary on the stack and overflows it.
  for (FrameRecord& record : g_window) record = {};
  g_window_next = 0u;
  g_window_count = 0u;
  g_frames_sampled = 0u;
  g_overflow_frames = 0u;
  g_disjoint_frames = 0u;
  g_measuring_ms = 0.0;
  for (auto& row : g_gpu_peaks) row = {};
  for (auto& row : g_cpu_peaks) row = {};
  g_frame_peaks = {};
  g_frame_over_2x = {};
  g_worst = {};
  g_worst_count = 0u;
}

// Peak 30 s: per-second buckets. The bucket is found by second modulo 30, so reading is a fixed 30-entry scan and a
// value older than 30 s is ignored rather than needing an eviction pass.
inline void RecordPeak(std::array<PeakBucket, kPeakSeconds>& buckets, int64_t second, double value) {
  PeakBucket& bucket = buckets[static_cast<uint32_t>(second % static_cast<int64_t>(kPeakSeconds))];
  if (bucket.second != second) {
    bucket.second = second;
    bucket.value = value;
  } else {
    bucket.value = std::max(bucket.value, value);
  }
}

inline double Peak30(const std::array<PeakBucket, kPeakSeconds>& buckets, int64_t now_second) {
  double peak = 0.0;
  for (const PeakBucket& bucket : buckets) {
    if (bucket.second < 0 || now_second - bucket.second >= static_cast<int64_t>(kPeakSeconds)) continue;
    peak = std::max(peak, bucket.value);
  }
  return peak;
}

inline void InsertWorst(const WrvProfilerWorstFrame& frame, int64_t time_ms) {
  // Drop anything older than 30 s first so an expired entry never holds one of the five slots.
  const int64_t limit_ms = time_ms - static_cast<int64_t>(kPeakSeconds) * 1000;
  uint32_t count = 0u;
  for (uint32_t index = 0u; index < g_worst_count; ++index) {
    if (g_worst[index].time_ms <= limit_ms) continue;
    if (count != index) g_worst[count] = g_worst[index];
    count += 1u;
  }
  g_worst_count = count;
  uint32_t replace = g_worst_count;
  if (g_worst_count < kWorstFrames) {
    replace = g_worst_count;
    g_worst_count += 1u;
  } else {
    replace = 0u;
    for (uint32_t index = 1u; index < g_worst_count; ++index) {
      if (g_worst[index].frame.interval_ms < g_worst[replace].frame.interval_ms) replace = index;
    }
    if (frame.interval_ms <= g_worst[replace].frame.interval_ms) return;
  }
  g_worst[replace].frame = frame;
  g_worst[replace].time_ms = time_ms;
}

inline void BuildSnapshot();

inline void RecordFrame(int64_t now_ms, const FrameSlot& slot, const std::array<double, kWrvGpuRowCount>& gpu_ms,
                        const std::array<uint32_t, kWrvGpuRowCount>& gpu_calls) {
  if (g_paused.load(std::memory_order_relaxed)) return;
  const int64_t second = now_ms / 1000;

  FrameRecord& record = g_window[g_window_next];
  record = {};
  record.time_ms = now_ms;
  record.frame_time_ms = slot.inputs.frame_time_ms;
  record.frame_gpu_ms = slot.inputs.frame_gpu_ms;
  record.gpu = gpu_ms;
  record.calls = gpu_calls;
  record.cpu = slot.inputs.cpu_us;
  record.counters = slot.inputs.counters;
  record.memory_mb = slot.inputs.memory_mb;
  g_window_next = (g_window_next + 1u) % kMaxWindowFrames;
  if (g_window_count < kMaxWindowFrames) g_window_count += 1u;
  g_frames_sampled += 1u;

  double frame_time_avg = 0.0;
  for (uint32_t index = 0u; index < g_window_count; ++index) {
    frame_time_avg += g_window[index].frame_time_ms;
  }
  frame_time_avg = g_window_count != 0u ? frame_time_avg / static_cast<double>(g_window_count) : 0.0;

  for (uint32_t row = 0u; row < kWrvGpuRowCount; ++row) {
    RecordPeak(g_gpu_peaks[row], second, gpu_ms[row]);
  }
  for (uint32_t row = 0u; row < kWrvCpuRowCount; ++row) {
    RecordPeak(g_cpu_peaks[row], second, slot.inputs.cpu_us[row]);
  }
  RecordPeak(g_frame_peaks, second, slot.inputs.frame_time_ms);

  CountBucket& over = g_frame_over_2x[static_cast<uint32_t>(second % static_cast<int64_t>(kPeakSeconds))];
  if (over.second != second) {
    over.second = second;
    over.count = 0u;
  }
  if (frame_time_avg > 0.0 && slot.inputs.frame_time_ms > frame_time_avg * 2.0) over.count += 1u;

  double wrv_compute_ms = 0.0;
  for (uint32_t row = 0u; row < kWrvGpuComputeRows; ++row) {
    wrv_compute_ms += gpu_ms[row];
  }
  double cpu_total_us = 0.0;
  for (double value : slot.inputs.cpu_us) cpu_total_us += value;

  WrvProfilerWorstFrame worst = {};
  worst.valid = true;
  worst.frame = slot.frame;
  worst.interval_ms = slot.inputs.frame_time_ms;
  worst.wrv_gpu_ms = wrv_compute_ms + gpu_ms[static_cast<uint32_t>(WrvGpuRow::GAME_LIGHTING_DRAW)]
      + gpu_ms[static_cast<uint32_t>(WrvGpuRow::KAI_REFLECTIVE_DRAW)];
  worst.cpu_ms = cpu_total_us / 1000.0;
  worst.reissue_direct = static_cast<uint64_t>(slot.inputs.counters.reissue_direct);
  worst.reissue_indirect = static_cast<uint64_t>(slot.inputs.counters.reissue_indirect);
  worst.reissue_triangles = static_cast<uint64_t>(slot.inputs.counters.reissue_triangles);
  worst.wave_active = slot.inputs.counters.wave_active >= 0.5;
  worst.origin_stepped = slot.inputs.counters.origin_steps > 0.5;
  for (uint32_t top = 0u; top < worst.top.size(); ++top) {
    uint32_t best = kWrvGpuRowCount;
    for (uint32_t row = 0u; row < kWrvGpuRowCount; ++row) {
      if (gpu_ms[row] <= 0.0) continue;
      bool already = false;
      for (uint32_t placed = 0u; placed < top; ++placed) {
        if (worst.top[placed].name == kWrvGpuRowLabels[row]) already = true;
      }
      if (already) continue;
      if (best == kWrvGpuRowCount || gpu_ms[row] > gpu_ms[best]) best = row;
    }
    if (best == kWrvGpuRowCount) break;
    worst.top[top] = {.name = kWrvGpuRowLabels[best], .ms = gpu_ms[best]};
  }
  InsertWorst(worst, now_ms);

  g_measuring_ms += static_cast<double>(slot.inputs.frame_time_ms > 0.0 ? slot.inputs.frame_time_ms : 0.0);
  BuildSnapshot();
}

inline bool PollSlot(ID3D11DeviceContext* context, FrameSlot& slot) {
  if (!slot.pending || context == nullptr) return !slot.pending;
  // A sample is read at frame N+3 or later, so the query results are certainly complete and GetData never has to wait.
  if (g_latest_frame < slot.frame + 3u) return false;
  D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
  const HRESULT result = context->GetData(slot.disjoint, &disjoint, sizeof(disjoint),
                                          D3D11_ASYNC_GETDATA_DONOTFLUSH);
  if (result == S_FALSE) return false;
  slot.pending = false;
  if (result != S_OK || disjoint.Disjoint || disjoint.Frequency == 0u) {
    g_disjoint_frames += 1u;
    slot.overflow = false;
  } else {
    std::array<double, kWrvGpuRowCount> gpu_ms = {};
    std::array<uint32_t, kWrvGpuRowCount> gpu_calls = {};
    for (uint32_t pair = 0u; pair < slot.pair_count; ++pair) {
      UINT64 begin = 0u;
      UINT64 end = 0u;
      if (context->GetData(slot.timestamps[pair * 2u], &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
          || context->GetData(slot.timestamps[pair * 2u + 1u], &end, sizeof(end),
                              D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
          || end <= begin) {
        continue;
      }
      const uint32_t row = static_cast<uint32_t>(slot.rows[pair]);
      gpu_ms[row] += static_cast<double>(end - begin) * 1000.0 / static_cast<double>(disjoint.Frequency);
      gpu_calls[row] += 1u;
    }
    if (slot.overflow) g_overflow_frames += 1u;
    RecordFrame(slot.end_ms, slot, gpu_ms, gpu_calls);
  }
  slot.pair_count = 0u;
  slot.depth = 0u;
  slot.overflow = false;
  return true;
}

inline void BuildSnapshot() {
  WrvProfilerSnapshot snapshot = {};
  snapshot.measuring = Measuring();
  snapshot.profiler_on = ProfilerOn();
  snapshot.debug_log_on = g_debug_log_measuring.load(std::memory_order_relaxed);
  snapshot.paused = g_paused.load(std::memory_order_relaxed);
  snapshot.window_frames = WindowFrames();
  snapshot.frames_sampled = static_cast<uint32_t>(std::min<uint64_t>(g_frames_sampled, 0xFFFFFFFFu));
  snapshot.overflow_frames = g_overflow_frames;
  snapshot.disjoint_frames = g_disjoint_frames;
  snapshot.profiler_on_seconds = g_measuring_ms / 1000.0;

  {
    const std::shared_lock runtime_lock(g_runtime_stats.mutex);
    snapshot.tier = g_runtime_stats.tier;
    snapshot.cascade_count = g_runtime_stats.cascade_count;
    for (uint32_t axis = 0u; axis < 3u; ++axis) snapshot.grid[axis] = g_runtime_stats.grid[axis];
    snapshot.voxel_size = g_runtime_stats.voxel_size;
    snapshot.internal_w = g_runtime_stats.internal_depth_w;
    snapshot.internal_h = g_runtime_stats.internal_depth_h;
  }

  const uint32_t window = std::min(WindowFrames(), g_window_count);
  const int64_t now_ms = NowMs();
  const int64_t now_second = now_ms / 1000;
  if (window == 0u) {
    // Keep the row labels so the window and report show the full row list while the first samples are still in flight.
    for (uint32_t row = 0u; row < kWrvGpuRowCount; ++row) snapshot.gpu[row].name = kWrvGpuRowLabels[row];
    for (uint32_t row = 0u; row < kWrvCpuRowCount; ++row) snapshot.cpu[row].name = kWrvCpuRowLabels[row];
    const std::unique_lock lock(internal::g_snapshot_mutex);
    snapshot.version = g_profiler_snapshot.version + 1u;
    g_profiler_snapshot = snapshot;
    return;
  }
  const uint32_t first = (g_window_next + kMaxWindowFrames - window) % kMaxWindowFrames;
  const FrameRecord& last_record = g_window[(g_window_next + kMaxWindowFrames - 1u) % kMaxWindowFrames];

  std::array<double, kWrvGpuRowCount> gpu_avg = {};
  std::array<double, kWrvGpuRowCount> gpu_min = {};
  std::array<double, kWrvGpuRowCount> gpu_max = {};
  std::array<double, kWrvGpuRowCount> gpu_last = {};
  std::array<double, kWrvGpuRowCount> gpu_calls = {};
  std::array<double, kWrvCpuRowCount> cpu_avg = {};
  std::array<double, kWrvCpuRowCount> cpu_min = {};
  std::array<double, kWrvCpuRowCount> cpu_max = {};
  std::array<double, kWrvCpuRowCount> cpu_last = {};
  WrvProfilerCounters counters = {};
  double frame_time_avg = 0.0;

  for (uint32_t row = 0u; row < kWrvGpuRowCount; ++row) {
    gpu_min[row] = std::numeric_limits<double>::max();
    gpu_max[row] = 0.0;
  }
  for (uint32_t row = 0u; row < kWrvCpuRowCount; ++row) {
    cpu_min[row] = std::numeric_limits<double>::max();
    cpu_max[row] = 0.0;
  }

  for (uint32_t index = 0u; index < window; ++index) {
    const FrameRecord& record = g_window[(first + index) % kMaxWindowFrames];
    frame_time_avg += record.frame_time_ms;
    for (uint32_t row = 0u; row < kWrvGpuRowCount; ++row) {
      gpu_avg[row] += record.gpu[row];
      gpu_min[row] = std::min(gpu_min[row], record.gpu[row]);
      gpu_max[row] = std::max(gpu_max[row], record.gpu[row]);
      gpu_calls[row] += static_cast<double>(record.calls[row]);
    }
    for (uint32_t row = 0u; row < kWrvCpuRowCount; ++row) {
      cpu_avg[row] += record.cpu[row];
      cpu_min[row] = std::min(cpu_min[row], record.cpu[row]);
      cpu_max[row] = std::max(cpu_max[row], record.cpu[row]);
    }
    counters.draws_observed += record.counters.draws_observed;
    counters.reissue_direct += record.counters.reissue_direct;
    counters.reissue_indirect += record.counters.reissue_indirect;
    counters.reissue_triangles += record.counters.reissue_triangles;
    counters.wave_active += record.counters.wave_active;
    counters.origin_steps += record.counters.origin_steps;
    counters.relight_slices += record.counters.relight_slices;
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      counters.relight_slices_per_cascade[cascade] += record.counters.relight_slices_per_cascade[cascade];
    }
    counters.lamps_uploaded += record.counters.lamps_uploaded;
    counters.octants_occupied += record.counters.octants_occupied;
    counters.mips_refreshed += record.counters.mips_refreshed;
  }
  const double count = static_cast<double>(window);
  frame_time_avg /= count;
  for (uint32_t row = 0u; row < kWrvGpuRowCount; ++row) {
    gpu_avg[row] /= count;
    gpu_calls[row] /= count;
    gpu_last[row] = last_record.gpu[row];
  }
  for (uint32_t row = 0u; row < kWrvCpuRowCount; ++row) {
    cpu_avg[row] /= count;
    cpu_last[row] = last_record.cpu[row];
  }
  WrvProfilerCounters counter_avg = counters;
  for (double* value : {&counter_avg.draws_observed, &counter_avg.reissue_direct, &counter_avg.reissue_indirect,
                        &counter_avg.reissue_triangles, &counter_avg.wave_active, &counter_avg.origin_steps,
                        &counter_avg.relight_slices, &counter_avg.lamps_uploaded, &counter_avg.octants_occupied,
                        &counter_avg.mips_refreshed}) {
    *value /= count;
  }
  for (double& value : counter_avg.relight_slices_per_cascade) value /= count;

  double wrv_compute_ms = 0.0;
  for (uint32_t row = 0u; row < kWrvGpuComputeRows; ++row) wrv_compute_ms += gpu_avg[row];
  const double consumers_ms =
      gpu_avg[static_cast<uint32_t>(WrvGpuRow::WATER_TRACE)]
      + gpu_avg[static_cast<uint32_t>(WrvGpuRow::GAME_LIGHTING_DRAW)]
      + gpu_avg[static_cast<uint32_t>(WrvGpuRow::KAI_REFLECTIVE_DRAW)];
  snapshot.wrv_compute_ms = wrv_compute_ms;
  snapshot.wrv_with_consumers_ms = wrv_compute_ms + consumers_ms;
  snapshot.frame_gpu_ms = last_record.frame_gpu_ms;
  snapshot.wrv_percent_of_frame =
      snapshot.frame_gpu_ms > 0.0 ? snapshot.wrv_with_consumers_ms / snapshot.frame_gpu_ms * 100.0 : 0.0;

  for (uint32_t row = 0u; row < kWrvGpuRowCount; ++row) {
    WrvProfilerRowStat& stat = snapshot.gpu[row];
    stat.name = kWrvGpuRowLabels[row];
    stat.last = gpu_last[row];
    stat.avg = gpu_avg[row];
    stat.min = gpu_min[row] == std::numeric_limits<double>::max() ? 0.0 : gpu_min[row];
    stat.max = gpu_max[row];
    stat.peak30s = Peak30(g_gpu_peaks[row], now_second);
    stat.percent_of_wrv = wrv_compute_ms > 0.0 ? gpu_avg[row] / wrv_compute_ms * 100.0 : 0.0;
    stat.calls_per_frame = gpu_calls[row];
    stat.active = gpu_calls[row] > 0.0 || gpu_avg[row] > 0.0;
  }
  for (uint32_t row = 0u; row < kWrvCpuRowCount; ++row) {
    WrvProfilerRowStat& stat = snapshot.cpu[row];
    stat.name = kWrvCpuRowLabels[row];
    stat.last = cpu_last[row];
    stat.avg = cpu_avg[row];
    stat.min = cpu_min[row] == std::numeric_limits<double>::max() ? 0.0 : cpu_min[row];
    stat.max = cpu_max[row];
    stat.peak30s = Peak30(g_cpu_peaks[row], now_second);
    stat.calls_per_frame = 1.0;
    stat.active = cpu_avg[row] > 0.0;
  }

  snapshot.counters = counter_avg;
  snapshot.memory_mb = last_record.memory_mb;

  snapshot.frame_time_last = last_record.frame_time_ms;
  snapshot.frame_time_avg = frame_time_avg;
  snapshot.frame_time_peak30s = Peak30(g_frame_peaks, now_second);
  uint32_t over_2x = 0u;
  for (const CountBucket& bucket : g_frame_over_2x) {
    if (bucket.second < 0 || now_second - bucket.second >= static_cast<int64_t>(kPeakSeconds)) continue;
    over_2x += bucket.count;
  }
  snapshot.frames_over_2x_30s = over_2x;

  snapshot.worst_count = 0u;
  for (uint32_t index = 0u; index < g_worst_count; ++index) {
    const double age_seconds = static_cast<double>(now_ms - g_worst[index].time_ms) / 1000.0;
    if (age_seconds >= static_cast<double>(kPeakSeconds)) continue;
    snapshot.worst[snapshot.worst_count] = g_worst[index].frame;
    snapshot.worst[snapshot.worst_count].age_seconds = age_seconds;
    snapshot.worst_count += 1u;
  }

  const std::unique_lock lock(internal::g_snapshot_mutex);
  snapshot.version = g_profiler_snapshot.version + 1u;
  g_profiler_snapshot = snapshot;
}

}  // namespace internal

// Frame lifecycle. BeginFrame runs from the first observed draw of a frame, EndFrame from present. EndFrame polls every
// pending slot without flushing; a sample the GPU has not finished simply waits for the next present.
inline void BeginFrame(ID3D11DeviceContext* context, uint64_t frame) {
  if (!Measuring() || context == nullptr) {
    internal::g_current_slot = kRingFrames;
    return;
  }
  const uint32_t index = static_cast<uint32_t>(frame % kRingFrames);
  internal::g_latest_frame = std::max(internal::g_latest_frame, frame);
  internal::FrameSlot& slot = internal::g_slots[index];
  if (slot.pending) internal::PollSlot(context, slot);
  if (slot.pending) {
    internal::g_current_slot = kRingFrames;
    return;
  }
  ID3D11Device* device = nullptr;
  context->GetDevice(&device);
  const bool ready = internal::EnsureSlotQueries(slot, device);
  if (device != nullptr) device->Release();
  if (!ready) {
    internal::g_current_slot = kRingFrames;
    return;
  }
  slot.open = true;
  slot.pending = false;
  slot.overflow = false;
  slot.pair_count = 0u;
  slot.depth = 0u;
  slot.frame = frame;
  slot.inputs = {};
  context->Begin(slot.disjoint);
  internal::g_current_slot = index;
}

inline void EndFrame(ID3D11DeviceContext* context, const WrvProfilerFrameInputs& inputs) {
  const bool measuring = Measuring();
  if (!measuring && !internal::g_was_measuring) return;
  if (g_reset_requested.exchange(false, std::memory_order_relaxed)) {
    // Drop the frame in progress and every in-flight sample: a reset must not be repopulated by frames that ended just
    // before it. Open queries are still closed so their pool slots come back.
    if (internal::g_current_slot < kRingFrames) {
      internal::FrameSlot& slot = internal::g_slots[internal::g_current_slot];
      if (context != nullptr) {
        while (slot.depth > 0u) {
          const uint32_t pair = slot.stack[--slot.depth];
          if (pair < kMaxPairs && slot.timestamps[pair * 2u + 1u] != nullptr) {
            context->End(slot.timestamps[pair * 2u + 1u]);
          }
        }
        if (slot.disjoint != nullptr) context->End(slot.disjoint);
      }
      slot.open = false;
      slot.pending = false;
      slot.pair_count = 0u;
      slot.depth = 0u;
      internal::g_current_slot = kRingFrames;
    }
    for (internal::FrameSlot& slot : internal::g_slots) {
      slot.pending = false;
      slot.pair_count = 0u;
      slot.depth = 0u;
    }
    internal::ClearStats();
  }
  if (!measuring) {
    // Leaving measurement: release the pool once and publish the last numbers; later presents take the early return.
    internal::g_was_measuring = false;
    for (internal::FrameSlot& slot : internal::g_slots) {
      if (slot.disjoint != nullptr || slot.timestamps[0] != nullptr) internal::ReleaseSlotQueries(slot);
    }
    internal::g_current_slot = kRingFrames;
    internal::BuildSnapshot();
    return;
  }
  internal::g_was_measuring = true;
  if (internal::g_current_slot < kRingFrames) {
    internal::FrameSlot& slot = internal::g_slots[internal::g_current_slot];
    if (context == nullptr) {
      // Without a context the frame's queries cannot be closed; drop the slot so the next frame can start cleanly.
      slot.open = false;
      slot.pending = false;
      slot.pair_count = 0u;
      slot.depth = 0u;
    } else {
      while (slot.depth > 0u) {
        const uint32_t pair = slot.stack[--slot.depth];
        if (pair < kMaxPairs && slot.timestamps[pair * 2u + 1u] != nullptr) {
          context->End(slot.timestamps[pair * 2u + 1u]);
        }
      }
      context->End(slot.disjoint);
      slot.open = false;
      slot.pending = true;
      slot.end_ms = internal::NowMs();
      slot.inputs = inputs;
    }
    internal::g_current_slot = kRingFrames;
  }
  for (internal::FrameSlot& slot : internal::g_slots) {
    if (slot.pending) internal::PollSlot(context, slot);
  }
}

// One GPU bracket. Begin pushes a pair, End closes the matching pair (LIFO). A pool exhaustion drops the pair and flags
// the frame overflow; the sentinel keeps an unmatched End from closing another row's pair.
inline void Begin(ID3D11DeviceContext* context, WrvGpuRow row) {
  if (internal::g_current_slot >= kRingFrames || context == nullptr) return;
  internal::FrameSlot& slot = internal::g_slots[internal::g_current_slot];
  if (!slot.open) return;
  if (slot.depth >= kMaxNesting) {
    slot.overflow = true;
    return;
  }
  if (slot.pair_count >= kMaxPairs) {
    slot.overflow = true;
    slot.stack[slot.depth++] = kMaxPairs;
    return;
  }
  const uint32_t pair = slot.pair_count;
  if (slot.timestamps[pair * 2u] == nullptr || slot.timestamps[pair * 2u + 1u] == nullptr) {
    slot.overflow = true;
    slot.stack[slot.depth++] = kMaxPairs;
    return;
  }
  slot.rows[pair] = row;
  slot.pair_count += 1u;
  context->End(slot.timestamps[pair * 2u]);
  slot.stack[slot.depth++] = pair;
}

inline void End(ID3D11DeviceContext* context, WrvGpuRow row) {
  (void)row;
  if (internal::g_current_slot >= kRingFrames || context == nullptr) return;
  internal::FrameSlot& slot = internal::g_slots[internal::g_current_slot];
  if (slot.depth == 0u) return;
  const uint32_t pair = slot.stack[--slot.depth];
  if (pair >= kMaxPairs) return;
  if (slot.timestamps[pair * 2u + 1u] != nullptr) context->End(slot.timestamps[pair * 2u + 1u]);
}

inline void ResetStats() {
  // The window runs on the overlay thread; the ring is render-thread state, so the reset is consumed at the next present.
  g_reset_requested.store(true, std::memory_order_relaxed);
}

// UI-safe copy of the published snapshot for the overlay and the report builder.
inline bool CopySnapshot(WrvProfilerSnapshot* snapshot) {
  if (snapshot == nullptr) return false;
  const std::shared_lock lock(internal::g_snapshot_mutex);
  *snapshot = g_profiler_snapshot;
  return true;
}

inline void OnDestroyDevice() {
  for (internal::FrameSlot& slot : internal::g_slots) internal::ReleaseSlotQueries(slot);
  internal::g_current_slot = kRingFrames;
  internal::g_was_measuring = false;
  internal::ClearStats();
}

// The one text builder the profiler's Copy Report and the Debug Log report both use.
inline double LastGpuRowMs(WrvGpuRow row) {
  const std::shared_lock lock(internal::g_snapshot_mutex);
  if (internal::g_window_count == 0u) return 0.0;
  const uint32_t latest_index =
      (internal::g_window_next + kMaxWindowFrames - 1u) % kMaxWindowFrames;
  const auto row_index = static_cast<size_t>(row);
  if (row_index >= kWrvGpuRowCount) return 0.0;
  return internal::g_window[latest_index].gpu[row_index];
}

inline std::string BuildReportText(const char* game) {
  WrvProfilerSnapshot snapshot;
  {
    const std::shared_lock lock(internal::g_snapshot_mutex);
    snapshot = g_profiler_snapshot;
  }
  const auto tier_name = [](uint32_t tier) {
    switch (tier) {
      case static_cast<uint32_t>(WrvTier::Low): return "low";
      case static_cast<uint32_t>(WrvTier::Mid): return "mid";
      case static_cast<uint32_t>(WrvTier::High): return "high";
      case static_cast<uint32_t>(WrvTier::Custom): return "custom";
      default: return "off";
    }
  };
  const bool measuring = Measuring();
  std::string text = "[wrv_profiler]\n";
  text += std::format("  game={} tier={} window_frames={} frames_sampled={} overflow={} disjoint={} on_time={:.1f}s "
                      "measuring={} paused={}\n",
                      game != nullptr ? game : "unknown", tier_name(snapshot.tier), snapshot.window_frames,
                      snapshot.frames_sampled, snapshot.overflow_frames, snapshot.disjoint_frames,
                      snapshot.profiler_on_seconds, snapshot.measuring ? "on" : "off", snapshot.paused ? "yes" : "no");
  std::string voxel_sizes;
  for (uint32_t cascade = 0u; cascade < snapshot.cascade_count && cascade < kMaxWrvCascades; ++cascade) {
    voxel_sizes += std::format("{}{:.2f}", cascade == 0u ? "" : "/", snapshot.voxel_size[cascade]);
  }
  text += std::format("  volume_cascades={} grid={}x{}x{} voxel_m={} internal_res={}x{}\n", snapshot.cascade_count,
                      snapshot.grid[0], snapshot.grid[1], snapshot.grid[2], voxel_sizes, snapshot.internal_w,
                      snapshot.internal_h);
  text += std::format("[frame_time]\n  last_ms={:.3f} avg_ms={:.3f} peak30s_ms={:.3f} over_2x_30s={} frame_gpu_ms={:.3f}\n",
                      snapshot.frame_time_last, snapshot.frame_time_avg, snapshot.frame_time_peak30s,
                      snapshot.frames_over_2x_30s, snapshot.frame_gpu_ms);
  if (!measuring) {
    text += "[timings_ms]\n  unavailable (turn on WRV Profiler or WRV Debug Log)\n";
    return text;
  }

  const auto format_row = [](const WrvProfilerRowStat& row, bool show_percent) {
    if (!row.active) {
      return std::format("  {:<24} {:>8} {:>8} {:>8} {:>8} {:>8} {:>6} {:>6}\n", row.name, "-", "-", "-", "-", "-",
                         "-", "-");
    }
    const std::string percent = show_percent ? std::format("{:.1f}%", row.percent_of_wrv) : std::string("-");
    return std::format("  {:<24} {:>8.3f} {:>8.3f} {:>8.3f} {:>8.3f} {:>8.3f} {:>6} {:>6.2f}\n", row.name, row.last,
                       row.avg, row.min, row.max, row.peak30s, percent, row.calls_per_frame);
  };

  text += std::format("[timings_ms]\n  {:<24} {:>8} {:>8} {:>8} {:>8} {:>8} {:>6} {:>6}\n", "Name", "Last", "Avg", "Min",
                      "Max", "Peak30", "%WRV", "Calls");
  for (uint32_t row = 0u; row < kWrvGpuRowCount; ++row) {
    if (row >= static_cast<uint32_t>(WrvGpuRow::RELIGHT_C0)
        && row <= static_cast<uint32_t>(WrvGpuRow::RELIGHT_C7)
        && row - static_cast<uint32_t>(WrvGpuRow::RELIGHT_C0) >= snapshot.cascade_count) {
      continue;
    }
    text += format_row(snapshot.gpu[row], true);
    if (row == static_cast<uint32_t>(WrvGpuRow::ANISO_MIP_NEG_Z)) {
      text += std::format("  {:<24} {:>8.2f} cascades refreshed/frame\n", "Mips refreshed",
                          snapshot.counters.mips_refreshed);
    }
  }
  text += std::format("  {:<24} {:>8.3f} {:>8.3f} {:>8} {:>8} {:>8} {:>6} {:>6}\n", "WRV compute total",
                      snapshot.wrv_compute_ms, snapshot.wrv_compute_ms, "-", "-", "-", "-", "-");
  text += std::format("  {:<24} {:>8.3f} {:>8.3f} {:>8} {:>8} {:>8} {:>6} {:>6}\n", "WRV + consumers",
                      snapshot.wrv_with_consumers_ms, snapshot.wrv_with_consumers_ms, "-", "-", "-", "-", "-");
  text += std::format("  {:<24} {:>8.3f} {:>8.3f} {:>8} {:>8} {:>8} {:>6} {:>6}\n", "Frame GPU",
                      snapshot.frame_gpu_ms, snapshot.frame_gpu_ms, "-", "-", "-", "-", "-");
  text += std::format("  {:<24} {:>8.1f} {:>8.1f} {:>8} {:>8} {:>8} {:>6} {:>6}\n", "WRV % of frame",
                      snapshot.wrv_percent_of_frame, snapshot.wrv_percent_of_frame, "-", "-", "-", "-", "-");

  text += std::format("[cpu_us]\n  {:<24} {:>8} {:>8} {:>8} {:>8} {:>8} {:>6} {:>6}\n", "Name", "Last", "Avg", "Min",
                      "Max", "Peak30", "", "");
  for (const WrvProfilerRowStat& row : snapshot.cpu) text += format_row(row, false);
  double cpu_total = 0.0;
  for (const WrvProfilerRowStat& row : snapshot.cpu) cpu_total += row.avg;
  text += std::format("  {:<24} {:>8.1f} {:>8.1f}\n", "CPU total", cpu_total, cpu_total);

  text += std::format("[counters]\n  draws_observed={:.1f} reissue_direct={:.1f} reissue_indirect={:.1f} "
                      "reissue_triangles={:.0f}\n  wave_active={:.2f} origin_steps={:.2f} lamps_uploaded={:.1f} "
                      "octants_occupied={:.2f} mips_refreshed={:.2f}\n",
                      snapshot.counters.draws_observed, snapshot.counters.reissue_direct,
                      snapshot.counters.reissue_indirect, snapshot.counters.reissue_triangles,
                      snapshot.counters.wave_active, snapshot.counters.origin_steps, snapshot.counters.lamps_uploaded,
                      snapshot.counters.octants_occupied, snapshot.counters.mips_refreshed);
  text += "  relight_slices=";
  for (uint32_t cascade = 0u; cascade < snapshot.cascade_count && cascade < kMaxWrvCascades; ++cascade) {
    text += std::format("{}{:.1f}", cascade == 0u ? "" : "/", snapshot.counters.relight_slices_per_cascade[cascade]);
  }
  text += "\n";

  text += "[memory_mb]\n";
  for (uint32_t row = 0u; row < kWrvProfilerMemoryRows; ++row) {
    text += std::format("  {:<24} {:>9.2f}\n", kWrvProfilerMemoryLabels[row], snapshot.memory_mb[row]);
  }

  text += std::format("[worst_frames_30s]\n  count={}\n", snapshot.worst_count);
  for (uint32_t index = 0u; index < snapshot.worst_count && index < snapshot.worst.size(); ++index) {
    const WrvProfilerWorstFrame& frame = snapshot.worst[index];
    text += std::format("  frame={} age_s={:.1f} interval_ms={:.3f} wrv_gpu_ms={:.3f} cpu_ms={:.3f} reissue={}/{}/{} "
                        "wave={} origin_stepped={}\n",
                        frame.frame, frame.age_seconds, frame.interval_ms, frame.wrv_gpu_ms, frame.cpu_ms,
                        frame.reissue_direct, frame.reissue_indirect, frame.reissue_triangles,
                        frame.wave_active ? 1u : 0u, frame.origin_stepped ? 1u : 0u);
    for (const WrvProfilerWorstRow& top : frame.top) {
      if (top.name == nullptr || top.ms <= 0.0) break;
      text += std::format("    top {:<24} {:.3f}\n", top.name, top.ms);
    }
  }

  text += std::format("[settings]\n  gi={} ao={} sky={} debug_view={} tier={}\n", g_gi_enabled >= 0.5f ? "on" : "off",
                      g_ao_mode >= 0.5f ? "on" : "off", g_sky_light >= 0.5f ? "on" : "off",
                      static_cast<uint32_t>(RequestedDebugView()), tier_name(snapshot.tier));
  if (snapshot.tier == static_cast<uint32_t>(WrvTier::Custom)) {
    std::string custom;
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      custom += std::format("{}{:.2f}/{:.0f}/{:.0f}", cascade == 0u ? "" : " ", g_custom_applied.voxel_size[cascade],
                            g_custom_applied.relight_rate[cascade], g_custom_applied.mip_refresh[cascade]);
    }
    text += std::format("  custom_voxel/relight/mip={}\n", custom);
  }
  return text;
}

}  // namespace profiler
}  // namespace falcom_wrv
