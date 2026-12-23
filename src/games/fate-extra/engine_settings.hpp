#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "./named_variable.hpp"
#include "./options.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>

#include "./tracy_zones.hpp"
#endif

namespace fate_extra::engine_settings {

using Kind = named_variable::Kind;

enum class Group : uint8_t {
  LOADING,
  TEXTURE_STREAMING,
  MEMORY_CLEANUP,
  SHADER_PRECOMPILE,
  FILE_READING,
  CPU_GPU,
  MOTION_BLUR,
  SKY,
  SCENE_COLOR,
};

struct Setting {
  const char* name = nullptr;
  Kind kind = Kind::FLOAT;
  uint32_t value = 0u;
  Group group = Group::LOADING;
  bool only_high_effects_quality = false;
};

inline constexpr uint32_t FloatBits(float value) {
  return std::bit_cast<uint32_t>(value);
}

inline constexpr std::array<Setting, 50> SETTINGS = {{
    {.name = "s.AsyncLoadingTimeLimit",
     .kind = Kind::FLOAT,
     .value = FloatBits(2.5f),
     .group = Group::LOADING},
    {.name = "s.AsyncLoadingUseFullTimeLimit",
     .kind = Kind::INTEGER,
     .value = 0u,
     .group = Group::LOADING},
    {.name = "s.LevelStreamingActorsUpdateTimeLimit",
     .kind = Kind::FLOAT,
     .value = FloatBits(2.f),
     .group = Group::LOADING},
    {.name = "s.PriorityLevelStreamingActorsUpdateExtraTime",
     .kind = Kind::FLOAT,
     .value = FloatBits(0.5f),
     .group = Group::LOADING},
    {.name = "s.PriorityAsyncLoadingExtraTime",
     .kind = Kind::FLOAT,
     .value = FloatBits(1.f),
     .group = Group::LOADING},
    {.name = "s.UnregisterComponentsTimeLimit",
     .kind = Kind::FLOAT,
     .value = FloatBits(1.5f),
     .group = Group::LOADING},
    {.name = "s.LevelStreamingComponentsRegistrationGranularity",
     .kind = Kind::INTEGER,
     .value = 8u,
     .group = Group::LOADING},
    {.name = "s.LevelStreamingComponentsUnregistrationGranularity",
     .kind = Kind::INTEGER,
     .value = 4u,
     .group = Group::LOADING},
    {.name = "s.MaxReadyRequestsToStallMB",
     .kind = Kind::INTEGER,
     .value = 400u,
     .group = Group::LOADING},
    {.name = "s.MaxLevelRequestsAtOnceWhileInMatch",
     .kind = Kind::INTEGER,
     .value = 2u,
     .group = Group::LOADING},
    {.name = "s.ProcessPrestreamingRequests",
     .kind = Kind::INTEGER,
     .value = 1u,
     .group = Group::LOADING},
    {.name = "s.MaxPrecacheRequestsInFlight",
     .kind = Kind::INTEGER,
     .value = 3u,
     .group = Group::LOADING},
    {.name = "r.Streaming.MaxNumTexturesToStreamPerFrame",
     .kind = Kind::INTEGER,
     .value = 25u,
     .group = Group::TEXTURE_STREAMING},
    {.name = "r.Streaming.AmortizeCPUToGPUCopy",
     .kind = Kind::INTEGER,
     .value = 1u,
     .group = Group::TEXTURE_STREAMING},
    {.name = "r.Streaming.LimitPoolSizeToVRAM",
     .kind = Kind::INTEGER,
     .value = 1u,
     .group = Group::TEXTURE_STREAMING},
    {.name = "r.Streaming.NumStaticComponentsProcessedPerFrame",
     .kind = Kind::INTEGER,
     .value = 25u,
     .group = Group::TEXTURE_STREAMING},
    {.name = "r.Streaming.AllowParallelStreamingRenderAssets",
     .kind = Kind::INTEGER,
     .value = 0u,
     .group = Group::TEXTURE_STREAMING},
    {.name = "gc.TimeBetweenPurgingPendingKillObjects",
     .kind = Kind::FLOAT,
     .value = FloatBits(61.1f),
     .group = Group::MEMORY_CLEANUP},
    {.name = "gc.IncrementalGCTimePerFrame",
     .kind = Kind::FLOAT,
     .value = FloatBits(0.002f),
     .group = Group::MEMORY_CLEANUP},
    {.name = "gc.NumRetriesBeforeForcingGC",
     .kind = Kind::INTEGER,
     .value = 1u,
     .group = Group::MEMORY_CLEANUP},
    {.name = "gc.LowMemory.IncrementalGCTimePerFrame",
     .kind = Kind::FLOAT,
     .value = FloatBits(0.002f),
     .group = Group::MEMORY_CLEANUP},
    {.name = "gc.LowMemory.MemoryThresholdMB",
     .kind = Kind::FLOAT,
     .value = FloatBits(300.f),
     .group = Group::MEMORY_CLEANUP},
    {.name = "gc.LowMemory.TimeBetweenPurgingPendingKillObjects",
     .kind = Kind::FLOAT,
     .value = FloatBits(15.1f),
     .group = Group::MEMORY_CLEANUP},
    {.name = "gc.MinDesiredObjectsPerSubTask",
     .kind = Kind::INTEGER,
     .value = 16u,
     .group = Group::MEMORY_CLEANUP},
    {.name = "gc.MinGCClusterSize",
     .kind = Kind::INTEGER,
     .value = 5u,
     .group = Group::MEMORY_CLEANUP},
    {.name = "r.ShaderPipelineCache.BatchSize",
     .kind = Kind::INTEGER,
     .value = 10u,
     .group = Group::SHADER_PRECOMPILE},
    {.name = "r.ShaderPipelineCache.BatchTime",
     .kind = Kind::FLOAT,
     .value = FloatBits(4.f),
     .group = Group::SHADER_PRECOMPILE},
    {.name = "r.ShaderPipelineCache.BackgroundBatchSize",
     .kind = Kind::INTEGER,
     .value = 2u,
     .group = Group::SHADER_PRECOMPILE},
    {.name = "r.ShaderPipelineCache.BackgroundBatchTime",
     .kind = Kind::FLOAT,
     .value = FloatBits(1.f),
     .group = Group::SHADER_PRECOMPILE},
    {.name = "r.ShaderPipelineCache.PrecompileBatchTime",
     .kind = Kind::FLOAT,
     .value = FloatBits(10.f),
     .group = Group::SHADER_PRECOMPILE},
    {.name = "pakcache.MaxRequestsToLowerLevel",
     .kind = Kind::INTEGER,
     .value = 4u,
     .group = Group::FILE_READING},
    {.name = "pakcache.MaxRequestSizeToLowerLevellKB",
     .kind = Kind::INTEGER,
     .value = 4096u,
     .group = Group::FILE_READING},
    {.name = "pakcache.MaxBlockMemory",
     .kind = Kind::INTEGER,
     .value = 512u,
     .group = Group::FILE_READING},
    {.name = "pakcache.UseNewTrim",
     .kind = Kind::INTEGER,
     .value = 1u,
     .group = Group::FILE_READING},
    {.name = "pakcache.NumUnreferencedBlocksToCache",
     .kind = Kind::INTEGER,
     .value = 20u,
     .group = Group::FILE_READING},
    {.name = "a.ForceParallelAnimUpdate",
     .kind = Kind::INTEGER,
     .value = 1u,
     .group = Group::CPU_GPU},
    {.name = "r.DownsampledOcclusionQueries",
     .kind = Kind::INTEGER,
     .value = 1u,
     .group = Group::CPU_GPU},
    {.name = "D3D12.MaxCommandsPerCommandList",
     .kind = Kind::INTEGER,
     .value = 20000u,
     .group = Group::CPU_GPU},
    {.name = "r.SkinCache.SceneMemoryLimitInMB",
     .kind = Kind::FLOAT,
     .value = FloatBits(256.f),
     .group = Group::CPU_GPU},
    {.name = "r.Shadow.RadiusThreshold",
     .kind = Kind::FLOAT,
     .value = FloatBits(0.01f),
     .group = Group::CPU_GPU},
    {.name = "r.ParallelShadowsNonWholeScene",
     .kind = Kind::INTEGER,
     .value = 1u,
     .group = Group::CPU_GPU},
    {.name = "r.MotionBlur.Max",
     .kind = Kind::FLOAT,
     .value = FloatBits(3.f),
     .group = Group::MOTION_BLUR},
    {.name = "r.MotionBlurSeparable",
     .kind = Kind::INTEGER,
     .value = 1u,
     .group = Group::MOTION_BLUR},
    {.name = "r.MotionBlurScatter",
     .kind = Kind::INTEGER,
     .value = 0u,
     .group = Group::MOTION_BLUR},
    {.name = "r.MotionBlur.TargetFPS",
     .kind = Kind::INTEGER,
     .value = 0u,
     .group = Group::MOTION_BLUR},
    {.name = "r.SkyAtmosphere.SampleCountMin",
     .kind = Kind::FLOAT,
     .value = FloatBits(8.f),
     .group = Group::SKY},
    {.name = "r.SkyAtmosphere.DistanceToSampleCountMax",
     .kind = Kind::FLOAT,
     .value = FloatBits(25.f),
     .group = Group::SKY},
    {.name = "r.SkyAtmosphere.FastSkyLUT",
     .kind = Kind::INTEGER,
     .value = 0u,
     .group = Group::SKY,
     .only_high_effects_quality = true},
    {.name = "r.SkyAtmosphere.AerialPerspectiveLUT.FastApplyOnOpaque",
     .kind = Kind::INTEGER,
     .value = 0u,
     .group = Group::SKY,
     .only_high_effects_quality = true},
    {.name = "r.SceneColorFormat",
     .kind = Kind::INTEGER,
     .value = 4u,
     .group = Group::SCENE_COLOR},
}};

struct State {
  reshade::api::device* device = nullptr;
  std::array<named_variable::Result, SETTINGS.size()> variables = {};
  named_variable::Result effects_quality = {};
  uint32_t found_count = 0u;
  bool installed = false;
};
inline State state;

inline void ApplyAll() {
  int32_t effects_quality = -1;
  if (state.effects_quality.count != 0u && state.effects_quality.values[0].address != nullptr) {
    effects_quality = std::bit_cast<int32_t>(
        std::atomic_ref<uint32_t>(*state.effects_quality.values[0].address)
            .load(std::memory_order_relaxed));
  }
  for (std::size_t index = 0u; index < SETTINGS.size(); ++index) {
    named_variable::Result& variable = state.variables[index];
    if (variable.count == 0u) continue;
    bool enabled = false;
    switch (SETTINGS[index].group) {
      case Group::LOADING:
        enabled = options::loading_settings != 0.f;
        break;
      case Group::TEXTURE_STREAMING:
        enabled = options::texture_streaming_settings != 0.f;
        break;
      case Group::MEMORY_CLEANUP:
        enabled = options::memory_cleanup_settings != 0.f;
        break;
      case Group::SHADER_PRECOMPILE:
        enabled = options::shader_precompile_settings != 0.f;
        break;
      case Group::FILE_READING:
        enabled = options::file_reading_settings != 0.f;
        break;
      case Group::CPU_GPU:
        enabled = options::cpu_gpu_settings != 0.f;
        break;
      case Group::MOTION_BLUR:
        enabled = options::motion_blur_settings != 0.f;
        break;
      case Group::SKY:
        enabled = options::sky_settings != 0.f;
        break;
      case Group::SCENE_COLOR:
        enabled = options::scene_color_settings != 0.f;
        break;
    }
    if (SETTINGS[index].only_high_effects_quality && effects_quality < 3) {
      enabled = false;
    }
    if (!enabled) {
      for (uint8_t slot = 0u; slot < variable.count; ++slot) {
        named_variable::Restore(variable.values[slot]);
      }
      continue;
    }
#ifdef FATE_EXTRA_TRACY
    uint32_t previous = 0u;
    bool changed = false;
    for (uint8_t slot = 0u; slot < variable.count; ++slot) {
      uint32_t old_value = 0u;
      if (!named_variable::Apply(variable.values[slot], SETTINGS[index].value, &old_value)) continue;
      if (!changed) previous = old_value;
      changed = true;
    }
    if (changed && TracyIsConnected) {
      if (SETTINGS[index].kind == Kind::FLOAT) {
        const auto message = std::format(
            "Engine setting: {} {} -> {}", SETTINGS[index].name,
            std::bit_cast<float>(previous), std::bit_cast<float>(SETTINGS[index].value));
        TracyMessage(message.data(), message.size());
      } else {
        const auto message = std::format(
            "Engine setting: {} {} -> {}", SETTINGS[index].name,
            std::bit_cast<int32_t>(previous), std::bit_cast<int32_t>(SETTINGS[index].value));
        TracyMessage(message.data(), message.size());
      }
    }
#else
    for (uint8_t slot = 0u; slot < variable.count; ++slot) {
      named_variable::Apply(variable.values[slot], SETTINGS[index].value, nullptr);
    }
#endif
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    std::array<named_variable::Request, SETTINGS.size() + 1> requests = {};
    for (std::size_t index = 0u; index < SETTINGS.size(); ++index) {
      requests[index] = {.name = SETTINGS[index].name, .kind = SETTINGS[index].kind};
    }
    requests[SETTINGS.size()] = {.name = "sg.EffectsQuality", .kind = Kind::INTEGER};
    std::array<named_variable::Result, SETTINGS.size() + 1> results = {};
    named_variable::Scan(requests, results);
    for (std::size_t index = 0u; index < SETTINGS.size(); ++index) {
      state.variables[index] = results[index];
    }
    state.effects_quality = results[SETTINGS.size()];
    if (state.effects_quality.reason != nullptr) {
      for (std::size_t index = 0u; index < SETTINGS.size(); ++index) {
        if (!SETTINGS[index].only_high_effects_quality) continue;
        state.variables[index] = {.reason = "effects quality not found"};
      }
    }
    uint32_t failed_count = 0u;
    for (std::size_t index = 0u; index < SETTINGS.size(); ++index) {
      if (state.variables[index].reason == nullptr) {
        ++state.found_count;
      } else {
        ++failed_count;
      }
    }
    if (failed_count > 0u) {
      std::string warning = "fate-extra engine_settings: ";
      warning += std::to_string(failed_count);
      warning += " of ";
      warning += std::to_string(SETTINGS.size());
      warning += " settings left unchanged: ";
      bool first = true;
      for (std::size_t index = 0u; index < SETTINGS.size(); ++index) {
        if (state.variables[index].reason == nullptr) continue;
        if (!first) warning += ", ";
        first = false;
        warning += SETTINGS[index].name;
        warning += " (";
        warning += state.variables[index].reason;
        warning += ")";
      }
      renodx::utils::log::w(warning);
    }
  }

  if (state.found_count == 0u) return;
  state.device = device;
  state.installed = true;
  ApplyAll();
}

inline void OnGameTick() {
  if (!state.installed) return;
  ApplyAll();
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  for (named_variable::Result& variable : state.variables) {
    for (uint8_t slot = 0u; slot < variable.count; ++slot) {
      named_variable::Restore(variable.values[slot]);
    }
  }
  // The name scan runs once per process, so keep the variables for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::engine_settings
