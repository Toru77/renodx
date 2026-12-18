#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>

#include <include/reshade.hpp>

#include "../amd-fsr/api/include/dx12/ffx_api_dx12.h"
#include "../amd-fsr/upscalers/include/ffx_upscale.h"
#include "../../../utils/log.hpp"
#include "../../../utils/path.hpp"
#include "./evaluate_inputs.hpp"

namespace fate_extra::upscaling::fsr {

struct State {
  HMODULE loader = nullptr;
  PfnFfxCreateContext create = nullptr;
  PfnFfxDestroyContext destroy = nullptr;
  PfnFfxDispatch dispatch = nullptr;
  PfnFfxQuery query = nullptr;
  ffxContext context = nullptr;
  uint32_t output_width = 0u;
  uint32_t output_height = 0u;
  bool load_attempted = false;
  bool failed = false;
  std::chrono::steady_clock::time_point last_dispatch = {};
};
inline State state;

inline void DestroyContext() {
  if (state.context) {
    state.destroy(&state.context, nullptr);
    state.context = nullptr;
  }
  state.output_width = 0u;
  state.output_height = 0u;
}

inline bool Evaluate(ID3D12GraphicsCommandList* commands, ID3D12Device* device, const EvaluateInputs& inputs) {
  if (state.failed) return false;
  if (!state.load_attempted) {
    state.load_attempted = true;
    state.loader = LoadLibraryW((renodx::utils::path::GetExecutableBasePath() / L"amd_fidelityfx_loader_dx12.dll").c_str());
    if (state.loader) {
      state.create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(state.loader, "ffxCreateContext"));
      state.destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(state.loader, "ffxDestroyContext"));
      state.dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(state.loader, "ffxDispatch"));
      state.query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(state.loader, "ffxQuery"));
    }
    if (!state.loader || !state.create || !state.destroy || !state.dispatch || !state.query) {
      renodx::utils::log::w("fate-extra FSR: amd_fidelityfx_loader_dx12.dll or its exports are unavailable.");
      state.failed = true;
      return false;
    }
  }
  if (state.context && (state.output_width != inputs.output_width || state.output_height != inputs.output_height)) {
    DestroyContext();
  }
  bool reset = inputs.reset;
  if (state.context == nullptr) {
    ffxCreateBackendDX12Desc backend = {};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = device;
    ffxCreateContextDescUpscale description = {};
    description.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    description.header.pNext = &backend.header;
    description.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DEPTH_INVERTED
        | FFX_UPSCALE_ENABLE_DEPTH_INFINITE | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
    description.maxRenderSize = {inputs.output_width, inputs.output_height};
    description.maxUpscaleSize = {inputs.output_width, inputs.output_height};
    const auto result = state.create(&state.context, &description.header, nullptr);
    if (result != FFX_API_RETURN_OK) {
      renodx::utils::log::e("fate-extra FSR: ffxCreateContext failed: ", result);
      state.failed = true;
      return false;
    }
    state.output_width = inputs.output_width;
    state.output_height = inputs.output_height;
    ffxQueryGetProviderVersion provider = {};
    provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (state.query(&state.context, &provider.header) == FFX_API_RETURN_OK && provider.versionName != nullptr) {
      renodx::utils::log::i("fate-extra FSR: provider ", provider.versionName, " (", provider.versionId, ")");
    }
    reset = true;
  }
  ffxDispatchDescUpscale dispatch = {};
  dispatch.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
  dispatch.commandList = commands;
  dispatch.color = ffxApiGetResourceDX12(inputs.color, FFX_API_RESOURCE_STATE_COMPUTE_READ);
  dispatch.depth = ffxApiGetResourceDX12(inputs.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
  dispatch.motionVectors = ffxApiGetResourceDX12(inputs.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ);
  dispatch.output = ffxApiGetResourceDX12(inputs.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
  dispatch.jitterOffset = {inputs.jitter_x, inputs.jitter_y};
  dispatch.motionVectorScale = {1.f, 1.f};
  dispatch.renderSize = {inputs.render_width, inputs.render_height};
  dispatch.upscaleSize = {inputs.output_width, inputs.output_height};
  dispatch.enableSharpening = false;
  const auto now = std::chrono::steady_clock::now();
  if (state.last_dispatch == std::chrono::steady_clock::time_point{}) {
    dispatch.frameTimeDelta = 16.6667f;
  } else {
    dispatch.frameTimeDelta = std::chrono::duration<float, std::milli>(now - state.last_dispatch).count();
  }
  state.last_dispatch = now;
  dispatch.preExposure = inputs.pre_exposure;
  dispatch.reset = reset;
  dispatch.cameraNear = inputs.camera_near;
  dispatch.cameraFar = FLT_MAX;
  dispatch.cameraFovAngleVertical = inputs.camera_fov_vertical;
  dispatch.viewSpaceToMetersFactor = 0.01f;
  dispatch.flags = 0;
  const auto result = state.dispatch(&state.context, &dispatch.header);
  if (result != FFX_API_RETURN_OK) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      renodx::utils::log::e("fate-extra FSR: ffxDispatch failed: ", result);
    }
    return false;
  }
  return true;
}

}  // namespace fate_extra::upscaling::fsr
