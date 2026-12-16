#pragma once

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <shared_mutex>
#include <string>
#include <string_view>

#include <include/reshade.hpp>

namespace falcom_opt {

inline constexpr uint64_t COPY_FEEDBACK_MS = 2000u;

inline float g_debug_log_enabled = 0.f;
inline std::atomic<bool> g_diag_enabled{false};
inline std::atomic<uint64_t> g_copy_feedback_tick{0u};
inline std::atomic<uint32_t> g_copy_feedback_chars{0u};

struct OptDiagSnapshot {
  mutable std::shared_mutex mutex;
  uint64_t frames_observed = 0u;
  std::string status = "idle";
  std::string extra_sections;
};

inline OptDiagSnapshot g_opt_snapshot;

inline void SyncDebugLog() {
  g_diag_enabled.store(g_debug_log_enabled >= 0.5f, std::memory_order_relaxed);
}

inline bool CopyReportToClipboard(std::string_view game_tag) {
  if (!g_diag_enabled.load(std::memory_order_relaxed) || g_debug_log_enabled < 0.5f) return false;
  uint64_t frames_observed = 0u;
  std::string status;
  std::string extra_sections;
  {
    const std::shared_lock lock(g_opt_snapshot.mutex);
    frames_observed = g_opt_snapshot.frames_observed;
    status = g_opt_snapshot.status;
    extra_sections = g_opt_snapshot.extra_sections;
  }
  std::string report = std::format(
      "=== Falcom Engine+ Optimizations Report ===\n"
      "game: {}\n"
      "debug_log: on\n"
      "frames_observed: {}\n"
      "status: {}\n",
      game_tag, frames_observed, status);
  if (!extra_sections.empty()) {
    report += extra_sections;
    if (report.back() != '\n') {
      report += '\n';
    }
  }
  bool copied = false;
  if (OpenClipboard(nullptr) != FALSE) {
    EmptyClipboard();
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, report.size() + 1u);
    if (memory != nullptr) {
      auto* data = static_cast<char*>(GlobalLock(memory));
      if (data != nullptr) {
        std::memcpy(data, report.c_str(), report.size() + 1u);
        GlobalUnlock(memory);
        copied = SetClipboardData(CF_TEXT, memory) != nullptr;
      }
      if (!copied) {
        GlobalFree(memory);
      }
    }
    CloseClipboard();
  }
  if (!copied) return false;
  g_copy_feedback_chars.store(static_cast<uint32_t>(report.size()), std::memory_order_relaxed);
  g_copy_feedback_tick.store(GetTickCount64(), std::memory_order_relaxed);
  return true;
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  const bool enabled = g_debug_log_enabled >= 0.5f;
  g_diag_enabled.store(enabled, std::memory_order_relaxed);
  if (!enabled) return;
  const std::unique_lock lock(g_opt_snapshot.mutex);
  g_opt_snapshot.frames_observed += 1u;
  g_opt_snapshot.status = "ok";
}

}  // namespace falcom_opt
