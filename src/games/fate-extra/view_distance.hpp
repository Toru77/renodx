#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./named_variable.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::view_distance {

using RefreshFn = void(__fastcall*)();

inline constexpr std::array<int, 10> LOOKUP_PATTERN = {
    0x48, 0x8D, 0x15, -1, -1, -1, -1, 0x41, 0xB0, 0x01,
};

struct State {
  reshade::api::device* device = nullptr;
  named_variable::Result variable = {};
  RefreshFn refresh = nullptr;
  bool installed = false;
  bool refresh_owed = false;
};
inline State state;

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;

    constexpr std::array<named_variable::Request, 1> requests = {{
        {.name = "r.ViewDistanceScale", .kind = named_variable::Kind::FLOAT},
    }};
    std::array<named_variable::Result, 1> results = {};
    named_variable::Scan(requests, results);
    state.variable = results[0];
    if (state.variable.reason != nullptr) {
      renodx::utils::log::w(
          "fate-extra view_distance: ", requests[0].name, ": ", state.variable.reason,
          "; View Distance unavailable.");
      return;
    }

    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra view_distance: main module .text section: unavailable; "
          "View Distance unavailable.");
      return;
    }
    const HMODULE module = GetModuleHandleW(nullptr);
    const uint8_t* const image_end = named_variable::internal::GetMainModuleEnd();
    if (module == nullptr || image_end == nullptr) {
      renodx::utils::log::w(
          "fate-extra view_distance: main module: unavailable; View Distance unavailable.");
      return;
    }
    const auto module_begin = reinterpret_cast<uintptr_t>(module);
    const auto module_end = reinterpret_cast<uintptr_t>(image_end);
    const uintptr_t text_begin = reinterpret_cast<uintptr_t>(text.begin);
    const uintptr_t text_end = text_begin + text.size;

    const std::array<const char*, 3> lookup_names = {
        "r.ViewDistanceScale",
        "r.ViewDistanceScale.SecondaryScale",
        "r.ViewDistanceScale.ApplySecondaryScale",
    };
    std::array<const uint8_t*, 3> functions = {};
    std::array<uint32_t, 3> counts = {};
    const char* failure_what = nullptr;
    const char* failure_reason = nullptr;
    pattern_scan::FindUniquePattern(
        text.begin, text.size, LOOKUP_PATTERN, [&](const uint8_t* const match) {
          const uint8_t* const name = pattern_scan::ResolveRelative(match + 3);
          if (name == nullptr) return false;
          for (std::size_t index = 0u; index < lookup_names.size(); ++index) {
            if (!named_variable::MatchesName(name, lookup_names[index], image_end)) continue;
            ++counts[index];
            if (counts[index] != 1u) continue;

            DWORD64 image_base = 0;
            PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(
                static_cast<DWORD64>(reinterpret_cast<uintptr_t>(match)), &image_base, nullptr);
            const uintptr_t runtime_base = static_cast<uintptr_t>(image_base);
            const char* reason = nullptr;
            if (entry == nullptr) {
              reason = "function start not found";
            } else if (runtime_base != module_begin) {
              reason = "function image is not the main module";
            }
            RUNTIME_FUNCTION function = {};
            if (reason == nullptr) std::memcpy(&function, entry, sizeof(function));
            const uint8_t* function_start = nullptr;
            for (std::size_t depth = 0u;
                 reason == nullptr && depth < UNWIND_CHAIN_LIMIT; ++depth) {
              if ((function.UnwindData & RUNTIME_FUNCTION_INDIRECT) != 0u) {
                const uintptr_t entry_rva =
                    function.UnwindData & ~static_cast<DWORD>(RUNTIME_FUNCTION_INDIRECT);
                if (entry_rva > module_end - module_begin
                    || module_end - module_begin - entry_rva < sizeof(RUNTIME_FUNCTION)) {
                  reason = "indirect function entry is outside the main module";
                  break;
                }
                std::memcpy(
                    &function,
                    reinterpret_cast<const uint8_t*>(runtime_base + entry_rva),
                    sizeof(function));
                continue;
              }
              const uintptr_t unwind_rva = function.UnwindData;
              if (unwind_rva > module_end - module_begin
                  || module_end - module_begin - unwind_rva < 4u) {
                reason = "unwind info is outside the main module";
                break;
              }
              const auto* const unwind_info =
                  reinterpret_cast<const uint8_t*>(runtime_base + unwind_rva);
              if (((unwind_info[0] >> 3) & UNW_FLAG_CHAININFO) == 0u) {
                const uintptr_t start = runtime_base + function.BeginAddress;
                if (start < text_begin || start >= text_end) {
                  reason = "function start is outside the main module .text section";
                  break;
                }
                function_start = reinterpret_cast<const uint8_t*>(start);
                break;
              }
              const std::size_t code_count = unwind_info[2];
              const std::size_t chain_offset =
                  4u + ((code_count + 1u) & ~static_cast<std::size_t>(1u)) * 2u;
              if (module_end - (runtime_base + unwind_rva)
                  < chain_offset + sizeof(RUNTIME_FUNCTION)) {
                reason = "chained unwind info is outside the main module";
                break;
              }
              std::memcpy(&function, unwind_info + chain_offset, sizeof(function));
            }
            if (reason == nullptr && function_start == nullptr) {
              reason = "unwind chain is too deep";
            }
            if (function_start == nullptr) {
              if (failure_what == nullptr) {
                failure_what = lookup_names[index];
                failure_reason = reason;
              }
              continue;
            }
            functions[index] = function_start;
          }
          return false;
        });

    if (failure_what != nullptr) {
      renodx::utils::log::w(
          "fate-extra view_distance: ", failure_what, ": ", failure_reason,
          "; View Distance unavailable.");
      return;
    }
    for (std::size_t index = 0u; index < lookup_names.size(); ++index) {
      if (counts[index] == 1u) continue;
      renodx::utils::log::w(
          "fate-extra view_distance: ", lookup_names[index],
          ": lookup not found or not unique; View Distance unavailable.");
      return;
    }
    if (functions[0] != functions[1] || functions[0] != functions[2]) {
      renodx::utils::log::w(
          "fate-extra view_distance: view distance function: "
          "lookups resolve to different functions; View Distance unavailable.");
      return;
    }
    state.refresh = reinterpret_cast<RefreshFn>(const_cast<uint8_t*>(functions[0]));
  }

  if (state.variable.reason != nullptr || state.refresh == nullptr) return;
  state.device = device;
  state.installed = true;
}

inline void OnGameTick() {
  if (!state.installed) return;
  const int option = std::clamp(
      static_cast<int>(options::view_distance), 0, static_cast<int>(options::ViewDistance::X3));
  const bool game = option == static_cast<int>(options::ViewDistance::GAME);
  const float multiplier =
      (option == static_cast<int>(options::ViewDistance::X2) ? 2.f : 3.f);
  bool changed = false;
  for (uint8_t slot = 0u; slot < state.variable.count; ++slot) {
    named_variable::Value& value = state.variable.values[slot];
    if (game) {
      if (named_variable::Restore(value)) changed = true;
      continue;
    }
    const uint32_t current =
        std::atomic_ref<uint32_t>(*value.address).load(std::memory_order_relaxed);
    const uint32_t base = (value.applied && current == value.written) ? value.original : current;
    const uint32_t wanted =
        std::bit_cast<uint32_t>(std::bit_cast<float>(base) * multiplier);
    if (named_variable::Apply(value, wanted, nullptr)) changed = true;
  }
  if (!changed && !state.refresh_owed) return;
  state.refresh_owed = false;
  state.refresh();
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  for (uint8_t slot = 0u; slot < state.variable.count; ++slot) {
    if (named_variable::Restore(state.variable.values[slot])) state.refresh_owed = true;
  }
  // The name scan runs once per process, so keep the variables for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::view_distance
