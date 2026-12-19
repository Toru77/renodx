#pragma once

#include <bit>
#include <cassert>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/data.hpp"
#include "../../utils/descriptor.hpp"

namespace fate_extra::descriptor_tracking {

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
    const auto write_slots = [&](std::vector<renodx::utils::descriptor::DescriptorHeapSlot>& heap_data) {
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

  const auto copy_slots = [](const std::vector<renodx::utils::descriptor::DescriptorHeapSlot>& source,
                             std::vector<renodx::utils::descriptor::DescriptorHeapSlot>& destination,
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
