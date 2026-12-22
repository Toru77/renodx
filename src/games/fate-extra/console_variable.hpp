#pragma once

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "./pattern_scan.hpp"

namespace fate_extra::console_variable {

enum class ScanStatus : uint8_t {
  OK,
  TEXT_UNAVAILABLE,
  MODULE_UNAVAILABLE,
  PATTERN_NOT_FOUND,
  TARGET_OUTSIDE_MODULE,
  NULL_POINTER,
  VALUE_OUT_OF_RANGE,
};

struct Variable {
  int32_t* values = nullptr;
  int32_t original_render_thread_value = 0;
};

template <std::size_t Size>
inline ScanStatus Scan(
    const std::array<int, Size>& pattern,
    std::size_t displacement_offset,
    int32_t maximum,
    Variable* variable) {
  const auto text = pattern_scan::GetMainModuleText();
  if (text.status != pattern_scan::MainModuleTextStatus::OK) return ScanStatus::TEXT_UNAVAILABLE;
  const uint8_t* const match = pattern_scan::FindUniquePattern(text.begin, text.size, pattern);
  if (match == nullptr) return ScanStatus::PATTERN_NOT_FOUND;
  if (GetModuleHandleW(nullptr) == nullptr) return ScanStatus::MODULE_UNAVAILABLE;
  const uint8_t* const target = pattern_scan::ResolveRelative(match + displacement_offset);
  if (target == nullptr) return ScanStatus::TARGET_OUTSIDE_MODULE;
  int32_t* values = nullptr;
  std::memcpy(&values, target, sizeof(values));
  if (values == nullptr) return ScanStatus::NULL_POINTER;
  const int32_t game_thread_value = std::atomic_ref<int32_t>(values[0]).load(std::memory_order_relaxed);
  const int32_t render_thread_value = std::atomic_ref<int32_t>(values[1]).load(std::memory_order_relaxed);
  if ((game_thread_value < 0 || game_thread_value > maximum)
      || (render_thread_value < 0 || render_thread_value > maximum)) {
    return ScanStatus::VALUE_OUT_OF_RANGE;
  }
  variable->values = values;
  variable->original_render_thread_value = render_thread_value;
  return ScanStatus::OK;
}

inline int32_t GetRenderThreadValue(const Variable& variable) {
  if (variable.values == nullptr) return variable.original_render_thread_value;
  return std::atomic_ref<int32_t>(variable.values[1]).load(std::memory_order_relaxed);
}

inline bool AttachRenderThreadVariable(int32_t* values, int32_t maximum, Variable* variable) {
  if (values == nullptr) return false;
  const int32_t render_thread_value =
      std::atomic_ref<int32_t>(values[1]).load(std::memory_order_relaxed);
  if (render_thread_value < 0 || render_thread_value > maximum) return false;
  variable->values = values;
  variable->original_render_thread_value = render_thread_value;
  return true;
}

inline void SetRenderThreadValue(const Variable& variable, int32_t wanted) {
  if (variable.values == nullptr) return;
  std::atomic_ref<int32_t> value(variable.values[1]);
  if (value.load(std::memory_order_relaxed) != wanted) {
    value.store(wanted, std::memory_order_relaxed);
  }
}

inline void RestoreRenderThreadValue(const Variable& variable) {
  SetRenderThreadValue(variable, variable.original_render_thread_value);
}

}  // namespace fate_extra::console_variable
