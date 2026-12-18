#pragma once

#include <d3d12.h>
#include <cstdint>

#include "../../../utils/dlss/temporal.hpp"

namespace fate_extra::upscaling {

struct EvaluateInputs {
  ID3D12Resource* color = nullptr;
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* reactive = nullptr;
  ID3D12Resource* output = nullptr;
  uint32_t render_width = 0u;
  uint32_t render_height = 0u;
  uint32_t output_width = 0u;
  uint32_t output_height = 0u;
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  float pre_exposure = 1.f;
  float camera_near = 10.f;
  float camera_fov_vertical = 1.0472f;
  bool reset = false;
  const renodx::utils::dlss::temporal::FrameState* camera = nullptr;
};

}  // namespace fate_extra::upscaling
