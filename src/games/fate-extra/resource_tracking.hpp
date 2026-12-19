#pragma once

#include <include/reshade.hpp>

#include "../../utils/resource.hpp"

namespace fate_extra::resource_tracking {

inline void OnInitResourceView(
    reshade::api::device* /*device*/,
    reshade::api::resource resource,
    reshade::api::resource_usage /*usage_type*/,
    const reshade::api::resource_view_desc& /*desc*/,
    reshade::api::resource_view /*view*/) {
  if (resource.handle == 0u) return;
  renodx::utils::resource::UpdateResourceInfo(resource, [](renodx::utils::resource::ResourceInfo* resource_info) {
    if (resource_info->desc.type == reshade::api::resource_type::buffer) {
      resource_info->resource_view_handles.clear();
    }
  });
}

}  // namespace fate_extra::resource_tracking
