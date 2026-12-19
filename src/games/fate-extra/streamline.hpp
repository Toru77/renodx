#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <format>

#include <include/reshade.hpp>

#include <sl.h>
#include <sl_dlss.h>

#include "../../utils/dlss/owned_streamline.hpp"
#include "../../utils/log.hpp"
#include "../../utils/path.hpp"
#include "./options.hpp"
#include "./upscaling/evaluate_inputs.hpp"

namespace fate_extra::streamline {

struct State {
  renodx::utils::dlss::owned_streamline::Api api;
  PFun_slEvaluateFeature* evaluate_feature = nullptr;
  PFun_slDLSSGetOptimalSettings* get_optimal_settings = nullptr;
  PFun_slDLSSSetOptions* set_options = nullptr;
  std::filesystem::path plugin_path;
  std::array<const wchar_t*, 1> plugin_paths = {};
  reshade::api::device* device = nullptr;
  ID3D12Device* proxy_device = nullptr;
  bool initialized = false;
  bool dlss_supported = false;
  bool dlssg_supported = false;
  bool latency_supported = false;
  uint32_t output_width = 0u;
  uint32_t output_height = 0u;
  uint32_t mode_render_width = 0u;
  uint32_t mode_render_height = 0u;
  sl::DLSSMode mode = sl::DLSSMode::eOff;
  uint32_t constants_frame = UINT32_MAX;
};
inline State state;

inline void LogMessage(sl::LogType type, const char* message) {
  if (type != sl::LogType::eError) return;
  static uint32_t message_count = 0u;
  if (message_count >= 10u) return;
  ++message_count;
  reshade::log::message(
      reshade::log::level::error,
      std::format("fate-extra Streamline: {}", message != nullptr ? message : "").c_str());
}

inline bool Initialize(reshade::api::device* device) {
  if (state.device != nullptr) return state.device == device && state.dlss_supported;
  state.device = device;
  state.plugin_path = renodx::utils::path::GetExecutableBasePath();
  const auto module = LoadLibraryW((state.plugin_path / L"sl.interposer.dll").c_str());
  if (module == nullptr) {
    renodx::utils::log::w("fate-extra Streamline: sl.interposer.dll not found next to the game executable; DLSS disabled.");
    return false;
  }
  if (!state.api.ResolveCore(module)) {
    renodx::utils::log::e("fate-extra Streamline: sl.interposer.dll exports are unavailable.");
    return false;
  }
  const bool dlss_frame_generation =
      options::startup_frame_generation == static_cast<float>(options::FrameGeneration::DLSS);
  const std::array<sl::Feature, 1> dlss_only = {sl::kFeatureDLSS};
  const std::array<sl::Feature, 4> features = {
      sl::kFeatureDLSS,
      sl::kFeatureDLSS_G,
      sl::kFeatureReflex,
      sl::kFeaturePCL,
  };
  state.plugin_paths[0] = state.plugin_path.c_str();
  sl::Preferences preferences = {};
  preferences.logLevel = sl::LogLevel::eDefault;
  preferences.pathsToPlugins = state.plugin_paths.data();
  preferences.numPathsToPlugins = 1u;
  preferences.pathToLogsAndData = state.plugin_path.c_str();
  preferences.logMessageCallback = &LogMessage;
  preferences.flags = sl::PreferenceFlags::eDisableCLStateTracking
                    | sl::PreferenceFlags::eUseManualHooking
                    | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
  preferences.featuresToLoad = (dlss_frame_generation ? features.data() : dlss_only.data());
  preferences.numFeaturesToLoad = dlss_frame_generation ? 4u : 1u;
  preferences.engine = sl::EngineType::eUnreal;
  preferences.engineVersion = "4.27";
  preferences.projectId = "fd9e6032-68d0-43e5-a575-99b6ed530622";
  preferences.renderAPI = sl::RenderAPI::eD3D12;

  auto result = state.api.init(preferences, sl::kSDKVersion);
  if (result != sl::Result::eOk) {
    renodx::utils::log::e("fate-extra Streamline: slInit failed (", static_cast<uint32_t>(result), ").");
    return false;
  }
  state.initialized = true;

  auto* native_device = reinterpret_cast<ID3D12Device*>(device->get_native());
  result = state.api.set_d3d_device(native_device);
  if (result != sl::Result::eOk) {
    renodx::utils::log::e("fate-extra Streamline: slSetD3DDevice failed (", static_cast<uint32_t>(result), ").");
    return false;
  }

  auto luid = native_device->GetAdapterLuid();
  sl::AdapterInfo adapter = {};
  adapter.deviceLUID = reinterpret_cast<uint8_t*>(&luid);
  adapter.deviceLUIDSizeInBytes = sizeof(luid);
  result = state.api.is_feature_supported(sl::kFeatureDLSS, adapter);
  if (result != sl::Result::eOk) {
    renodx::utils::log::w("fate-extra Streamline: DLSS not supported on this adapter (", static_cast<uint32_t>(result), ").");
  } else {
    state.evaluate_feature = state.api.Resolve<PFun_slEvaluateFeature>("slEvaluateFeature");
    void* get_optimal_settings = nullptr;
    void* set_options = nullptr;
    if (state.api.get_feature_function(sl::kFeatureDLSS, "slDLSSGetOptimalSettings", get_optimal_settings) != sl::Result::eOk
        || state.api.get_feature_function(sl::kFeatureDLSS, "slDLSSSetOptions", set_options) != sl::Result::eOk
        || state.evaluate_feature == nullptr || get_optimal_settings == nullptr || set_options == nullptr) {
      renodx::utils::log::e("fate-extra Streamline: DLSS functions are unavailable.");
    } else {
      state.get_optimal_settings = reinterpret_cast<PFun_slDLSSGetOptimalSettings*>(get_optimal_settings);
      state.set_options = reinterpret_cast<PFun_slDLSSSetOptions*>(set_options);
      state.dlss_supported = true;
    }
  }

  if (dlss_frame_generation) {
    state.dlssg_supported = state.api.is_feature_supported(sl::kFeatureDLSS_G, adapter) == sl::Result::eOk
                            && state.api.ResolveDLSSG();
    state.latency_supported = state.api.ResolveLatency(true);
  } else {
    state.dlssg_supported = false;
    state.latency_supported = false;
  }

  if (state.dlss_supported || state.dlssg_supported) {
    void* proxy = native_device;
    result = state.api.upgrade_interface(&proxy);
    if (result == sl::Result::eOk && proxy != nullptr && proxy != native_device) {
      state.proxy_device = static_cast<ID3D12Device*>(proxy);
    } else {
      renodx::utils::log::e("fate-extra Streamline: device upgrade failed (", static_cast<uint32_t>(result), ").");
    }
  }

  return state.dlss_supported;
}

inline bool EvaluateDlss(ID3D12GraphicsCommandList* commands, uint32_t frame_index, const upscaling::EvaluateInputs& inputs) {
  if (!state.dlss_supported) return false;
  static bool logged_failure = false;
  const auto check = [&](const char* step, sl::Result result) {
    if (result == sl::Result::eOk) return true;
    if (!logged_failure) {
      logged_failure = true;
      renodx::utils::log::e("fate-extra Streamline: ", step, " failed (", static_cast<uint32_t>(result), ").");
    }
    return false;
  };
  const sl::ViewportHandle viewport = {0u};
  if (state.output_width != 0u && state.output_height != 0u
      && (state.output_width != inputs.output_width || state.output_height != inputs.output_height)) {
    state.api.free_resources(sl::kFeatureDLSS, viewport);
    state.mode_render_width = 0u;
    state.mode_render_height = 0u;
  }
  state.output_width = inputs.output_width;
  state.output_height = inputs.output_height;
  if (state.mode_render_width != inputs.render_width || state.mode_render_height != inputs.render_height) {
    constexpr std::array<sl::DLSSMode, 5> modes = {
        sl::DLSSMode::eDLAA,
        sl::DLSSMode::eMaxQuality,
        sl::DLSSMode::eBalanced,
        sl::DLSSMode::eMaxPerformance,
        sl::DLSSMode::eUltraPerformance,
    };
    bool matched = false;
    for (const auto mode : modes) {
      sl::DLSSOptions probe = {};
      probe.mode = mode;
      probe.outputWidth = inputs.output_width;
      probe.outputHeight = inputs.output_height;
      sl::DLSSOptimalSettings settings = {};
      if (state.get_optimal_settings(probe, settings) == sl::Result::eOk
          && settings.renderWidthMin <= inputs.render_width && inputs.render_width <= settings.renderWidthMax
          && settings.renderHeightMin <= inputs.render_height && inputs.render_height <= settings.renderHeightMax) {
        state.mode = mode;
        state.mode_render_width = inputs.render_width;
        state.mode_render_height = inputs.render_height;
        matched = true;
        break;
      }
    }
    if (!matched) {
      static bool logged_unsupported = false;
      if (!logged_unsupported) {
        logged_unsupported = true;
        renodx::utils::log::w("fate-extra Streamline: no DLSS mode accepts ", inputs.render_width, "x",
                              inputs.render_height, " -> ", inputs.output_width, "x", inputs.output_height, ".");
      }
      return false;
    }
  }

  constexpr std::array<sl::DLSSPreset, 6> presets = {
      sl::DLSSPreset::eDefault,
      sl::DLSSPreset::ePresetE,
      sl::DLSSPreset::ePresetF,
      sl::DLSSPreset::ePresetK,
      sl::DLSSPreset::ePresetL,
      sl::DLSSPreset::ePresetM,
  };
  const auto preset_index = !(options::dlss_preset > 0.f)
                                ? size_t{0u}
                                : (options::dlss_preset >= 5.f ? size_t{5u} : static_cast<size_t>(options::dlss_preset));
  const auto preset = presets[preset_index];
  sl::DLSSOptions dlss_options = {};
  dlss_options.mode = state.mode;
  dlss_options.outputWidth = inputs.output_width;
  dlss_options.outputHeight = inputs.output_height;
  dlss_options.preExposure = inputs.pre_exposure;
  dlss_options.colorBuffersHDR = sl::Boolean::eTrue;
  dlss_options.useAutoExposure = sl::Boolean::eTrue;
  dlss_options.dlaaPreset = preset;
  dlss_options.qualityPreset = preset;
  dlss_options.balancedPreset = preset;
  dlss_options.performancePreset = preset;
  dlss_options.ultraPerformancePreset = preset;
  dlss_options.ultraQualityPreset = preset;

  sl::FrameToken* token = nullptr;
  auto result = state.api.get_new_frame_token(token, &frame_index);
  if (!check("slGetNewFrameToken", result)) return false;
  result = state.set_options(viewport, dlss_options);
  if (!check("slDLSSSetOptions", result)) return false;

  if (inputs.camera != nullptr) {
    renodx::utils::dlss::temporal::FrameState camera = *inputs.camera;
    camera.reset = inputs.reset;
    result = renodx::utils::dlss::owned_streamline::SetFrameConstants(
        state.api, *token, viewport, camera);
  } else {
    result = sl::Result::eErrorInvalidParameter;
  }
  if (result != sl::Result::eOk) {
    sl::Constants constants = {};
    constants.jitterOffset = {inputs.jitter_x, inputs.jitter_y};
    constants.mvecScale = {1.f / static_cast<float>(inputs.render_width),
                           1.f / static_cast<float>(inputs.render_height)};
    constants.cameraNear = inputs.camera_near;
    constants.cameraFar = 1000000.f;
    constants.cameraFOV = inputs.camera_fov_vertical;
    constants.cameraAspectRatio = static_cast<float>(inputs.render_width)
                                / static_cast<float>(inputs.render_height);
    constants.depthInverted = sl::Boolean::eTrue;
    constants.cameraMotionIncluded = sl::Boolean::eTrue;
    constants.motionVectors3D = sl::Boolean::eFalse;
    constants.motionVectorsJittered = sl::Boolean::eFalse;
    constants.reset = inputs.reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    result = state.api.set_constants(constants, *token, viewport);
    if (!check("slSetConstants", result)) return false;
  }
  state.constants_frame = frame_index;

  sl::Resource color_resource = {
      sl::ResourceType::eTex2d, inputs.color, nullptr, nullptr,
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
  sl::Resource depth_resource = {
      sl::ResourceType::eTex2d, inputs.depth, nullptr, nullptr,
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
  sl::Resource motion_resource = {
      sl::ResourceType::eTex2d, inputs.motion, nullptr, nullptr,
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
  sl::Resource reactive_resource = {
      sl::ResourceType::eTex2d, inputs.reactive, nullptr, nullptr,
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
  sl::Resource output_resource = {
      sl::ResourceType::eTex2d, inputs.output, nullptr, nullptr,
      D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
  const sl::Extent render_extent = {0, 0, inputs.render_width, inputs.render_height};
  const sl::Extent output_extent = {0, 0, inputs.output_width, inputs.output_height};
  sl::ResourceTag color_tag = {
      &color_resource, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &render_extent};
  sl::ResourceTag depth_tag = {
      &depth_resource, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate, &render_extent};
  sl::ResourceTag motion_tag = {
      &motion_resource, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate, &render_extent};
  sl::ResourceTag reactive_tag = {
      &reactive_resource, sl::kBufferTypeBiasCurrentColorHint, sl::ResourceLifecycle::eValidUntilEvaluate, &render_extent};
  sl::ResourceTag output_tag = {
      &output_resource, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &output_extent};
  const sl::BaseStructure* evaluate_inputs[] = {&viewport, &depth_tag, &motion_tag, &color_tag, &output_tag, &reactive_tag};
  result = state.evaluate_feature(sl::kFeatureDLSS, *token, evaluate_inputs, (inputs.reactive != nullptr ? 6u : 5u),
                                  reinterpret_cast<sl::CommandBuffer*>(commands));
  if (!check("slEvaluateFeature", result)) return false;
  return true;
}

inline void Shutdown() {
  if (!state.initialized) return;
  if (state.dlss_supported) {
    state.api.free_resources(sl::kFeatureDLSS, {0u});
  }
  if (state.proxy_device != nullptr) {
    state.proxy_device->Release();
    state.proxy_device = nullptr;
  }
  state.api.shutdown();
  state.initialized = false;
  state.dlss_supported = false;
  state.dlssg_supported = false;
  state.latency_supported = false;
  state.device = nullptr;
  state.output_width = 0u;
  state.output_height = 0u;
  state.mode_render_width = 0u;
  state.mode_render_height = 0u;
  state.mode = sl::DLSSMode::eOff;
  state.constants_frame = UINT32_MAX;
}

}  // namespace fate_extra::streamline
