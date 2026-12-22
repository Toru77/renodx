#pragma once

#include <immintrin.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string_view>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::light_interactions {

using namespace std::string_view_literals;

struct Node {
  int32_t first_child;
  uint32_t count;
};

struct alignas(16) NodeContext {
  float center[4];
  float extent[4];
  float child_extent;
  float child_offset;
  float padding[2];
};

struct alignas(16) Box {
  float center[4];
  float extent[4];
};

// GetBoundingSphere takes a Proxy pointer while Proxy stores its vtable.
struct Proxy;
using GetBoundingSphere = float*(__fastcall*)(const Proxy*, float*);

struct Proxy {
  GetBoundingSphere* vtable;
  float scratch[4];
  uint8_t reserved[200];
};

struct LightSceneInfo {
  uint8_t reserved0[0x38];
  Proxy* proxy;
  uint8_t reserved1[64];
};

struct Element {
  float sphere[4];
  float color[4];
  LightSceneInfo* info;
  uint64_t flags;
};

struct Octree {
  uint8_t reserved0[0x30];
  Node* nodes;
  uint8_t reserved1[0x18];
  uint8_t* elements;
};

using Visit = void(__fastcall*)(LightSceneInfo* scene_info, const Element* element, void* lambda_capture);
using Walk = void(__fastcall*)(
    const Octree* octree, int32_t node, const NodeContext* context, const Box* box, void* const* lambda);
using Job = void(__fastcall*)(void* task);

struct CachedSphere {
  __m128 center;
  __m128 radius;
};

struct Span {
  const Element* first = nullptr;
  int32_t count = 0;
  uint32_t offset = 0u;
  bool valid = false;
};

struct Cache {
  std::vector<Span> nodes;
  std::vector<CachedSphere> spheres;
};

inline thread_local Cache* active_cache = nullptr;

struct State {
  Visit visit = nullptr;
  Walk walk = nullptr;
  Job job = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline constexpr std::array<int, 53> WALK_CALL_SITE_PATTERN = {
    0xF3, 0x44, 0x0F, 0x58, 0xC5, 0xF3, 0x0F, 0x11, 0x75, 0x80, 0xF3, 0x0F, 0x11, 0x7D, 0x84, 0xF3,
    0x44, 0x0F, 0x11, 0x45, 0x88, 0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x47, 0x50, 0x48, 0x8B,
    0x98, 0x50, 0x27, 0x00, 0x00, 0x48, 0x63, 0x80, 0x58, 0x27, 0x00, 0x00, 0x48, 0x8D, 0x34, 0x83,
    0x48, 0x3B, 0xDE, 0x74, 0x37,
};

inline constexpr std::array<uint8_t, 32> WALK_TARGET_PREFIX = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x68, 0x20, 0x56, 0x41, 0x54, 0x41, 0x57, 0x48, 0x81, 0xEC, 0xA0,
    0x00, 0x00, 0x00, 0x49, 0x8B, 0xF1, 0x48, 0x63, 0xEA, 0x4C, 0x8B, 0x49, 0x30, 0x4D, 0x8B, 0xE0,
};

inline constexpr std::array<int, 46> VISIT_LIGHT_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57,
    0x48, 0x83, 0xEC, 0x20, 0x49, 0x8B, 0x70, 0x08, 0x48, 0x8B, 0xDA, 0x49, 0x8B, 0xF8, 0x49, 0x8D,
    0x50, 0x10, 0x48, 0x8B, 0xE9, 0xF6, 0x43, 0x28, 0x03, 0x74, 0x4E, 0x0F, 0x10, 0x2B,
};

inline constexpr std::array<uint8_t, 24> JOB_TARGET_PREFIX = {
    0x40, 0x55, 0x57, 0x41, 0x56, 0x48, 0x8D, 0x6C, 0x24, 0xB0, 0x48, 0x81, 0xEC, 0x50, 0x01, 0x00,
    0x00, 0x45, 0x33, 0xF6, 0xC7, 0x44, 0x24, 0x34,
};

inline constexpr std::array<pattern_scan::ByteCheck, 17> WALK_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x23u, .bytes = "\x41\x83\x7C\xE9\x04\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x37u, .bytes = "\x48\x69\xD5\x20\x03\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x42u, .bytes = "\x48\x03\x51\x50"sv},
    pattern_scan::ByteCheck{.offset = 0x51u, .bytes = "\x48\x8B\x82\x00\x03\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x5Fu, .bytes = "\x48\x63\x82\x10\x03\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x80u, .bytes = "\x48\x8B\x43\x20"sv},
    pattern_scan::ByteCheck{.offset = 0x89u, .bytes = "\x48\x8B\x48\x38"sv},
    pattern_scan::ByteCheck{.offset = 0x90u, .bytes = "\xFF\x50\x10"sv},
    pattern_scan::ByteCheck{.offset = 0x102u, .bytes = "\x0F\x58\x46\x10"sv},
    pattern_scan::ByteCheck{.offset = 0x118u, .bytes = "\x4D\x8B\x06"sv},
    pattern_scan::ByteCheck{.offset = 0x127u, .bytes = "\x48\x83\xC3\x30"sv},
    pattern_scan::ByteCheck{.offset = 0x138u, .bytes = "\x41\x8B\x2C\xE9"sv},
    pattern_scan::ByteCheck{.offset = 0x145u, .bytes = "\xF3\x41\x0F\x10\x6C\x24\x24"sv},
    pattern_scan::ByteCheck{.offset = 0x14Cu, .bytes = "\x41\x0F\x10\x0C\x24"sv},
    pattern_scan::ByteCheck{.offset = 0x151u, .bytes = "\xF3\x41\x0F\x10\x54\x24\x20"sv},
    pattern_scan::ByteCheck{.offset = 0x185u, .bytes = "\xF3\x0F\x10\x3D"sv},
    pattern_scan::ByteCheck{.offset = 0x193u, .bytes = "\xF3\x44\x0F\x10\x05"sv},
};

inline void __fastcall FastWalk(
    const Octree* octree, int32_t node, const NodeContext* context, const Box* box, void* const* lambda) {
  if (octree->nodes[node].count == 0u) return;
  const __m128 box_center = _mm_loadu_ps(box->center);
  const __m128 box_extent = _mm_loadu_ps(box->extent);
  const __m128 abs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
  const uint8_t* const group = octree->elements + static_cast<std::size_t>(node) * 0x320u;
  const Element* const heap = *reinterpret_cast<const Element* const*>(group + 0x300u);
  const Element* const element = (heap != nullptr ? heap : reinterpret_cast<const Element*>(group));
  const int32_t count = *reinterpret_cast<const int32_t*>(group + 0x310u);
  if (Cache* const cache = active_cache; cache != nullptr) {
    if (static_cast<std::size_t>(node) >= cache->nodes.size()) {
      cache->nodes.resize(static_cast<std::size_t>(node) + 1u);
    }
    {
      Span& span = cache->nodes[static_cast<std::size_t>(node)];
      if (!span.valid || span.first != element || span.count != count) {
        span = {
            .first = element,
            .count = count,
            .offset = static_cast<uint32_t>(cache->spheres.size()),
            .valid = true,
        };
        for (int32_t i = 0; i < count; ++i) {
          const Proxy* const proxy = element[i].info->proxy;
          float sphere[4];
          proxy->vtable[2](proxy, sphere);
          const __m128 center = _mm_movelh_ps(
              _mm_unpacklo_ps(_mm_load_ss(&sphere[0]), _mm_load_ss(&sphere[1])), _mm_load_ss(&sphere[2]));
          const __m128 radius_value = _mm_load_ss(&sphere[3]);
          const __m128 radius = _mm_shuffle_ps(radius_value, radius_value, _MM_SHUFFLE(1, 0, 0, 0));
          cache->spheres.push_back({.center = center, .radius = radius});
        }
      }
    }
    const uint32_t offset = cache->nodes[static_cast<std::size_t>(node)].offset;
    for (int32_t i = 0; i < count; ++i) {
      const uint32_t sphere_index = offset + static_cast<uint32_t>(i);
      if (_mm_movemask_ps(_mm_cmplt_ps(
              _mm_add_ps(cache->spheres[sphere_index].radius, box_extent),
              _mm_and_ps(
                  _mm_sub_ps(cache->spheres[sphere_index].center, box_center), abs_mask))) == 0) {
        state.visit(element[i].info, element + i, *lambda);
      }
    }
  } else {
    const Element* const end = element + count;
    for (const Element* item = element; item != end; ++item) {
      const Proxy* const proxy = item->info->proxy;
      float sphere[4];
      proxy->vtable[2](proxy, sphere);
      const __m128 center = _mm_movelh_ps(
          _mm_unpacklo_ps(_mm_load_ss(&sphere[0]), _mm_load_ss(&sphere[1])), _mm_load_ss(&sphere[2]));
      const __m128 radius_value = _mm_load_ss(&sphere[3]);
      const __m128 radius = _mm_shuffle_ps(radius_value, radius_value, _MM_SHUFFLE(1, 0, 0, 0));
      if (_mm_movemask_ps(_mm_cmplt_ps(
              _mm_add_ps(radius, box_extent),
              _mm_and_ps(_mm_sub_ps(center, box_center), abs_mask))) == 0) {
        state.visit(item->info, item, *lambda);
      }
    }
  }
  const int32_t first_child = octree->nodes[node].first_child;
  if (first_child == -1) return;
  const __m128 node_center = _mm_loadu_ps(context->center);
  const __m128 child_offset = _mm_set1_ps(context->child_offset);
  const __m128 extent = _mm_set1_ps(context->child_extent);
  const int32_t negative = _mm_movemask_ps(_mm_cmple_ps(
      _mm_sub_ps(box_center, box_extent),
      _mm_add_ps(_mm_sub_ps(node_center, child_offset), extent))) & 7;
  const int32_t positive = _mm_movemask_ps(_mm_cmplt_ps(
      _mm_sub_ps(_mm_add_ps(child_offset, node_center), extent),
      _mm_add_ps(box_extent, box_center))) & 7;
  const __m128 keep = _mm_set_ps(0, 1, 1, 1);
  NodeContext child;
  _mm_store_ps(child.extent, _mm_mul_ps(extent, keep));
  child.child_extent = child.extent[0] * 0.5f * 1.0625f;
  child.child_offset = child.extent[0] - child.child_extent;
  for (int32_t i = 0; i < 8; ++i) {
    if ((i & ~positive) || ((~i & 7) & ~negative)) continue;
    const __m128i bits = _mm_set_epi32(8, 4, 2, 1);
    const __m128 mask = _mm_castsi128_ps(
        _mm_cmpeq_epi32(_mm_and_si128(_mm_set1_epi32(i), bits), bits));
    const __m128 offset = _mm_xor_ps(child_offset, _mm_andnot_ps(mask, _mm_set1_ps(-0.0f)));
    _mm_store_ps(child.center, _mm_mul_ps(_mm_add_ps(offset, node_center), keep));
    FastWalk(octree, first_child + i, &child, box, lambda);
  }
}

inline void __fastcall HookJob(void* task) {
  if (options::fast_light_interactions == 0.f) {
    state.job(task);
    return;
  }
  Cache cache;
  Cache* const previous = active_cache;
  active_cache = &cache;
  state.job(task);
  active_cache = previous;
}

inline void __fastcall HookWalk(
    const Octree* octree, int32_t node, const NodeContext* context, const Box* box, void* const* lambda) {
  if (options::fast_light_interactions == 0.f) {
    state.walk(octree, node, context, box, lambda);
    return;
  }
  FastWalk(octree, node, context, box, lambda);
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w("fate-extra light_interactions: main module .text section is unavailable; Fast Light Interactions unavailable.");
      return;
    }
    const uint8_t* const call_site =
        pattern_scan::FindUniquePattern(text.begin, text.size, WALK_CALL_SITE_PATTERN);
    if (call_site == nullptr) {
      renodx::utils::log::w("fate-extra light_interactions: light octree walk call site pattern not found; Fast Light Interactions unavailable.");
      return;
    }
    const uint8_t* const walk = pattern_scan::ResolveCall(text, call_site + 0x15);
    if (walk == nullptr
        || static_cast<std::size_t>(walk - text.begin) + WALK_TARGET_PREFIX.size() > text.size
        || std::memcmp(walk, WALK_TARGET_PREFIX.data(), WALK_TARGET_PREFIX.size()) != 0) {
      renodx::utils::log::w("fate-extra light_interactions: light octree walk target is unavailable; Fast Light Interactions unavailable.");
      return;
    }
    const uint8_t* const visit_match =
        pattern_scan::FindUniquePattern(text.begin, text.size, VISIT_LIGHT_PATTERN);
    if (visit_match == nullptr) {
      renodx::utils::log::w("fate-extra light_interactions: per-light callback pattern not found; Fast Light Interactions unavailable.");
      return;
    }
    const uint8_t* const half_constant = pattern_scan::ResolveRelative(walk + 0x189);
    const uint8_t* const child_scale_constant = pattern_scan::ResolveRelative(walk + 0x198);
    uint32_t half_bits = 0u;
    uint32_t child_scale_bits = 0u;
    if (half_constant != nullptr) std::memcpy(&half_bits, half_constant, sizeof(half_bits));
    if (child_scale_constant != nullptr) {
      std::memcpy(&child_scale_bits, child_scale_constant, sizeof(child_scale_bits));
    }
    if (!pattern_scan::MatchesAll(text, walk, WALK_CHECKS)
        || pattern_scan::ResolveCall(text, walk + 0x122) != visit_match
        || pattern_scan::ResolveCall(text, walk + 0x281) != walk
        || half_bits != 0x3F000000u || child_scale_bits != 0x3F880000u) {
      renodx::utils::log::w("fate-extra light_interactions: light octree walk checks do not match; Fast Light Interactions unavailable.");
      return;
    }
    const intptr_t job_offset = static_cast<intptr_t>(call_site - text.begin) - 0x283;
    Job job = nullptr;
    if (job_offset < 0
        || static_cast<std::size_t>(job_offset) > text.size
        || text.size - static_cast<std::size_t>(job_offset) < JOB_TARGET_PREFIX.size()
        || std::memcmp(text.begin + job_offset, JOB_TARGET_PREFIX.data(),
                       JOB_TARGET_PREFIX.size()) != 0) {
      renodx::utils::log::w("fate-extra light_interactions: light job target is unavailable; cached light spheres unavailable.");
    } else {
      job = reinterpret_cast<Job>(const_cast<uint8_t*>(text.begin + job_offset));
    }
    state.visit = reinterpret_cast<Visit>(const_cast<uint8_t*>(visit_match));
    state.walk = reinterpret_cast<Walk>(const_cast<uint8_t*>(walk));
    state.job = job;
  }

  if (state.walk == nullptr || state.visit == nullptr) return;
  state.device = device;
  try {
    if (state.job != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.walk, &HookWalk),
          renodx::utils::detour::Function(&state.job, &HookJob),
      };
      renodx::utils::detour::Install(hooks);
    } else {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.walk, &HookWalk),
      };
      renodx::utils::detour::Install(hooks);
    }
    state.installed = true;
  } catch (const std::exception& error) {
    state.walk = nullptr;
    state.visit = nullptr;
    state.job = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra light_interactions: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.walk != nullptr) {
      if (state.job != nullptr) {
        const std::array hooks = {
            renodx::utils::detour::Function(&state.walk, &HookWalk),
            renodx::utils::detour::Function(&state.job, &HookJob),
        };
        renodx::utils::detour::Uninstall(hooks);
      } else {
        const std::array hooks = {
            renodx::utils::detour::Function(&state.walk, &HookWalk),
        };
        renodx::utils::detour::Uninstall(hooks);
      }
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra light_interactions: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::light_interactions
