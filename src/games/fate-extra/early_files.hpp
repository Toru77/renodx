#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <psapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <exception>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./video_memory.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::early_files {

using namespace std::string_view_literals;

struct GameString {
  const wchar_t* data = nullptr;
  int32_t count = 0;
  int32_t capacity = 0;
};

struct GameArray {
  void* data = nullptr;
  int32_t count = 0;
  int32_t capacity = 0;
};

struct GameDelegate {
  std::array<uint8_t, 16> bytes = {};
};

using LoadPackageFn = void*(__fastcall*)(
    void* outer, const wchar_t* name, uint32_t flags, void* arg4, void* archive, void* context);
using RequestLoadFn = int32_t(__fastcall*)(
    const GameString* name, const void* guid, const wchar_t* package_to_load, GameDelegate* done,
    uint32_t package_flags, int32_t pie_instance, int32_t priority, const void* context);
using ReadFileFn = bool(__fastcall*)(GameArray* out, const wchar_t* path, uint32_t flags);

struct State {
  LoadPackageFn load_package = nullptr;
  RequestLoadFn request_load = nullptr;
  ReadFileFn read_file = nullptr;
  const uint8_t* loader_pointer_address = nullptr;
  const uint8_t* loader_vtable = nullptr;
  const uint8_t* registry_pointer_address = nullptr;
  reshade::api::device* device = nullptr;
  ID3D12Device* native_device = nullptr;
  Microsoft::WRL::ComPtr<IDXGIAdapter3> video_memory_adapter;
  bool installed = false;
  bool scanned = false;
  bool list_loaded = false;
  bool package_loading_off = false;

  std::mutex mutex;
  std::wstring list_file_path;
  bool list_write_warned = false;
  std::vector<std::string> pending_list_lines;

  std::vector<std::wstring> learned_packages;
  std::unordered_set<std::wstring> learned_package_set;
  std::size_t learned_cursor = 0;

  std::vector<std::wstring> folder_packages;
  std::unordered_set<std::wstring> folder_package_set;
  bool folder_fetched = false;
  std::size_t folder_cursor = 0;

  bool package_in_flight = false;
  std::wstring in_flight_package;
  uint64_t in_flight_name = 0u;
  int32_t in_flight_ticks = 0;
  int32_t in_flight_missing_idle_ticks = 0;

  std::unordered_set<std::wstring> known_fonts_set;
  std::vector<std::wstring> known_fonts;
  std::unordered_set<std::wstring> read_fonts;
  std::unordered_set<std::wstring> preloaded_fonts;
  std::unordered_map<std::wstring, GameArray> held_fonts;
  uint64_t held_font_bytes = 0u;

  std::vector<void*> kept_assets;
#ifdef FATE_EXTRA_TRACY
  std::atomic<std::size_t> kept_asset_count{0};
#endif
  bool active = false;
#ifdef FATE_EXTRA_TRACY
  bool logged_complete = false;
#endif
  std::chrono::steady_clock::time_point first_tick_time{};
#ifdef FATE_EXTRA_TRACY
  std::chrono::steady_clock::time_point work_start_time{};
#endif
  bool work_started = false;

#ifdef FATE_EXTRA_TRACY
  uint64_t loaded_count = 0u;
  uint64_t already_present_count = 0u;
  uint64_t skipped_count = 0u;
#endif

  bool in_flight_memory_valid = false;
  uint64_t in_flight_memory_before = 0u;
  uint64_t early_load_bytes = 0u;
  bool memory_limit_stopped = false;
  bool low_memory_warned = false;

  bool video_memory_warned = false;
  bool video_memory_paused = false;
  bool video_memory_pause_warned = false;
  bool video_memory_released = false;
  int32_t low_free_check_count = 0;
  std::chrono::steady_clock::time_point video_memory_retry_time{};
  std::chrono::steady_clock::time_point last_release_check{};
#ifdef FATE_EXTRA_TRACY
  bool video_memory_start_valid = false;
  uint64_t video_memory_start_usage = 0u;
  bool video_memory_end_valid = false;
  uint64_t video_memory_end_usage = 0u;
  bool video_memory_budget_valid = false;
  uint64_t video_memory_budget = 0u;
#endif
};
inline State state;

inline constexpr double LOAD_PACKAGE_SLOW_MS = 0.3;
inline constexpr double SLOW_TICK_MS = 18.0;
inline constexpr double START_DELAY_SECONDS = 5.0;
inline constexpr int32_t PACKAGE_GIVE_UP_TICKS = 600;
// LoadPackage only raises the queued counter; slot 0x60's count rises later when the loader thread takes the
// request, so a 0 count right after a request can belong to a package that exists.
inline constexpr int32_t PACKAGE_MISSING_GIVE_UP_TICKS = 30;
inline constexpr std::size_t MAX_LEARNED_PACKAGES = 500u;
inline constexpr std::size_t MAX_FOLDER_PACKAGES = 1500u;
inline constexpr int32_t MAX_ALREADY_PRESENT_PER_TICK = 8;
inline constexpr uint64_t MAX_HELD_FONT_BYTES = 64ull * 1024ull * 1024ull;
inline constexpr uint64_t MAX_EARLY_LOAD_BYTES = 1024ull * 1024ull * 1024ull;
inline constexpr uint64_t MAX_EARLY_LOAD_SAMPLE_BYTES = 32ull * 1024ull * 1024ull;
inline constexpr uint64_t MIN_AVAILABLE_PHYSICAL_BYTES = 4ull * 1024ull * 1024ull * 1024ull;
inline constexpr uint64_t RELEASE_FREE_BYTES = 768ull * 1024ull * 1024ull;
inline constexpr int32_t RELEASE_LOW_FREE_CHECKS = 3;

inline constexpr std::array<int, 24> LOAD_PACKAGE_PATTERN = {
    0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x48, 0x8D, 0xAC,
    0x24, 0x88, 0xFC, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0x78, 0x04, 0x00, 0x00,
};

inline constexpr std::array<int, 34> REQUEST_LOAD_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x41,
    0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x80, 0x3D, -1, -1, -1, -1, 0x00, 0x49, 0x8B, 0xD9,
};

inline constexpr std::array<int, 23> REGISTRY_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B,
    0x3D, -1, -1, -1, -1, 0x33, 0xC0, 0x48, 0x89, 0x41, 0x08,
};

inline constexpr std::array<int, 82> READ_FILE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x41,
    0x8B, 0xD8, 0x48, 0x8B, 0xFA, 0x48, 0x8B, 0xF1, 0xE8, -1, -1, -1, -1, 0x44, 0x8B, 0xC3,
    0x48, 0x8B, 0xD7, 0x48, 0x8B, 0xC8, 0x4C, 0x8B, 0x08, 0x41, 0xFF, 0x51, 0x18, 0x48, 0x8B, 0xF8,
    0x48, 0x85, 0xC0, 0x75, 0x10, 0x48, 0x8B, 0x5C, 0x24, 0x30, 0x48, 0x8B, 0x74, 0x24, 0x38, 0x48,
    0x83, 0xC4, 0x20, 0x5F, 0xC3, 0x48, 0x8B, 0x00, 0x48, 0x8B, 0xCF, 0xFF, 0x50, 0x30, 0x44, 0x8B,
    0x46, 0x0C,
};

inline constexpr std::array<int, 32> PACKAGE_MAP_FLAG_PATTERN = {
    0x48, 0x8B, 0x41, 0x30, 0x4C, 0x39, 0xA0, 0xB8, 0x00, 0x00, 0x00, 0x75, 0x07, 0x48, 0x89, 0x88, 0xB8,
    0x00, 0x00, 0x00, 0xE8, -1, -1, -1, -1, 0x81, 0x48, 0x50, 0x00, 0x00, 0x02, 0x00,
};

inline constexpr std::array<int, 29> OBJECT_LOAD_FLAGS_PATTERN = {
    0x44, 0x0F, 0xB6, 0xCA, 0x4C, 0x8B, 0xC1, 0x48, 0x85, 0xC9, 0x75, 0x03, 0x32, 0xC0, 0xC3, 0xF7, 0x41,
    0x08, 0x00, 0x34, 0x00, 0x00, 0x75, -1, 0x8B, 0x41, 0x0C, 0x3B, 0x05,
};

inline constexpr std::array<int, 52> LOADER_CONSTRUCTOR_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x41, 0x56,
    0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89,
    0x84, 0x24, 0x80, 0x00, 0x00, 0x00, 0x33, 0xF6, 0x4C, 0x89, 0x41, 0x10, 0x48, 0x89, 0x71, 0x18,
};

inline constexpr std::array<int, 44> LOAD_PERCENT_CALL_SITE_PATTERN = {
    0x41, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x4D, 0x80, 0xE8, -1, -1, -1, -1, 0x48, 0x8D, 0x4D, 0x80,
    0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x4D, 0xB8, 0x0F, 0x28, 0xF0, 0x48, 0x85, 0xC9, 0x74, 0x05, 0xE8, -1,
    -1, -1, -1, 0x0F, 0x2F, 0xF7,
};

inline constexpr std::array<int, 31> GET_ASSETS_BY_PATH_CALL_PATTERN = {
    0xFF, 0x53, 0x20, 0x48, 0x8B, 0x4D, 0xE7, 0x48, 0x63, 0x75, 0xEF, 0x4C, 0x8D, 0x34, 0x76, 0x49, 0xC1,
    0xE6, 0x05, 0x4C, 0x03, 0xF1, 0x49, 0x3B, 0xCE, 0x74, -1, 0x48, 0x8D, 0x59, 0x08,
};

inline constexpr std::array<int, 34> ASSET_DATA_CONSTRUCTOR_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x20, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x40, 0x33, 0xC0, 0x48, 0xC7,
    0x41, 0x54, 0x02, 0x00, 0x00, 0x00, 0x48, 0x89, 0x01, 0x41, 0x0F, 0xB6, 0xF0, 0x48, 0x89, 0x41, 0x08,
};

// RequestLoad: loader global load, delegate size, LoadPackage vtable slot.
inline constexpr std::array<pattern_scan::ByteCheck, 3> REQUEST_LOAD_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x66u, .bytes = "\x48\x8B\x35"sv},
    pattern_scan::ByteCheck{.offset = 0x84u, .bytes = "\x44\x39\x7B\x08"sv},
    pattern_scan::ByteCheck{.offset = 0xE4u, .bytes = "\x41\xFF\x52\x20"sv},
};

// Loader constructor: lea of the loader interface vtable, stored at object+8.
inline constexpr std::array<pattern_scan::ByteCheck, 2> LOADER_CONSTRUCTOR_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x41u, .bytes = "\x48\x8D\x05"sv},
    pattern_scan::ByteCheck{.offset = 0x4Cu, .bytes = "\x48\x89\x41\x08"sv},
};

// GetAsyncLoadPercentage thunk: loader global, then vtable slot 0x68.
inline constexpr std::array<pattern_scan::ByteCheck, 2> LOADER_PERCENT_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x00u, .bytes = "\x48\x8B\xD1\x48\x8B\x0D"sv},
    pattern_scan::ByteCheck{.offset = 0x0Au, .bytes = "\x48\x8B\x01\x48\xFF\x60\x68"sv},
};

// GetNumAsyncPackages: atomic read of the loading package count at +0x2B4.
inline constexpr std::array<pattern_scan::ByteCheck, 1> GET_NUM_ASYNC_PACKAGES_CHECKS = {
    pattern_scan::ByteCheck{
        .offset = 0x00u, .bytes = "\x33\xD2\x33\xC0\xF0\x0F\xB1\x91\xB4\x02\x00\x00\xC3"sv},
};

// FAssetData constructor: package name and class name FNames.
inline constexpr std::array<pattern_scan::ByteCheck, 2> ASSET_DATA_CONSTRUCTOR_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x9Fu, .bytes = "\x48\x8B\x48\x18\x48\x89\x4B\x08"sv},
    pattern_scan::ByteCheck{
        .offset = 0x123u, .bytes = "\x48\x8B\x47\x10\x48\x8B\x48\x18\x48\x89\x4B\x20"sv},
};

inline std::string WideToUtf8(const std::wstring& text) {
  if (text.empty()) return {};
  const int size = WideCharToMultiByte(
      CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  if (size <= 0) return {};
  std::string result(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(
      CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
  return result;
}

inline uint64_t ArrayBytes(const GameArray& array) {
  const int64_t count = array.count > 0 ? array.count : 0;
  const int64_t capacity = array.capacity > 0 ? array.capacity : 0;
  return static_cast<uint64_t>(count > capacity ? count : capacity);
}

inline bool IsFontPath(const wchar_t* path) {
  if (path == nullptr) return false;
  const std::size_t length = std::wcslen(path);
  const auto ends_with_ci = [path, length](const wchar_t* suffix) {
    const std::size_t suffix_length = std::wcslen(suffix);
    if (length < suffix_length) return false;
    const wchar_t* const start = path + length - suffix_length;
    for (std::size_t i = 0u; i < suffix_length; ++i) {
      if (std::towlower(start[i]) != std::towlower(suffix[i])) return false;
    }
    return true;
  };
  return ends_with_ci(L".ufont") || ends_with_ci(L".ttf") || ends_with_ci(L".otf");
}

inline void* FindAsset(const std::wstring& package) {
  const auto slash = package.find_last_of(L'/');
  if (slash == std::wstring::npos || slash + 1 >= package.size()) return nullptr;
  const std::wstring last = package.substr(slash + 1);
  void* asset = game_objects::Find(package + L"." + last + L"_C");
  if (asset == nullptr) {
    asset = game_objects::Find(package + L"." + last);
  }
  return asset;
}

inline bool IsMapPackage(const void* package_object) {
  if (package_object == nullptr) return false;
  uint32_t flags = 0u;
  std::memcpy(&flags, static_cast<const uint8_t*>(package_object) + 0x50, sizeof(flags));
  return (flags & 0x20000u) != 0u;
}

inline bool GetPrivateMemoryBytes(uint64_t* bytes) {
  PROCESS_MEMORY_COUNTERS_EX counters = {};
  if (!K32GetProcessMemoryInfo(
          GetCurrentProcess(),
          reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
          sizeof(counters))) {
    return false;
  }
  *bytes = static_cast<uint64_t>(counters.PrivateUsage);
  return true;
}

inline bool QueryLocalVideoMemory(DXGI_QUERY_VIDEO_MEMORY_INFO* info) {
  if (state.video_memory_adapter == nullptr) return false;
  if (!video_memory::QueryUsage(state.video_memory_adapter.Get(), info)) {
    if (!state.video_memory_warned) {
      state.video_memory_warned = true;
      renodx::utils::log::w(
          "fate-extra early_files: video memory information is unavailable; continuing without the video memory check.");
    }
    return false;
  }
  return true;
}

inline int32_t NextLowFreeCheckCount(
    bool query_ok, const DXGI_QUERY_VIDEO_MEMORY_INFO& info, int32_t count) {
  if (!query_ok || info.Budget == 0u) return 0;
  if (video_memory::FreeBytes(info) >= RELEASE_FREE_BYTES) return 0;
  return count + 1;
}

inline void ReleaseKeptAssets() {
  for (void* asset : state.kept_assets) {
    game_objects::Release(asset);
  }
  state.kept_assets.clear();
#ifdef FATE_EXTRA_TRACY
  state.kept_asset_count.store(0u, std::memory_order_relaxed);
#endif
}

inline void* __fastcall HookLoadPackage(
    void* outer, const wchar_t* name, uint32_t flags, void* arg4, void* archive, void* context) {
  thread_local int32_t depth = 0;
  const bool outermost = depth == 0;
  ++depth;
  const auto start = std::chrono::steady_clock::now();
  void* const result = state.load_package(outer, name, flags, arg4, archive, context);
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  --depth;
  if (!outermost || result == nullptr || name == nullptr || elapsed_ms < LOAD_PACKAGE_SLOW_MS) {
    return result;
  }
  if (!game_objects::IsGameThread()) return result;
  const std::wstring full_name(name);
  if (full_name.rfind(L"/Game/", 0) != 0) return result;
  uint32_t package_flags = 0u;
  std::memcpy(&package_flags, static_cast<const uint8_t*>(result) + 0x50, sizeof(package_flags));
  if ((package_flags & 0x20000u) != 0u) return result;
  std::wstring package = full_name;
  const auto dot = package.find(L'.');
  if (dot != std::wstring::npos) package.resize(dot);
  if (package.empty()) return result;
  if (state.learned_package_set.find(package) != state.learned_package_set.end()) return result;
  if (state.learned_packages.size() >= MAX_LEARNED_PACKAGES) return result;
  state.learned_package_set.insert(package);
  state.learned_packages.push_back(package);
  const std::string line = "file " + WideToUtf8(package);
  {
    const std::unique_lock lock(state.mutex);
    state.pending_list_lines.push_back(line);
  }
  return result;
}

inline bool __fastcall HookReadFile(GameArray* out, const wchar_t* path, uint32_t flags) {
  const bool font_path = IsFontPath(path);
  if (font_path && flags == 0u && out != nullptr) {
    const std::wstring key(path);
    {
      const std::unique_lock lock(state.mutex);
      const auto it = state.held_fonts.find(key);
      if (it != state.held_fonts.end() && it->second.data != nullptr && out->data == nullptr) {
        const uint64_t bytes = ArrayBytes(it->second);
        out->data = it->second.data;
        out->count = it->second.count;
        out->capacity = it->second.capacity;
        it->second = {};
        if (state.held_font_bytes >= bytes) {
          state.held_font_bytes -= bytes;
        } else {
          state.held_font_bytes = 0u;
        }
        state.read_fonts.insert(key);
        return true;
      }
    }
  }
  const bool result = state.read_file(out, path, flags);
  if (result && font_path && flags == 0u) {
    const std::wstring key(path);
    const std::string line = "font " + WideToUtf8(key);
    const std::unique_lock lock(state.mutex);
    state.read_fonts.insert(key);
    if (state.known_fonts_set.insert(key).second) {
      state.known_fonts.push_back(key);
      state.pending_list_lines.push_back(line);
    }
  }
  return result;
}

inline bool OnGameTick(double previous_tick_ms) {
  if (!state.installed) return false;

  {
    std::vector<std::string> lines;
    {
      const std::unique_lock lock(state.mutex);
      if (!state.pending_list_lines.empty()) {
        lines.swap(state.pending_list_lines);
      }
    }
    if (!lines.empty()) {
      bool write_ok = !state.list_file_path.empty();
      if (write_ok) {
        std::ofstream file(state.list_file_path, std::ios::binary | std::ios::app);
        if (file) {
          for (const auto& line : lines) {
            file << line << '\n';
          }
        }
        write_ok = static_cast<bool>(file);
      }
      if (!write_ok && !state.list_write_warned) {
        state.list_write_warned = true;
        renodx::utils::log::w("fate-extra early_files: failed to write the learned list file.");
      }
    }
  }

  if (options::load_files_early == 0.f) {
    if (state.active) {
      state.active = false;
      ReleaseKeptAssets();
      state.package_in_flight = false;
      state.in_flight_package.clear();
      state.in_flight_name = 0u;
      state.in_flight_ticks = 0;
      state.in_flight_missing_idle_ticks = 0;
      state.in_flight_memory_valid = false;
      state.learned_cursor = 0u;
      state.folder_packages.clear();
      state.folder_package_set.clear();
      state.folder_fetched = false;
      state.folder_cursor = 0u;
#ifdef FATE_EXTRA_TRACY
      state.logged_complete = false;
#endif
      state.work_started = false;
      state.first_tick_time = {};
#ifdef FATE_EXTRA_TRACY
      state.work_start_time = {};
      state.loaded_count = 0u;
      state.already_present_count = 0u;
      state.skipped_count = 0u;
#endif
      state.video_memory_adapter.Reset();
      state.video_memory_warned = false;
      state.video_memory_paused = false;
      state.video_memory_pause_warned = false;
      state.video_memory_released = false;
      state.low_free_check_count = 0;
      state.video_memory_retry_time = {};
      state.last_release_check = {};
#ifdef FATE_EXTRA_TRACY
      state.video_memory_start_valid = false;
      state.video_memory_start_usage = 0u;
      state.video_memory_end_valid = false;
      state.video_memory_end_usage = 0u;
      state.video_memory_budget_valid = false;
      state.video_memory_budget = 0u;
#endif
    }
    return false;
  }

  const auto now = std::chrono::steady_clock::now();
  if (!state.active) {
    state.active = true;
    state.first_tick_time = now;
  }
  if (!state.kept_assets.empty()
      && (state.last_release_check == std::chrono::steady_clock::time_point{}
          || now - state.last_release_check >= std::chrono::seconds(1))) {
    state.last_release_check = now;
    DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
    const bool query_ok = QueryLocalVideoMemory(&info);
    state.low_free_check_count =
        NextLowFreeCheckCount(query_ok, info, state.low_free_check_count);
    if (state.low_free_check_count >= RELEASE_LOW_FREE_CHECKS) {
#ifdef FATE_EXTRA_TRACY
      const std::size_t released_count = state.kept_assets.size();
#endif
      ReleaseKeptAssets();
      state.video_memory_released = true;
      state.low_free_check_count = 0;
      state.package_in_flight = false;
      state.in_flight_package.clear();
      state.in_flight_name = 0u;
      state.in_flight_ticks = 0;
      state.in_flight_missing_idle_ticks = 0;
      state.in_flight_memory_valid = false;
#ifdef FATE_EXTRA_TRACY
      renodx::utils::log::w(
          "fate-extra early_files: released ", released_count,
          " kept packages because video memory is low (",
          static_cast<double>(video_memory::FreeBytes(info)) / (1024.0 * 1024.0),
          " MB free of ", static_cast<double>(info.Budget) / (1024.0 * 1024.0),
          " MB); stopped requesting packages for this session.");
#endif
    }
  }
  if (previous_tick_ms > SLOW_TICK_MS) return false;
  if (!state.work_started) {
    const double delay = std::chrono::duration<double>(now - state.first_tick_time).count();
    if (delay < START_DELAY_SECONDS) return false;
    state.work_started = true;
#ifdef FATE_EXTRA_TRACY
    state.work_start_time = now;
#endif
    if (state.video_memory_adapter == nullptr && state.native_device != nullptr) {
      state.video_memory_adapter = video_memory::FindAdapter(state.native_device);
    }
    if (state.video_memory_adapter == nullptr) {
      if (!state.video_memory_warned) {
        state.video_memory_warned = true;
        renodx::utils::log::w(
            "fate-extra early_files: video memory adapter is unavailable; continuing without the video memory check.");
      }
    }
#ifdef FATE_EXTRA_TRACY
    else {
      DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
      if (QueryLocalVideoMemory(&info)) {
        state.video_memory_start_valid = true;
        state.video_memory_start_usage = info.CurrentUsage;
        state.video_memory_budget_valid = true;
        state.video_memory_budget = info.Budget;
      }
    }
#endif
  }

  bool did_work = false;

  if (!state.video_memory_released && !state.package_loading_off && state.loader_pointer_address != nullptr) {
    void* loader = nullptr;
    std::memcpy(&loader, state.loader_pointer_address, sizeof(loader));
    if (loader != nullptr) {
      void** vtable = nullptr;
      std::memcpy(&vtable, loader, sizeof(vtable));
      if (reinterpret_cast<const uint8_t*>(vtable) != state.loader_vtable) {
        state.package_loading_off = true;
        state.package_in_flight = false;
        state.in_flight_package.clear();
        state.in_flight_name = 0u;
        state.in_flight_ticks = 0;
        state.in_flight_missing_idle_ticks = 0;
        state.in_flight_memory_valid = false;
        renodx::utils::log::w(
            "fate-extra early_files: loader vtable does not match; early package loading unavailable.");
      }
    }
  }

  if (!state.video_memory_released && !state.package_loading_off && state.package_in_flight) {
    ++state.in_flight_ticks;
    bool finished = false;
    bool loader_idle = false;
    void* package_object = game_objects::Find(state.in_flight_package);
    if (package_object != nullptr && state.loader_pointer_address != nullptr) {
      state.in_flight_missing_idle_ticks = 0;
      void* loader = nullptr;
      std::memcpy(&loader, state.loader_pointer_address, sizeof(loader));
      if (loader != nullptr) {
        void** vtable = nullptr;
        std::memcpy(&vtable, loader, sizeof(vtable));
        if (vtable != nullptr) {
          const auto percent_fn = reinterpret_cast<float(__fastcall*)(void*, const uint64_t*)>(
              vtable[0x68 / sizeof(void*)]);
          if (percent_fn != nullptr) {
            const float percent = percent_fn(loader, &state.in_flight_name);
            if (percent < 0.f) {
              finished = true;
              const auto count_fn = reinterpret_cast<int32_t(__fastcall*)(void*)>(
                  vtable[0x60 / sizeof(void*)]);
              loader_idle = count_fn != nullptr && count_fn(loader) == 0;
            }
          }
        }
      }
    } else {
      bool missing_loader_idle = false;
      if (package_object == nullptr && state.loader_pointer_address != nullptr) {
        void* loader = nullptr;
        std::memcpy(&loader, state.loader_pointer_address, sizeof(loader));
        if (loader != nullptr) {
          void** vtable = nullptr;
          std::memcpy(&vtable, loader, sizeof(vtable));
          if (vtable != nullptr) {
            const auto count_fn = reinterpret_cast<int32_t(__fastcall*)(void*)>(
                vtable[0x60 / sizeof(void*)]);
            missing_loader_idle = count_fn != nullptr && count_fn(loader) == 0;
          }
        }
      }
      if (package_object == nullptr && missing_loader_idle) {
        ++state.in_flight_missing_idle_ticks;
      } else {
        state.in_flight_missing_idle_ticks = 0;
      }
    }
    if (finished) {
      if (state.in_flight_memory_valid && loader_idle) {
        uint64_t memory_after = 0u;
        if (GetPrivateMemoryBytes(&memory_after)
            && memory_after > state.in_flight_memory_before) {
          // The sample covers the whole process, so the game's own allocations in the
          // same moment must not use up the limit.
          state.early_load_bytes += std::min<uint64_t>(
              memory_after - state.in_flight_memory_before, MAX_EARLY_LOAD_SAMPLE_BYTES);
        }
      }
      state.in_flight_memory_valid = false;
      if (!state.memory_limit_stopped && state.early_load_bytes > MAX_EARLY_LOAD_BYTES) {
        state.memory_limit_stopped = true;
#ifdef FATE_EXTRA_TRACY
        renodx::utils::log::w(
            "fate-extra early_files: early loads passed ",
            static_cast<double>(state.early_load_bytes) / (1024.0 * 1024.0),
            " MB; stopped requesting packages.");
#endif
      }
      const std::wstring package = state.in_flight_package;
      state.package_in_flight = false;
      state.in_flight_package.clear();
      state.in_flight_name = 0u;
      state.in_flight_ticks = 0;
      state.in_flight_missing_idle_ticks = 0;
#ifdef FATE_EXTRA_TRACY
      ++state.loaded_count;
#endif
      did_work = true;
      const bool map_package = IsMapPackage(package_object);
      void* const asset = map_package ? nullptr : FindAsset(package);
      if (!map_package && asset != nullptr) {
        if (game_objects::Keep(asset)) {
          state.kept_assets.push_back(asset);
#ifdef FATE_EXTRA_TRACY
          state.kept_asset_count.store(state.kept_assets.size(), std::memory_order_relaxed);
#endif
        }
      } else {
#ifdef FATE_EXTRA_TRACY
        ++state.skipped_count;
#endif
      }
    } else if (state.in_flight_missing_idle_ticks >= PACKAGE_MISSING_GIVE_UP_TICKS) {
      const std::wstring package = state.in_flight_package;
      state.package_in_flight = false;
      state.in_flight_package.clear();
      state.in_flight_name = 0u;
      state.in_flight_ticks = 0;
      state.in_flight_missing_idle_ticks = 0;
      state.in_flight_memory_valid = false;
#ifdef FATE_EXTRA_TRACY
      ++state.skipped_count;
#endif
      const std::string saved_line = "file " + WideToUtf8(package);
      if (!state.list_file_path.empty()) {
        std::ifstream file(state.list_file_path, std::ios::binary);
        if (file) {
          std::vector<std::string> kept_lines;
          bool removed_line = false;
          std::string line;
          while (std::getline(file, line)) {
            std::string content = line;
            if (!content.empty() && content.back() == '\r') content.pop_back();
            if (content == saved_line) {
              removed_line = true;
              continue;
            }
            kept_lines.push_back(line);
          }
          if (removed_line) {
            std::ofstream output(state.list_file_path, std::ios::binary | std::ios::trunc);
            if (output) {
              for (const auto& kept : kept_lines) {
                output << kept << '\n';
              }
              output.flush();
            }
            if (!output && !state.list_write_warned) {
              state.list_write_warned = true;
              renodx::utils::log::w("fate-extra early_files: failed to write the learned list file.");
            }
          }
        }
      }
      if (state.learned_package_set.erase(package) > 0u) {
        const auto it = std::find(
            state.learned_packages.begin(), state.learned_packages.end(), package);
        if (it != state.learned_packages.end()) {
          const std::size_t index =
              static_cast<std::size_t>(it - state.learned_packages.begin());
          state.learned_packages.erase(it);
          if (index < state.learned_cursor) {
            --state.learned_cursor;
          }
        }
      }
      {
        const std::unique_lock lock(state.mutex);
        state.pending_list_lines.erase(
            std::remove(
                state.pending_list_lines.begin(), state.pending_list_lines.end(), saved_line),
            state.pending_list_lines.end());
      }
    } else if (state.in_flight_ticks >= PACKAGE_GIVE_UP_TICKS) {
      state.package_in_flight = false;
      state.in_flight_package.clear();
      state.in_flight_name = 0u;
      state.in_flight_ticks = 0;
      state.in_flight_missing_idle_ticks = 0;
      state.in_flight_memory_valid = false;
#ifdef FATE_EXTRA_TRACY
      ++state.skipped_count;
#endif
    }
  }

  if (!state.video_memory_released && !state.package_loading_off && !state.package_in_flight) {
    if (state.learned_cursor >= state.learned_packages.size() && !state.folder_fetched) {
      if (state.registry_pointer_address == nullptr) {
        state.folder_fetched = true;
      } else {
        void* registry = nullptr;
        std::memcpy(&registry, state.registry_pointer_address, sizeof(registry));
        if (registry != nullptr) {
          void** vtable = nullptr;
          std::memcpy(&vtable, registry, sizeof(vtable));
          if (vtable != nullptr) {
            const auto query_fn = reinterpret_cast<bool(__fastcall*)(
                void*, uint64_t, GameArray*, bool, bool)>(vtable[0x20 / sizeof(void*)]);
            if (query_fn != nullptr) {
              static constexpr std::array<const wchar_t*, 2> FOLDERS = {
                  L"/Game/Record/UI/UMG",
                  L"/Game/Record/Event/Blueprint/Task",
              };
              static constexpr std::array<const char*, 4> CLASSES = {
                  "WidgetBlueprintGeneratedClass",
                  "WidgetBlueprint",
                  "BlueprintGeneratedClass",
                  "Blueprint",
              };
              for (const wchar_t* folder : FOLDERS) {
                GameArray out = {};
                const uint64_t path_name = game_objects::MakeName(folder);
                query_fn(registry, path_name, &out, true, false);
                if (out.data != nullptr && out.count > 0) {
                  const auto* const elements = static_cast<const uint8_t*>(out.data);
                  for (int32_t i = 0; i < out.count; ++i) {
                    const uint8_t* const element =
                        elements + static_cast<std::size_t>(i) * 0x60;
                    const std::string class_name = game_objects::NameText(element + 0x20);
                    if (class_name.empty()) continue;
                    for (const char* wanted_class : CLASSES) {
                      if (class_name != wanted_class) continue;
                      if (state.folder_packages.size() < MAX_FOLDER_PACKAGES) {
                        const std::string package_text = game_objects::NameText(element + 0x08);
                        if (package_text.rfind("/Game/", 0) != 0) break;
                        std::wstring package = game_objects::ToWide(package_text);
                        if (package.empty()) break;
                        const auto dot = package.find(L'.');
                        if (dot != std::wstring::npos) package.resize(dot);
                        if (!package.empty()
                            && state.folder_package_set.insert(package).second) {
                          state.folder_packages.push_back(package);
                        }
                      }
                      break;
                    }
                  }
                }
                // The registry array is used once and deliberately not freed (one small leak).
              }
              const auto is_event_task = [](const std::wstring& package) {
                return package.rfind(L"/Game/Record/Event/Blueprint/Task/", 0) == 0;
              };
              const auto is_common_window = [](const std::wstring& package) {
                return package.rfind(L"/Game/Record/UI/UMG/Common/", 0) == 0;
              };
              std::vector<std::wstring> ordered_folders;
              ordered_folders.reserve(state.folder_packages.size());
              for (const auto& package : state.folder_packages) {
                if (is_event_task(package)) {
                  ordered_folders.push_back(package);
                }
              }
              for (const auto& package : state.folder_packages) {
                if (is_common_window(package)) {
                  ordered_folders.push_back(package);
                }
              }
              for (const auto& package : state.folder_packages) {
                if (!is_event_task(package) && !is_common_window(package)) {
                  ordered_folders.push_back(package);
                }
              }
              state.folder_packages = std::move(ordered_folders);
              state.folder_fetched = true;
              did_work = true;
            }
          }
        }
      }
    }

    int32_t already_present_this_tick = 0;
    while (!state.package_in_flight) {
      const std::wstring* package_ptr = nullptr;
      bool from_learned = false;
      if (state.learned_cursor < state.learned_packages.size()) {
        package_ptr = &state.learned_packages[state.learned_cursor];
        from_learned = true;
      } else if (state.folder_fetched && state.folder_cursor < state.folder_packages.size()) {
        package_ptr = &state.folder_packages[state.folder_cursor];
      } else {
        break;
      }
      const std::wstring package = *package_ptr;
      const auto advance_cursor = [&]() {
        if (from_learned) {
          ++state.learned_cursor;
        } else {
          ++state.folder_cursor;
        }
      };

      void* const package_object = game_objects::Find(package);
      if (IsMapPackage(package_object)) {
        advance_cursor();
#ifdef FATE_EXTRA_TRACY
        ++state.skipped_count;
#endif
        did_work = true;
        continue;
      }
      void* const asset = FindAsset(package);
      bool ready = false;
      if (asset != nullptr) {
        uint32_t object_flags = 0u;
        std::memcpy(&object_flags, static_cast<const uint8_t*>(asset) + 0x08, sizeof(object_flags));
        ready = (object_flags & (0x400u | 0x1000u | 0x2000u)) == 0u;
      }
      if (ready) {
        if (game_objects::Keep(asset)) {
          state.kept_assets.push_back(asset);
#ifdef FATE_EXTRA_TRACY
          state.kept_asset_count.store(state.kept_assets.size(), std::memory_order_relaxed);
#endif
        }
#ifdef FATE_EXTRA_TRACY
        ++state.already_present_count;
#endif
        advance_cursor();
        ++already_present_this_tick;
        did_work = true;
        if (already_present_this_tick >= MAX_ALREADY_PRESENT_PER_TICK
            && !state.memory_limit_stopped) {
          break;
        }
        continue;
      }
      if (state.memory_limit_stopped) {
        advance_cursor();
#ifdef FATE_EXTRA_TRACY
        ++state.skipped_count;
#endif
        continue;
      }
      if (state.loader_pointer_address == nullptr) break;
      void* loader = nullptr;
      std::memcpy(&loader, state.loader_pointer_address, sizeof(loader));
      if (loader == nullptr) break;
      void** vtable = nullptr;
      std::memcpy(&vtable, loader, sizeof(vtable));
      if (vtable == nullptr) break;
      const auto count_fn = reinterpret_cast<int32_t(__fastcall*)(void*)>(
          vtable[0x60 / sizeof(void*)]);
      if (count_fn == nullptr) break;
      if (count_fn(loader) != 0) break;

      MEMORYSTATUSEX memory_status = {};
      memory_status.dwLength = static_cast<DWORD>(sizeof(memory_status));
      if (GlobalMemoryStatusEx(&memory_status)
          && memory_status.ullAvailPhys < MIN_AVAILABLE_PHYSICAL_BYTES) {
        if (!state.low_memory_warned) {
          state.low_memory_warned = true;
#ifdef FATE_EXTRA_TRACY
          renodx::utils::log::w(
              "fate-extra early_files: available physical memory is below 4 GB; pausing package requests.");
#endif
        }
        break;
      }
      if (state.video_memory_adapter != nullptr) {
        if (state.video_memory_paused && now < state.video_memory_retry_time) break;
        DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
        if (QueryLocalVideoMemory(&info)) {
          if (info.Budget > 0u && info.CurrentUsage * 4u > info.Budget * 3u) {
            if (!state.video_memory_pause_warned) {
              state.video_memory_pause_warned = true;
#ifdef FATE_EXTRA_TRACY
              renodx::utils::log::w(
                  "fate-extra early_files: video memory usage is above 75% of the budget (",
                  static_cast<double>(info.CurrentUsage) / (1024.0 * 1024.0),
                  " MB of ", static_cast<double>(info.Budget) / (1024.0 * 1024.0),
                  " MB); pausing package requests.");
#endif
            }
            state.video_memory_paused = true;
            state.video_memory_retry_time = now + std::chrono::seconds(1);
            break;
          }
          state.video_memory_paused = false;
        } else {
          state.video_memory_paused = false;
        }
      }
      uint64_t memory_before = 0u;
      state.in_flight_memory_valid = GetPrivateMemoryBytes(&memory_before);
      state.in_flight_memory_before = memory_before;
      GameString game_string{
          .data = package.c_str(),
          .count = static_cast<int32_t>(package.size() + 1u),
          .capacity = static_cast<int32_t>(package.size() + 1u),
      };
      GameDelegate empty_delegate = {};
#ifdef FATE_EXTRA_TRACY
      const std::string text = WideToUtf8(package);
      {
        ZoneScopedN("Load file early");
        ZoneText(text.data(), text.size());
        state.request_load(
            &game_string, nullptr, nullptr, &empty_delegate, 0u, -1, 0, nullptr);
      }
#else
      state.request_load(
          &game_string, nullptr, nullptr, &empty_delegate, 0u, -1, 0, nullptr);
#endif
      state.package_in_flight = true;
      state.in_flight_package = package;
      state.in_flight_name = game_objects::MakeName(package.c_str());
      state.in_flight_ticks = 0;
      state.in_flight_missing_idle_ticks = 0;
      advance_cursor();
      did_work = true;
      break;
    }
  }

  std::wstring font_path;
  bool has_font_candidate = false;
  if (state.read_file != nullptr) {
    const std::unique_lock lock(state.mutex);
    if (state.held_font_bytes < MAX_HELD_FONT_BYTES) {
      for (const auto& font : state.known_fonts) {
        if (state.read_fonts.find(font) != state.read_fonts.end()) continue;
        if (state.preloaded_fonts.find(font) != state.preloaded_fonts.end()) continue;
        font_path = font;
        has_font_candidate = true;
        break;
      }
    }
  }
  if (has_font_candidate) {
    GameArray array = {};
    bool ok = false;
#ifdef FATE_EXTRA_TRACY
    const std::string text = WideToUtf8(font_path);
    {
      ZoneScopedN("Load file early");
      ZoneText(text.data(), text.size());
      ok = state.read_file(&array, font_path.c_str(), 0u);
    }
#else
    ok = state.read_file(&array, font_path.c_str(), 0u);
#endif
    did_work = true;
    const uint64_t bytes = ArrayBytes(array);
    {
      const std::unique_lock lock(state.mutex);
      state.preloaded_fonts.insert(font_path);
      if (ok && array.data != nullptr
          && state.held_font_bytes + bytes <= MAX_HELD_FONT_BYTES) {
        state.held_fonts[font_path] = array;
        state.held_font_bytes += bytes;
      }
    }
  }

#ifdef FATE_EXTRA_TRACY
  bool fonts_done = true;
  if (state.read_file != nullptr) {
    const std::unique_lock lock(state.mutex);
    if (state.held_font_bytes < MAX_HELD_FONT_BYTES) {
      for (const auto& font : state.known_fonts) {
        if (state.read_fonts.find(font) != state.read_fonts.end()) continue;
        if (state.preloaded_fonts.find(font) != state.preloaded_fonts.end()) continue;
        fonts_done = false;
        break;
      }
    }
  }
  const bool packages_done = !state.package_in_flight
                             && state.learned_cursor >= state.learned_packages.size()
                             && (state.registry_pointer_address == nullptr
                                 || (state.folder_fetched
                                     && state.folder_cursor >= state.folder_packages.size()));
  if (fonts_done && packages_done && !state.logged_complete) {
    state.logged_complete = true;
    const double seconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - state.work_start_time).count();
    if (state.video_memory_adapter != nullptr) {
      DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
      if (QueryLocalVideoMemory(&info)) {
        state.video_memory_end_valid = true;
        state.video_memory_end_usage = info.CurrentUsage;
        state.video_memory_budget_valid = true;
        state.video_memory_budget = info.Budget;
      }
    }
    std::string video_memory_text;
    if (state.video_memory_start_valid) {
      video_memory_text += renodx::utils::log::BuildString(
          ", video memory at work start ",
          static_cast<double>(state.video_memory_start_usage) / (1024.0 * 1024.0), " MB");
    }
    if (state.video_memory_end_valid) {
      video_memory_text += renodx::utils::log::BuildString(
          ", at end ", static_cast<double>(state.video_memory_end_usage) / (1024.0 * 1024.0), " MB");
    }
    if (state.video_memory_budget_valid) {
      video_memory_text += renodx::utils::log::BuildString(
          ", video memory budget ", static_cast<double>(state.video_memory_budget) / (1024.0 * 1024.0), " MB");
    }
    renodx::utils::log::i(
        "fate-extra early_files: done: packages loaded ", state.loaded_count,
        ", already present ", state.already_present_count,
        ", skipped ", state.skipped_count,
        ", learned packages ", state.learned_packages.size(),
        ", folder packages ", state.folder_packages.size(),
        ", early load ", static_cast<double>(state.early_load_bytes) / (1024.0 * 1024.0),
        " MB, seconds ", seconds, video_memory_text);
  }
#endif
  return did_work;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  if (!state.scanned) {
    state.scanned = true;
    if (!game_objects::Initialize()) {
      renodx::utils::log::w("fate-extra early_files: game objects unavailable; Load Files Early unavailable.");
      return;
    }
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra early_files: main module .text section is unavailable; Load Files Early unavailable.");
      return;
    }
    const auto* const module_base =
        reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
    const auto* const nt =
        reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
    const uintptr_t module_begin = reinterpret_cast<uintptr_t>(module_base);
    const uintptr_t module_end = module_begin + nt->OptionalHeader.SizeOfImage;

    const uint8_t* const load_package_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, LOAD_PACKAGE_PATTERN);
    const uint8_t* const request_load_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, REQUEST_LOAD_PATTERN);
    const uint8_t* const package_map_flag_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, PACKAGE_MAP_FLAG_PATTERN);
    const uint8_t* const object_load_flags_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, OBJECT_LOAD_FLAGS_PATTERN);
    const uint8_t* const loader_constructor_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, LOADER_CONSTRUCTOR_PATTERN);
    const uint8_t* const load_percent_call_site_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, LOAD_PERCENT_CALL_SITE_PATTERN);
    if (load_package_match == nullptr || request_load_match == nullptr
        || package_map_flag_match == nullptr || object_load_flags_match == nullptr
        || loader_constructor_match == nullptr || load_percent_call_site_match == nullptr) {
      renodx::utils::log::w(
          "fate-extra early_files: one or more required patterns were not found; Load Files Early unavailable.");
      return;
    }
    bool core_checks_ok =
        pattern_scan::MatchesAll(text, request_load_match, REQUEST_LOAD_CHECKS)
        && pattern_scan::MatchesAll(text, loader_constructor_match, LOADER_CONSTRUCTOR_CHECKS);
    const uint8_t* loader_pointer_address = nullptr;
    if (core_checks_ok) {
      loader_pointer_address = pattern_scan::ResolveRelative(request_load_match + 0x69u);
      core_checks_ok = loader_pointer_address != nullptr;
    }
    if (core_checks_ok) {
      const uint8_t* const load_percent =
          pattern_scan::ResolveCall(text, load_percent_call_site_match + 0x13u);
      core_checks_ok =
          load_percent != nullptr
          && pattern_scan::MatchesAll(text, load_percent, LOADER_PERCENT_CHECKS)
          && pattern_scan::ResolveRelative(load_percent + 0x06u) == loader_pointer_address;
    }
    const uint8_t* loader_vtable = nullptr;
    if (core_checks_ok) {
      loader_vtable = pattern_scan::ResolveRelative(loader_constructor_match + 0x44u);
      const uintptr_t vtable_value = reinterpret_cast<uintptr_t>(loader_vtable);
      const bool vtable_inside =
          loader_vtable != nullptr && vtable_value >= module_begin && vtable_value < module_end
          && module_end - vtable_value >= 0x68u;
      const uint8_t* count_function = nullptr;
      if (vtable_inside) {
        std::memcpy(&count_function, loader_vtable + 0x60u, sizeof(count_function));
      }
      core_checks_ok =
          vtable_inside
          && pattern_scan::MatchesAll(text, count_function, GET_NUM_ASYNC_PACKAGES_CHECKS);
    }
    if (!core_checks_ok) {
      renodx::utils::log::w(
          "fate-extra early_files: loader or package checks do not match; Load Files Early unavailable.");
      return;
    }
    state.load_package = reinterpret_cast<LoadPackageFn>(const_cast<uint8_t*>(load_package_match));
    state.request_load = reinterpret_cast<RequestLoadFn>(const_cast<uint8_t*>(request_load_match));
    state.loader_pointer_address = loader_pointer_address;
    state.loader_vtable = loader_vtable;

    const uint8_t* const registry_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, REGISTRY_PATTERN);
    const uint8_t* const get_assets_by_path_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_ASSETS_BY_PATH_CALL_PATTERN);
    const uint8_t* const asset_data_constructor_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, ASSET_DATA_CONSTRUCTOR_PATTERN);
    bool folder_checks_ok = registry_match != nullptr
                            && get_assets_by_path_match != nullptr
                            && asset_data_constructor_match != nullptr;
    const uint8_t* registry_pointer_address = nullptr;
    if (folder_checks_ok) {
      registry_pointer_address = pattern_scan::ResolveRelative(registry_match + 0x0Du);
      folder_checks_ok =
          registry_pointer_address != nullptr
          && pattern_scan::MatchesAll(
              text, asset_data_constructor_match, ASSET_DATA_CONSTRUCTOR_CHECKS);
    }
    if (folder_checks_ok) {
      state.registry_pointer_address = registry_pointer_address;
    } else {
      renodx::utils::log::w(
          "fate-extra early_files: folder package checks do not match; folder package loading unavailable.");
    }

    const uint8_t* const read_file_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, READ_FILE_PATTERN);
    if (read_file_match == nullptr) {
      renodx::utils::log::w("fate-extra early_files: read file pattern not found; font loading unavailable.");
    } else {
      state.read_file = reinterpret_cast<ReadFileFn>(const_cast<uint8_t*>(read_file_match));
    }

    if (!state.list_loaded) {
      state.list_loaded = true;
      std::wstring module_path(32768u, L'\0');
      const DWORD length = GetModuleFileNameW(
          nullptr, module_path.data(), static_cast<DWORD>(module_path.size()));
      if (length > 0 && length < module_path.size()) {
        module_path.resize(length);
        const auto slash = module_path.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
          module_path.resize(slash + 1);
          state.list_file_path = module_path + L"renodx-fate-extra-files.txt";
        }
      }
      if (!state.list_file_path.empty()) {
        std::ifstream file(state.list_file_path, std::ios::binary);
        if (file) {
          std::string line;
          bool first_line = true;
          while (std::getline(file, line)) {
            if (first_line) {
              first_line = false;
              if (line.size() >= 3
                  && static_cast<unsigned char>(line[0]) == 0xEF
                  && static_cast<unsigned char>(line[1]) == 0xBB
                  && static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
              }
            }
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("file ", 0) == 0) {
              const std::string value = line.substr(5);
              if (value.empty() || value.rfind("/Game/", 0) != 0) continue;
              std::wstring package = game_objects::ToWide(value);
              if (package.empty()) continue;
              if (state.learned_packages.size() < MAX_LEARNED_PACKAGES
                  && state.learned_package_set.insert(package).second) {
                state.learned_packages.push_back(std::move(package));
              }
            } else if (line.rfind("font ", 0) == 0) {
              const std::string value = line.substr(5);
              if (value.empty()) continue;
              std::wstring font = game_objects::ToWide(value);
              if (font.empty() || !IsFontPath(font.c_str())) continue;
              if (state.known_fonts_set.insert(font).second) {
                state.known_fonts.push_back(std::move(font));
              }
            }
          }
        }
      }
    }
  }

  if (state.load_package == nullptr || state.request_load == nullptr) return;
  std::vector<renodx::utils::detour::Function> hooks;
  hooks.emplace_back(&state.load_package, &HookLoadPackage);
  if (state.read_file != nullptr) {
    hooks.emplace_back(&state.read_file, &HookReadFile);
  }
  state.device = device;
  state.native_device = reinterpret_cast<ID3D12Device*>(device->get_native());
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.load_package = nullptr;
    state.request_load = nullptr;
    state.read_file = nullptr;
    state.loader_pointer_address = nullptr;
    state.registry_pointer_address = nullptr;
    state.native_device = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra early_files: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    if (state.load_package != nullptr) {
      hooks.emplace_back(&state.load_package, &HookLoadPackage);
    }
    if (state.read_file != nullptr) {
      hooks.emplace_back(&state.read_file, &HookReadFile);
    }
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra early_files: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan and learned lists are kept for the next device.
  state.video_memory_adapter.Reset();
  state.native_device = nullptr;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::early_files
