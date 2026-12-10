#pragma once

// Frame generation diagnostics behind the panel's "Debug Log" toggle: an in-memory event ring and per-frame timings,
// read only by the panel's Copy Report. Nothing here is written to ReShade.log. While the toggle is off the per-frame
// path only tests g_debug_log: no clock reads, no locks, no formatting.

#include <Windows.h>

#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <shared_mutex>

namespace senkiseki3::fg {

// "Debug Log" in the panel. 0 = off, 1 = record.
inline float g_debug_log = 0.f;

inline constexpr uint32_t REPORT_FRAME_COUNT = 120u;
inline constexpr uint32_t REPORT_EVENT_COUNT = 64u;
inline constexpr size_t REPORT_EVENT_LENGTH = 192u;

inline bool DebugLogOn() {
  return g_debug_log > 0.5f;
}

inline uint64_t CounterFrequency() {
  static const uint64_t frequency = [] {
    LARGE_INTEGER value = {};
    QueryPerformanceFrequency(&value);
    return static_cast<uint64_t>(value.QuadPart);
  }();
  return frequency;
}

inline uint64_t CounterNow() {
  LARGE_INTEGER value = {};
  QueryPerformanceCounter(&value);
  return static_cast<uint64_t>(value.QuadPart);
}

inline double TicksToMs(uint64_t ticks) {
  return static_cast<double>(ticks) * 1000.0 / static_cast<double>(CounterFrequency());
}

// One frame of the per-frame path, in counter ticks.
struct FrameTiming {
  uint64_t present_interval = 0u;
  uint64_t reshade_present = 0u;
  uint64_t slot_wait = 0u;
  uint64_t copy_signal = 0u;
  uint64_t back_buffer_wait = 0u;
  uint64_t present_call = 0u;
};

struct ReportEvent {
  uint64_t elapsed = 0u;  // since recording started
  char text[REPORT_EVENT_LENGTH] = {};
};

struct ReportData {
  std::shared_mutex mutex;
  uint64_t start_tick = 0u;
  uint64_t last_frame_tick = 0u;
  bool has_frame = false;
  FrameTiming frames[REPORT_FRAME_COUNT] = {};
  uint32_t frame_next = 0u;
  uint32_t frame_filled = 0u;
  ReportEvent events[REPORT_EVENT_COUNT] = {};
  uint32_t event_next = 0u;
  uint32_t event_filled = 0u;
  // Lifetime counters. The native Present hooks and the window thread run without g_state.mutex and only touch these.
  std::atomic<uint64_t> presenter_frames{0u};
  std::atomic<uint64_t> native_skipped{0u};
  std::atomic<uint64_t> native_passed{0u};
  std::atomic<uint64_t> slot_timeouts{0u};
  std::atomic<uint64_t> swapchain_builds{0u};
};

inline ReportData g_report;
// Mirrors the toggle outside the report lock so the off path costs one flag test.
inline std::atomic<bool> g_report_recording{false};

// Called once per frame on the present thread. Returns true while recording; an off/on transition drops the previous
// recording so every recording starts empty.
inline bool DebugReportTick() {
  const bool on = DebugLogOn();
  if (g_report_recording.load(std::memory_order_relaxed) == on) {
    return on;
  }
  {
    const std::unique_lock lock(g_report.mutex);
    g_report.start_tick = on ? CounterNow() : 0u;
    g_report.last_frame_tick = 0u;
    g_report.has_frame = false;
    std::memset(g_report.frames, 0, sizeof(g_report.frames));
    g_report.frame_next = 0u;
    g_report.frame_filled = 0u;
    std::memset(g_report.events, 0, sizeof(g_report.events));
    g_report.event_next = 0u;
    g_report.event_filled = 0u;
    g_report.presenter_frames.store(0u, std::memory_order_relaxed);
    g_report.native_skipped.store(0u, std::memory_order_relaxed);
    g_report.native_passed.store(0u, std::memory_order_relaxed);
    g_report.slot_timeouts.store(0u, std::memory_order_relaxed);
    g_report.swapchain_builds.store(0u, std::memory_order_relaxed);
  }
  g_report_recording.store(on, std::memory_order_relaxed);
  return on;
}

// Formats one event line into the ring. Off: one flag test, nothing else.
inline void RecordEvent(const char* format, ...) {
  if (!DebugLogOn()) {
    return;
  }
  char text[REPORT_EVENT_LENGTH] = {};
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  const uint64_t now = CounterNow();
  const std::unique_lock lock(g_report.mutex);
  ReportEvent& event = g_report.events[g_report.event_next];
  event.elapsed = (g_report.start_tick != 0u && now > g_report.start_tick) ? (now - g_report.start_tick) : 0u;
  std::memcpy(event.text, text, sizeof(event.text));
  g_report.event_next = (g_report.event_next + 1u) % REPORT_EVENT_COUNT;
  if (g_report.event_filled < REPORT_EVENT_COUNT) {
    g_report.event_filled += 1u;
  }
}

// Accumulates one frame's measurements and commits them when the per-frame function returns, on every exit path.
struct FrameReport {
  bool enabled = false;
  uint64_t start_tick = 0u;
  FrameTiming timing = {};
  ~FrameReport() {
    if (!enabled) {
      return;
    }
    const uint64_t now = CounterNow();
    const std::unique_lock lock(g_report.mutex);
    FrameTiming& slot = g_report.frames[g_report.frame_next];
    slot = timing;
    slot.reshade_present = now - start_tick;
    slot.present_interval = g_report.has_frame ? (start_tick - g_report.last_frame_tick) : 0u;
    g_report.last_frame_tick = start_tick;
    g_report.has_frame = true;
    g_report.frame_next = (g_report.frame_next + 1u) % REPORT_FRAME_COUNT;
    if (g_report.frame_filled < REPORT_FRAME_COUNT) {
      g_report.frame_filled += 1u;
    }
  }
};

}  // namespace senkiseki3::fg
