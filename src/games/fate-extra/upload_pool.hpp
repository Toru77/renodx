#pragma once

#include <Windows.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::upload_pool {

using namespace std::string_view_literals;

using CreatePool = void*(__fastcall*)(uint8_t* allocator, uint32_t minimum_size);
using Cleanup = void(__fastcall*)(uint8_t* allocator, uint64_t lag);

struct State {
  CreatePool create_pool = nullptr;
  Cleanup cleanup = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 29> CREATE_POOL_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x6C, 0x24, 0x20, 0x41, 0x56, 0x48, 0x83, 0xEC,
    0x20, 0x8B, 0xA9, 0x80, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9, 0x3B, 0xD5, 0x76, 0x33,
};

inline constexpr std::array<int, 34> CLEANUP_PATTERN = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x50, 0x10, 0x48, 0x89, 0x48, 0x08, 0x57,
    0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, 0x48, 0x89, 0x58, 0xF0, 0x48,
    0x8D, 0x79, 0x38, 0x48, 0x89, 0x68, 0xE8, 0x48, 0x8B, 0xD9,
};

inline constexpr std::array<int, 41> UPLOAD_ALLOCATE_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x57,
    0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8B, 0x29, 0x4C, 0x8B, 0xF1, 0x49, 0x8B,
    0xC9, 0x49, 0x8B, 0xF9, 0x45, 0x8B, 0xF8, 0x8B, 0xDA,
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> UPLOAD_ALLOCATE_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x60u, .bytes = "\x41\x3B\x76\x44"sv},  // largest allocation (owner + 0x44 = allocator + 0x34)
    pattern_scan::ByteCheck{.offset = 0x69u, .bytes = "\x49\x8D\x4E\x10"sv},  // allocator inside its owner
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> CREATE_POOL_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x71u, .bytes = "\x8B\x73\x7C"sv},  // smallest block
    pattern_scan::ByteCheck{.offset = 0x90u, .bytes = "\x0F\x10\x43\x10"sv},  // heap type copied to new block
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> BLOCK_START_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x46u, .bytes = "\x44\x8B\x41\x10"sv},  // block heap type used for CreateHeap
};

inline constexpr std::array<pattern_scan::ByteCheck, 10> CLEANUP_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x44u, .bytes = "\x4C\x8D\xA3\x88\x00\x00\x00"sv},  // allocator blocks
    pattern_scan::ByteCheck{.offset = 0x83u, .bytes = "\x48\x8D\x5E\x38"sv},  // block lock
    pattern_scan::ByteCheck{.offset = 0x1E4u, .bytes = "\x48\x63\x93\x90\x00\x00\x00"sv},  // allocator block count
    pattern_scan::ByteCheck{.offset = 0x228u, .bytes = "\x48\x63\x81\xC0\x00\x00\x00"sv},  // block highest order
    pattern_scan::ByteCheck{.offset = 0x22Fu, .bytes = "\x48\x8D\x14\x80"sv},  // free list size *5
    pattern_scan::ByteCheck{.offset = 0x233u, .bytes = "\x48\xC1\xE2\x04"sv},  // free list size <<4
    pattern_scan::ByteCheck{.offset = 0x237u, .bytes = "\x48\x03\x91\xA8\x00\x00\x00"sv},  // block free lists
    pattern_scan::ByteCheck{.offset = 0x23Eu, .bytes = "\x8B\x42\x08"sv},  // free list count
    pattern_scan::ByteCheck{.offset = 0x241u, .bytes = "\x2B\x42\x34"sv},  // free list unused
    pattern_scan::ByteCheck{.offset = 0x24Du, .bytes = "\x48\x8B\x91\xB8\x00\x00\x00"sv},  // block last used
};

inline bool IsUploadAllocator(const uint8_t* allocator) {
  if (allocator == nullptr) return false;
  uint32_t heap_type = 0u;
  uint32_t largest_allocation = 0u;
  uint32_t smallest_block = 0u;
  uint32_t pool_size = 0u;
  std::memcpy(&heap_type, allocator + 0x10, sizeof(heap_type));
  std::memcpy(&largest_allocation, allocator + 0x34, sizeof(largest_allocation));
  std::memcpy(&smallest_block, allocator + 0x7C, sizeof(smallest_block));
  std::memcpy(&pool_size, allocator + 0x80, sizeof(pool_size));
  return heap_type == 2u
      && largest_allocation == 0x400000u
      && smallest_block == 0x100u
      && (pool_size == 0x800000u || pool_size == 0x4000000u);
}

inline void* __fastcall HookCreatePool(uint8_t* allocator, uint32_t minimum_size) {
  if (IsUploadAllocator(allocator)) {
    const uint32_t wanted_pool_size =
        (options::large_upload_pool != 0.f ? 0x4000000u : 0x800000u);
    std::memcpy(allocator + 0x80, &wanted_pool_size, sizeof(wanted_pool_size));
  }
  void* const result = state.create_pool(allocator, minimum_size);
  return result;
}

inline void __fastcall HookCleanup(uint8_t* allocator, uint64_t lag) {
  if (options::large_upload_pool == 0.f || !IsUploadAllocator(allocator)) {
    state.cleanup(allocator, lag);
    return;
  }

  struct CriticalSectionLock {
    CRITICAL_SECTION* section;
    explicit CriticalSectionLock(CRITICAL_SECTION* section) : section(section) {
      EnterCriticalSection(section);
    }
    ~CriticalSectionLock() {
      LeaveCriticalSection(section);
    }
    CriticalSectionLock(const CriticalSectionLock&) = delete;
    CriticalSectionLock& operator=(const CriticalSectionLock&) = delete;
  };

  const CriticalSectionLock allocator_lock(reinterpret_cast<CRITICAL_SECTION*>(allocator + 0x38));
  constexpr uint64_t kept_last_used = 1ull << 62;
  state.cleanup(allocator, kept_last_used);

  uint8_t** blocks = nullptr;
  int32_t block_count = 0;
  std::memcpy(&blocks, allocator + 0x88, sizeof(blocks));
  std::memcpy(&block_count, allocator + 0x90, sizeof(block_count));
  uint32_t free_count = 0u;
  uint8_t* kept_block = nullptr;
  for (int32_t index = 0; index < block_count; ++index) {
    uint8_t* const block = blocks[index];
    int32_t highest_order = 0;
    uint8_t* free_lists = nullptr;
    std::memcpy(&highest_order, block + 0xC0, sizeof(highest_order));
    std::memcpy(&free_lists, block + 0xA8, sizeof(free_lists));
    const uint8_t* const list =
        free_lists + static_cast<intptr_t>(highest_order) * 0x50;
    int32_t free_list_count = 0;
    int32_t free_list_unused = 0;
    std::memcpy(&free_list_count, list + 8, sizeof(free_list_count));
    std::memcpy(&free_list_unused, list + 0x34, sizeof(free_list_unused));
    if (free_list_count - free_list_unused == 1) {
      if (kept_block == nullptr) {
        kept_block = block;
      }
      ++free_count;
    }
  }
  if (free_count <= 1u) return;

  {
    const CriticalSectionLock block_lock(reinterpret_cast<CRITICAL_SECTION*>(kept_block + 0x38));
    uint64_t last_used = 0u;
    std::memcpy(&last_used, kept_block + 0xB8, sizeof(last_used));
    std::memcpy(kept_block + 0xB8, &kept_last_used, sizeof(kept_last_used));
    struct RestoreLastUsed {
      uint8_t* block;
      uint64_t last_used;
      ~RestoreLastUsed() {
        std::memcpy(block + 0xB8, &last_used, sizeof(last_used));
      }
    } restore_last_used{kept_block, last_used};
    state.cleanup(allocator, lag);
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra upload_pool: main module .text section is unavailable; Large Upload Pool unavailable.");
      return;
    }
    const uint8_t* const match = pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_POOL_PATTERN);
    if (match == nullptr) {
      renodx::utils::log::w("fate-extra upload_pool: create pool pattern not found; Large Upload Pool unavailable.");
      return;
    }
    const uint8_t* const upload_allocate =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPLOAD_ALLOCATE_PATTERN);
    if (upload_allocate == nullptr) {
      renodx::utils::log::w("fate-extra upload_pool: upload allocate pattern not found; Large Upload Pool unavailable.");
      return;
    }
    const uint8_t* const cleanup_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, CLEANUP_PATTERN);
    const uint8_t* const multi_allocate =
        pattern_scan::ResolveCall(text, upload_allocate + 0x72);
    const uint8_t* const block_allocate = multi_allocate != nullptr
        ? pattern_scan::ResolveCall(text, multi_allocate + 0x64)
        : nullptr;
    const uint8_t* const block_inner = block_allocate != nullptr
        ? pattern_scan::ResolveCall(text, block_allocate + 0xDC)
        : nullptr;
    const uint8_t* const block_start = block_inner != nullptr
        ? pattern_scan::ResolveCall(text, block_inner + 0x3A)
        : nullptr;
    if (multi_allocate == nullptr || block_allocate == nullptr
        || block_inner == nullptr || block_start == nullptr
        || pattern_scan::ResolveCall(text, multi_allocate + 0x85) != match
        || (cleanup_match != nullptr
            && pattern_scan::ResolveCall(text, upload_allocate + 0x5B) != cleanup_match)) {
      renodx::utils::log::w(
          "fate-extra upload_pool: upload pool call chain does not match; Large Upload Pool unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, upload_allocate, UPLOAD_ALLOCATE_CHECKS)
        || !pattern_scan::MatchesAll(text, match, CREATE_POOL_CHECKS)
        || !pattern_scan::MatchesAll(text, block_start, BLOCK_START_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra upload_pool: upload pool fields do not match; Large Upload Pool unavailable.");
      return;
    }
    if (cleanup_match != nullptr) {
      if (!pattern_scan::MatchesAll(text, cleanup_match, CLEANUP_CHECKS)) {
        renodx::utils::log::w(
            "fate-extra upload_pool: cleanup fields do not match; keeping one empty upload block is unavailable.");
      } else {
        state.cleanup = reinterpret_cast<Cleanup>(const_cast<uint8_t*>(cleanup_match));
      }
    } else {
      renodx::utils::log::w(
          "fate-extra upload_pool: cleanup pattern not found; keeping one empty upload block is unavailable.");
    }
    state.create_pool = reinterpret_cast<CreatePool>(const_cast<uint8_t*>(match));
  }

  if (state.create_pool == nullptr) return;
  state.device = device;
  try {
    if (state.cleanup != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.create_pool, &HookCreatePool),
          renodx::utils::detour::Function(&state.cleanup, &HookCleanup),
      };
      renodx::utils::detour::Install(hooks);
    } else {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.create_pool, &HookCreatePool),
      };
      renodx::utils::detour::Install(hooks);
    }
    state.installed = true;
  } catch (const std::exception& error) {
    state.create_pool = nullptr;
    state.cleanup = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra upload_pool: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.create_pool != nullptr) {
      if (state.cleanup != nullptr) {
        const std::array hooks = {
            renodx::utils::detour::Function(&state.create_pool, &HookCreatePool),
            renodx::utils::detour::Function(&state.cleanup, &HookCleanup),
        };
        renodx::utils::detour::Uninstall(hooks);
      } else {
        const std::array hooks = {
            renodx::utils::detour::Function(&state.create_pool, &HookCreatePool),
        };
        renodx::utils::detour::Uninstall(hooks);
      }
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra upload_pool: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::upload_pool
