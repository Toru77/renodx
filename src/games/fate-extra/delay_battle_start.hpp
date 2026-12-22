#pragma once

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <intrin.h>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::delay_battle_start {

using namespace std::string_view_literals;

using RunJobs = void(__fastcall*)(uint8_t* manager);
using FinishLoad = void(__fastcall*)(uint8_t* loader);
using AddJob = void(__fastcall*)(void* manager, void* loader, void* delegate);
using MakeDelegate = void*(__fastcall*)(void* out, void* object, const void* function);

struct State {
  RunJobs run_jobs = nullptr;
  FinishLoad finish_load = nullptr;
  AddJob add_job = nullptr;
  MakeDelegate make_delegate = nullptr;
  const uint8_t* finish_load_address = nullptr;
  const uint8_t* finish_load_return = nullptr;
  uint8_t* current_manager = nullptr;
  DWORD thread_id = 0u;
  const uint8_t* last_delayed_loader = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 41> FINISH_LOAD_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24,
    0x18, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x0F, 0xB6, 0x99, 0x4A, 0x02, 0x00, 0x00, 0x48,
    0x8D, 0xB1, 0x7C, 0x02, 0x00, 0x00, 0x48, 0x8B, 0xA9, 0x90, 0x02, 0x00, 0x00,
};

inline constexpr std::array<int, 38> RUN_JOBS_PATTERN = {
    0x48, 0x8B, 0xC4, 0x55, 0x48, 0x83, 0xEC, 0x70, 0x80, 0xB9, 0xC8, 0x00, 0x00,
    0x00, 0x00, 0x48, 0x8B, 0xE9, 0x0F, 0x85, -1, -1, -1, -1, 0x0F, 0x29, 0x78, 0xC8,
    0x0F, 0x57, 0xFF, 0x0F, 0x2F, 0xB9, 0xC0, 0x00, 0x00, 0x00,
};

inline constexpr std::array<int, 32> ADD_JOB_PATTERN = {
    0x48, 0x89, 0x74, 0x24, 0x20, 0x57, 0x41, 0x54, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x20,
    0x41, 0x8B, 0x40, 0x08, 0x49, 0x8B, 0xF8, 0x4C, 0x8B, 0xE2, 0x4C, 0x8B, 0xF9, 0x48,
    0x85, 0xD2, 0x75, 0x10,
};

inline constexpr std::array<int, 37> ADD_JOB_CALL_SITE_PATTERN = {
    0x4C, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x8B, 0xD7, 0x48, 0x8D, 0x4C, 0x24,
    0x20, 0x48, 0x8B, 0xD8, 0xE8, -1, -1, -1, -1, 0x4C, 0x8B, 0xC0, 0x48, 0x8B,
    0xD7, 0x48, 0x8B, 0xCB, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 22> FINISH_LOAD_CALL_SITE_PATTERN = {
    0xEB, 0x08, 0x49, 0x8B, 0xCE, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x4D, 0x90,
    0x4C, 0x8B, 0xAC, 0x24, 0xE8, 0x00, 0x00, 0x00,
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> RUN_JOBS_CHECKS = {{
    {.offset = 0x26, .bytes = "\xC6\x81\xC8\x00\x00\x00\x01"sv},  // job manager running flag is 1 while jobs run
    {.offset = 0x50, .bytes = "\x44\x8B\x85\xB8\x00\x00\x00"sv},  // job manager remaining job count
}};

inline constexpr std::array<pattern_scan::ByteCheck, 2> MAKE_DELEGATE_CHECKS = {{
    {.offset = 0x32, .bytes = "\x48\x89\x03"sv},  // TDelegate pointer
    {.offset = 0x38, .bytes = "\xC7\x43\x08\x03\x00\x00\x00"sv},  // TDelegate size, 3 * 16 bytes
}};

inline void __fastcall HookRunJobs(uint8_t* manager) {
  uint8_t* const previous_manager = state.current_manager;
  const DWORD previous_thread_id = state.thread_id;
  state.current_manager = manager;
  state.thread_id = GetCurrentThreadId();
  state.run_jobs(manager);
  state.current_manager = previous_manager;
  state.thread_id = previous_thread_id;
}

inline void __fastcall HookFinishLoad(uint8_t* loader) {
  const uint8_t* const return_address = reinterpret_cast<const uint8_t*>(_ReturnAddress());
  if (options::delay_battle_start != 0.f
      && return_address == state.finish_load_return
      && state.current_manager != nullptr
      && GetCurrentThreadId() == state.thread_id) {
    uint8_t running = 0u;
    int32_t remaining_jobs = 0;
    std::memcpy(&running, state.current_manager + 0xC8, sizeof(running));
    std::memcpy(&remaining_jobs, state.current_manager + 0xB8, sizeof(remaining_jobs));
    if (running == 1u && remaining_jobs == 0) {
      alignas(16) uint8_t delegate[16] = {};
      state.make_delegate(delegate, loader, state.finish_load_address);
      void* delegate_object = nullptr;
      std::memcpy(&delegate_object, delegate, sizeof(delegate_object));
      if (delegate_object != nullptr) {
        state.add_job(state.current_manager, loader, delegate);
        const float stopped_time = 0.f;
        std::memcpy(state.current_manager + 0xC0, &stopped_time, sizeof(stopped_time));
        state.last_delayed_loader = loader;
#ifdef FATE_EXTRA_TRACY
        if (TracyIsConnected) {
          TracyMessage("Battle start delayed", sizeof("Battle start delayed") - 1);
        }
#endif
        return;
      }
    }
  }

#ifdef FATE_EXTRA_TRACY
  bool was_delayed = false;
#endif
  if (loader == state.last_delayed_loader) {
    state.last_delayed_loader = nullptr;
#ifdef FATE_EXTRA_TRACY
    was_delayed = true;
#endif
  }

#ifdef FATE_EXTRA_TRACY
  {
    ZoneScopedN("Finish character load");
    if (TracyIsConnected) {
      const std::string text = std::format("delayed {}", was_delayed ? 1 : 0);
      ZoneText(text.data(), text.size());
    }
    state.finish_load(loader);
  }
#else
  state.finish_load(loader);
#endif
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra delay_battle_start: main module .text section is unavailable; Delay Battle Start unavailable.");
      return;
    }
    const uint8_t* const finish_load =
        pattern_scan::FindUniquePattern(text.begin, text.size, FINISH_LOAD_PATTERN);
    const uint8_t* const run_jobs =
        pattern_scan::FindUniquePattern(text.begin, text.size, RUN_JOBS_PATTERN);
    const uint8_t* const add_job =
        pattern_scan::FindUniquePattern(text.begin, text.size, ADD_JOB_PATTERN);
    const uint8_t* const add_job_call_site =
        pattern_scan::FindUniquePattern(text.begin, text.size, ADD_JOB_CALL_SITE_PATTERN);
    const uint8_t* const finish_load_call_site =
        pattern_scan::FindUniquePattern(text.begin, text.size, FINISH_LOAD_CALL_SITE_PATTERN);
    if (finish_load == nullptr
        || run_jobs == nullptr
        || add_job == nullptr
        || add_job_call_site == nullptr
        || finish_load_call_site == nullptr) {
      renodx::utils::log::w(
          "fate-extra delay_battle_start: one or more patterns were not found; Delay Battle Start unavailable.");
      return;
    }

    const uint8_t* const make_delegate =
        pattern_scan::ResolveCall(text, add_job_call_site + 0x12u);
    if (pattern_scan::ResolveCall(text, add_job_call_site + 0x20u) != add_job
        || make_delegate == nullptr
        || pattern_scan::ResolveCall(text, finish_load_call_site + 0x05u) != finish_load
        || !pattern_scan::MatchesAll(text, run_jobs, RUN_JOBS_CHECKS)
        || !pattern_scan::MatchesAll(text, make_delegate, MAKE_DELEGATE_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra delay_battle_start: call site or field checks do not match; Delay Battle Start unavailable.");
      return;
    }

    state.run_jobs = reinterpret_cast<RunJobs>(const_cast<uint8_t*>(run_jobs));
    state.finish_load = reinterpret_cast<FinishLoad>(const_cast<uint8_t*>(finish_load));
    state.add_job = reinterpret_cast<AddJob>(const_cast<uint8_t*>(add_job));
    state.make_delegate = reinterpret_cast<MakeDelegate>(const_cast<uint8_t*>(make_delegate));
    state.finish_load_address = finish_load;
    state.finish_load_return = finish_load_call_site + 0x0Au;
  }

  if (state.run_jobs == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.run_jobs, &HookRunJobs),
        renodx::utils::detour::Function(&state.finish_load, &HookFinishLoad),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.run_jobs = nullptr;
    state.finish_load = nullptr;
    state.add_job = nullptr;
    state.make_delegate = nullptr;
    state.finish_load_address = nullptr;
    state.finish_load_return = nullptr;
    state.current_manager = nullptr;
    state.thread_id = 0u;
    state.last_delayed_loader = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra delay_battle_start: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.run_jobs != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.run_jobs, &HookRunJobs),
          renodx::utils::detour::Function(&state.finish_load, &HookFinishLoad),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra delay_battle_start: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.current_manager = nullptr;
  state.thread_id = 0u;
  state.last_delayed_loader = nullptr;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::delay_battle_start
