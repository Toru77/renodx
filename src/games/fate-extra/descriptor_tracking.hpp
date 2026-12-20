#pragma once

#include <d3d12.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/data.hpp"
#include "../../utils/descriptor.hpp"

namespace fate_extra::descriptor_tracking {

inline constexpr uint32_t HEAP_CACHE_ENTRY_COUNT = 64u;
inline constexpr uint32_t HEAP_CACHE_INDEX_SHIFT =
    64u - static_cast<uint32_t>(std::countr_zero(HEAP_CACHE_ENTRY_COUNT));

struct HeapCacheEntry {
  uint64_t heap = 0u;
  renodx::utils::descriptor::DescriptorHeapSlot* slots = nullptr;
  uint32_t count = 0u;
};

struct HeapCache {
  reshade::api::device* device = nullptr;
  uint64_t generation = 0u;
  std::array<HeapCacheEntry, HEAP_CACHE_ENTRY_COUNT> entries = {};
};

inline thread_local HeapCache heap_cache = {};
inline std::atomic<uint64_t> heap_storage_generation = 0u;
inline std::shared_mutex retired_heap_storage_mutex;
inline std::vector<std::vector<renodx::utils::descriptor::DescriptorHeapSlot>> retired_heap_storage;

inline std::span<renodx::utils::descriptor::DescriptorHeapSlot> ResolveHeapSlots(
    reshade::api::device* device,
    renodx::utils::descriptor::DeviceData* data,
    reshade::api::descriptor_heap heap,
    uint32_t required_size,
    bool create) {
  const auto generation = heap_storage_generation.load(std::memory_order_acquire);
  auto& cache = heap_cache;
  if (cache.device != device || cache.generation != generation) {
    cache.device = device;
    cache.generation = generation;
    for (auto& entry : cache.entries) {
      entry = {};
    }
  }
  auto& entry = cache.entries[(heap.handle * 0x9E3779B97F4A7C15ull) >> HEAP_CACHE_INDEX_SHIFT];
  if (entry.heap == heap.handle && entry.slots != nullptr && required_size <= entry.count) {
    return {entry.slots, entry.count};
  }
  {
    const std::shared_lock lock(data->mutex);
    const auto found = data->heaps.find(heap.handle);
    if (found != data->heaps.end() && required_size <= found->second.size()) {
      entry = {
          .heap = heap.handle,
          .slots = found->second.data(),
          .count = static_cast<uint32_t>(found->second.size()),
      };
      return {entry.slots, entry.count};
    }
    if (!create) return {};
  }
  const std::unique_lock lock(data->mutex);
  auto found = data->heaps.find(heap.handle);
  const bool missing = found == data->heaps.end();
  if (missing || required_size > found->second.size()) {
    if (!create) return {};
    const auto heap_count = static_cast<uint32_t>(
        reinterpret_cast<ID3D12DescriptorHeap*>(heap.handle)->GetDesc().NumDescriptors);
    const auto capacity = std::max(required_size, heap_count);
    if (missing) {
      found = data->heaps
                  .emplace(heap.handle,
                           std::vector<renodx::utils::descriptor::DescriptorHeapSlot>(capacity))
                  .first;
    } else {
      std::vector<renodx::utils::descriptor::DescriptorHeapSlot> replacement(capacity);
      std::copy(found->second.begin(), found->second.end(), replacement.begin());
      {
        const std::unique_lock retired_lock(retired_heap_storage_mutex);
        retired_heap_storage.emplace_back(std::move(found->second));
      }
      found->second = std::move(replacement);
      heap_storage_generation.fetch_add(1u, std::memory_order_acq_rel);
    }
  }
  entry = {
      .heap = heap.handle,
      .slots = found->second.data(),
      .count = static_cast<uint32_t>(found->second.size()),
  };
  return {entry.slots, entry.count};
}

inline void OnDestroyDevice(reshade::api::device*) {
  heap_storage_generation.fetch_add(1u, std::memory_order_acq_rel);
}

inline bool OnUpdateDescriptorTables(
    reshade::api::device* device,
    uint32_t count,
    const reshade::api::descriptor_table_update* updates) {
  if (count == 0u) return false;
  if (renodx::utils::descriptor::shared.data == nullptr
      || renodx::utils::descriptor::shared.data->trace_descriptor_tables) {
    return false;
  }
  assert(device != nullptr);
  auto* data = renodx::utils::data::Get<renodx::utils::descriptor::DeviceData>(device);
  if (data == nullptr) return false;

  for (uint32_t i = 0u; i < count; ++i) {
    const auto& update = updates[i];
    uint32_t offset = 0u;
    reshade::api::descriptor_heap heap = {0};
    device->get_descriptor_heap_offset(update.table, update.binding, update.array_offset, &heap, &offset);
    assert(heap.handle != 0u);
    const uint32_t total_size = offset + update.count;
    const auto write_slots = [&](std::span<renodx::utils::descriptor::DescriptorHeapSlot> heap_data) {
      for (uint32_t k = 0u; k < update.count; ++k) {
        auto& descriptor = heap_data[offset + k];
        descriptor.type = update.type;
        descriptor.resource_view = {0};
        switch (update.type) {
          case reshade::api::descriptor_type::sampler:
            break;
          case reshade::api::descriptor_type::sampler_with_resource_view:
            descriptor.resource_view = static_cast<const reshade::api::sampler_with_resource_view*>(
                update.descriptors)[k].view;
            break;
          case reshade::api::descriptor_type::texture_shader_resource_view:
          case reshade::api::descriptor_type::texture_unordered_access_view:
          case reshade::api::descriptor_type::buffer_shader_resource_view:
          case reshade::api::descriptor_type::buffer_unordered_access_view:
          case reshade::api::descriptor_type::acceleration_structure:
            descriptor.resource_view = static_cast<const reshade::api::resource_view*>(update.descriptors)[k];
            break;
          case reshade::api::descriptor_type::constant_buffer:
          case reshade::api::descriptor_type::shader_storage_buffer:
            descriptor.buffer_range = static_cast<const reshade::api::buffer_range*>(update.descriptors)[k];
            break;
          default:
            break;
        }
      }
    };

    if (device->get_api() == reshade::api::device_api::d3d12) {
      write_slots(ResolveHeapSlots(device, data, heap, total_size, true));
      continue;
    }
    {
      const std::shared_lock lock(data->mutex);
      const auto found = data->heaps.find(heap.handle);
      if (found != data->heaps.end() && total_size <= found->second.size()) {
        write_slots(found->second);
        continue;
      }
    }
    {
      const std::unique_lock lock(data->mutex);
      auto& heap_data = data->heaps[heap.handle];
      if (total_size > heap_data.size()) {
        heap_data.resize(std::bit_ceil(total_size));
      }
      write_slots(heap_data);
    }
  }
  return false;
}

inline bool OnCopyDescriptorTables(
    reshade::api::device* device,
    uint32_t count,
    const reshade::api::descriptor_table_copy* copies) {
  if (count == 0u) return false;
  if (renodx::utils::descriptor::shared.data == nullptr
      || renodx::utils::descriptor::shared.data->trace_descriptor_tables) {
    return false;
  }
  assert(device != nullptr);
  auto* data = renodx::utils::data::Get<renodx::utils::descriptor::DeviceData>(device);
  if (data == nullptr) return false;

  const auto copy_slots = [](std::span<const renodx::utils::descriptor::DescriptorHeapSlot> source,
                             std::span<renodx::utils::descriptor::DescriptorHeapSlot> destination,
                             uint32_t source_offset, uint32_t destination_offset, uint32_t slot_count) {
    for (uint32_t k = 0u; k < slot_count; ++k) {
      destination[destination_offset + k] = source[source_offset + k];
    }
  };

  for (uint32_t i = 0u; i < count; ++i) {
    const auto& copy = copies[i];
    uint32_t src_offset = 0u;
    reshade::api::descriptor_heap src_heap = {0};
    device->get_descriptor_heap_offset(
        copy.source_table, copy.source_binding, copy.source_array_offset, &src_heap, &src_offset);
    uint32_t dst_offset = 0u;
    reshade::api::descriptor_heap dst_heap = {0};
    device->get_descriptor_heap_offset(
        copy.dest_table, copy.dest_binding, copy.dest_array_offset, &dst_heap, &dst_offset);
    assert(src_heap.handle != 0u && dst_heap.handle != 0u);
    const uint32_t source_size = src_offset + copy.count;
    const uint32_t destination_size = dst_offset + copy.count;

    if (device->get_api() == reshade::api::device_api::d3d12) {
      const auto source = ResolveHeapSlots(device, data, src_heap, source_size, false);
      if (source.empty()) continue;
      const auto destination = ResolveHeapSlots(device, data, dst_heap, destination_size, true);
      copy_slots(source, destination, src_offset, dst_offset, copy.count);
      continue;
    }
    {
      const std::shared_lock lock(data->mutex);
      const auto src_found = data->heaps.find(src_heap.handle);
      if (src_found == data->heaps.end() || source_size > src_found->second.size()) continue;
      const auto dst_found = data->heaps.find(dst_heap.handle);
      if (dst_found != data->heaps.end() && destination_size <= dst_found->second.size()) {
        copy_slots(src_found->second, dst_found->second, src_offset, dst_offset, copy.count);
        continue;
      }
    }
    {
      const std::unique_lock lock(data->mutex);
      auto& dst_pool_data = data->heaps[dst_heap.handle];
      if (destination_size > dst_pool_data.size()) {
        dst_pool_data.resize(std::bit_ceil(destination_size));
      }
      const auto src_found = data->heaps.find(src_heap.handle);
      if (src_found == data->heaps.end() || source_size > src_found->second.size()) continue;
      copy_slots(src_found->second, dst_pool_data, src_offset, dst_offset, copy.count);
    }
  }
  return false;
}

}  // namespace fate_extra::descriptor_tracking
