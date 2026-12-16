#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <shared_mutex>
#include <string>

#include <include/reshade.hpp>
#include <embed/opt_csm_mask.h>
#include <embed/opt_csm_upsample.h>

#include "../shared.h"
#include "./opt_report.hpp"

namespace falcom_opt::shadow_mask {

inline constexpr uint32_t SLOT_COUNT = 4u;
inline constexpr double EMA_ALPHA = 0.05;

inline float g_enabled_setting = 1.f;
inline std::atomic<bool> g_enabled{true};

inline void SyncEnabled() {
  g_enabled.store(g_enabled_setting >= 0.5f, std::memory_order_relaxed);
}

struct OptMaskParams {
  uint32_t full_w = 0u;
  uint32_t full_h = 0u;
  uint32_t half_w = 0u;
  uint32_t half_h = 0u;
  float shadow_base_softness = 0.f;
  float shadow_pcss_jitter_enabled = 0.f;
  float shadow_isfast_enabled = 0.f;
  float shadow_isfast_texture_loaded = 0.f;
  float shadow_isfast_spatial_scale = 1.f;
  float shadow_isfast_temporal_speed = 1.f;
  float shadow_isfast_seed_offset = 0.f;
  float cs_noise_frame = -1.f;
};

static_assert(sizeof(OptMaskParams) == 48u);

struct MaskResources {
  uint64_t device_native = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t half_width = 0u;
  uint32_t half_height = 0u;
  ID3D11ComputeShader* mask_cs = nullptr;
  ID3D11ComputeShader* upsample_cs = nullptr;
  ID3D11Buffer* cb_params = nullptr;
  ID3D11Texture2D* half_tex = nullptr;
  ID3D11ShaderResourceView* half_srv = nullptr;
  ID3D11UnorderedAccessView* half_uav = nullptr;
  ID3D11Texture2D* full_tex = nullptr;
  ID3D11ShaderResourceView* full_srv = nullptr;
  ID3D11UnorderedAccessView* full_uav = nullptr;
};

inline void ReleaseMaskResources(MaskResources& resources) {
  if (resources.full_uav != nullptr) resources.full_uav->Release();
  if (resources.full_srv != nullptr) resources.full_srv->Release();
  if (resources.full_tex != nullptr) resources.full_tex->Release();
  if (resources.half_uav != nullptr) resources.half_uav->Release();
  if (resources.half_srv != nullptr) resources.half_srv->Release();
  if (resources.half_tex != nullptr) resources.half_tex->Release();
  if (resources.cb_params != nullptr) resources.cb_params->Release();
  if (resources.upsample_cs != nullptr) resources.upsample_cs->Release();
  if (resources.mask_cs != nullptr) resources.mask_cs->Release();
  resources = MaskResources{};
}

struct TimestampSlot {
  ID3D11Query* disjoint = nullptr;
  ID3D11Query* start = nullptr;
  ID3D11Query* mask_end = nullptr;
  ID3D11Query* upsample_end = nullptr;
  bool pending = false;
};

struct ShadowMaskStats {
  double mask_last_ms = 0.0;
  double mask_avg_ms = 0.0;
  double upsample_last_ms = 0.0;
  double upsample_avg_ms = 0.0;
  uint64_t dispatches = 0u;
  uint64_t last_frame_dispatches = 0u;
  uint64_t disjoint_skipped = 0u;
  bool has_sample = false;
};

struct ShadowMaskState {
  mutable std::shared_mutex mutex;
  MaskResources resources;
  std::array<TimestampSlot, SLOT_COUNT> slots = {};
  uint32_t write_slot = 0u;
  bool queries_failed = false;
  ShadowMaskStats stats;
  uint64_t frame_dispatches = 0u;
};

inline ShadowMaskState g_state;

inline bool OnLightingDraw(reshade::api::command_list* cmd_list, ShaderInjectData* data) {
  if (data == nullptr) return false;
  data->opt_shadow_mask_bound = 0.f;
  if (!g_enabled.load(std::memory_order_relaxed) || cmd_list == nullptr) return false;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (ctx == nullptr) return false;

  ID3D11Buffer* scene_cb = nullptr;
  ctx->PSGetConstantBuffers(0u, 1u, &scene_cb);
  ID3D11ShaderResourceView* mrt_srv = nullptr;
  ctx->PSGetShaderResources(1u, 1u, &mrt_srv);
  ID3D11ShaderResourceView* depth_srv = nullptr;
  ctx->PSGetShaderResources(3u, 1u, &depth_srv);
  ID3D11ShaderResourceView* shadow_srv = nullptr;
  ctx->PSGetShaderResources(16u, 1u, &shadow_srv);
  ID3D11ShaderResourceView* isfast_srv = nullptr;
  ctx->PSGetShaderResources(24u, 1u, &isfast_srv);
  ID3D11SamplerState* point_sampler = nullptr;
  ID3D11SamplerState* mirror_sampler = nullptr;
  ID3D11SamplerState* shadow_sampler = nullptr;
  ctx->PSGetSamplers(0u, 1u, &point_sampler);
  ctx->PSGetSamplers(12u, 1u, &mirror_sampler);
  ctx->PSGetSamplers(13u, 1u, &shadow_sampler);
  UINT viewport_count = 1u;
  D3D11_VIEWPORT viewport = {};
  ctx->RSGetViewports(&viewport_count, &viewport);
  const auto release_ps = [&]() {
    if (scene_cb != nullptr) scene_cb->Release();
    if (mrt_srv != nullptr) mrt_srv->Release();
    if (depth_srv != nullptr) depth_srv->Release();
    if (shadow_srv != nullptr) shadow_srv->Release();
    if (isfast_srv != nullptr) isfast_srv->Release();
    if (point_sampler != nullptr) point_sampler->Release();
    if (mirror_sampler != nullptr) mirror_sampler->Release();
    if (shadow_sampler != nullptr) shadow_sampler->Release();
  };
  if (scene_cb == nullptr || mrt_srv == nullptr || depth_srv == nullptr || shadow_srv == nullptr
      || point_sampler == nullptr || mirror_sampler == nullptr || shadow_sampler == nullptr
      || viewport_count == 0u || viewport.Width < 1.f || viewport.Height < 1.f) {
    release_ps();
    return false;
  }

  const uint32_t width = static_cast<uint32_t>(viewport.Width);
  const uint32_t height = static_cast<uint32_t>(viewport.Height);
  const uint32_t half_width = (width + 1u) / 2u;
  const uint32_t half_height = (height + 1u) / 2u;
  const uint64_t device_native = device->get_native();
  auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device_native));  // NOLINT(performance-no-int-to-ptr)
  if (native_device == nullptr) {
    release_ps();
    return false;
  }

  MaskResources local{};
  bool resources_match = false;
  {
    const std::shared_lock lock(g_state.mutex);
    const auto& resources = g_state.resources;
    if (resources.device_native == device_native && resources.width == width && resources.height == height
        && resources.mask_cs != nullptr && resources.upsample_cs != nullptr && resources.cb_params != nullptr
        && resources.half_tex != nullptr && resources.half_srv != nullptr && resources.half_uav != nullptr
        && resources.full_tex != nullptr && resources.full_srv != nullptr && resources.full_uav != nullptr) {
      local = resources;
      resources_match = true;
    }
  }
  if (!resources_match) {
    MaskResources old{};
    {
      const std::unique_lock lock(g_state.mutex);
      old = g_state.resources;
      g_state.resources = MaskResources{};
    }
    ReleaseMaskResources(old);

    MaskResources created{};
    created.device_native = device_native;
    created.width = width;
    created.height = height;
    created.half_width = half_width;
    created.half_height = half_height;
    bool created_ok = SUCCEEDED(native_device->CreateComputeShader(
        __opt_csm_mask.data(), __opt_csm_mask.size(), nullptr, &created.mask_cs));
    if (created_ok) {
      created_ok = SUCCEEDED(native_device->CreateComputeShader(
          __opt_csm_upsample.data(), __opt_csm_upsample.size(), nullptr, &created.upsample_cs));
    }
    if (created_ok) {
      D3D11_BUFFER_DESC cb_desc = {};
      cb_desc.ByteWidth = static_cast<UINT>(sizeof(OptMaskParams));
      cb_desc.Usage = D3D11_USAGE_DYNAMIC;
      cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      cb_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      created_ok = SUCCEEDED(native_device->CreateBuffer(&cb_desc, nullptr, &created.cb_params));
    }
    const auto create_mask_texture = [native_device](uint32_t w, uint32_t h, ID3D11Texture2D** texture,
                                                     ID3D11ShaderResourceView** srv,
                                                     ID3D11UnorderedAccessView** uav) {
      D3D11_TEXTURE2D_DESC texture_desc = {};
      texture_desc.Width = w;
      texture_desc.Height = h;
      texture_desc.MipLevels = 1u;
      texture_desc.ArraySize = 1u;
      texture_desc.Format = DXGI_FORMAT_R8_UNORM;
      texture_desc.SampleDesc.Count = 1u;
      texture_desc.Usage = D3D11_USAGE_DEFAULT;
      texture_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      if (FAILED(native_device->CreateTexture2D(&texture_desc, nullptr, texture))) return false;
      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
      srv_desc.Format = DXGI_FORMAT_R8_UNORM;
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      srv_desc.Texture2D.MipLevels = 1u;
      if (FAILED(native_device->CreateShaderResourceView(*texture, &srv_desc, srv))) return false;
      D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
      uav_desc.Format = DXGI_FORMAT_R8_UNORM;
      uav_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
      return SUCCEEDED(native_device->CreateUnorderedAccessView(*texture, &uav_desc, uav));
    };
    if (created_ok) {
      created_ok = create_mask_texture(half_width, half_height, &created.half_tex, &created.half_srv,
                                       &created.half_uav);
    }
    if (created_ok) {
      created_ok = create_mask_texture(width, height, &created.full_tex, &created.full_srv, &created.full_uav);
    }
    if (!created_ok) {
      ReleaseMaskResources(created);
      release_ps();
      return false;
    }
    {
      const std::unique_lock lock(g_state.mutex);
      g_state.resources = created;
    }
    local = created;
  }

  const OptMaskParams params = {
      .full_w = width,
      .full_h = height,
      .half_w = half_width,
      .half_h = half_height,
      .shadow_base_softness = data->shadow_base_softness,
      .shadow_pcss_jitter_enabled = data->shadow_pcss_jitter_enabled,
      .shadow_isfast_enabled = data->shadow_isfast_enabled,
      .shadow_isfast_texture_loaded = (isfast_srv != nullptr) ? data->shadow_isfast_texture_loaded : 0.f,
      .shadow_isfast_spatial_scale = data->shadow_isfast_spatial_scale,
      .shadow_isfast_temporal_speed = data->shadow_isfast_temporal_speed,
      .shadow_isfast_seed_offset = data->shadow_isfast_seed_offset,
      .cs_noise_frame = data->cs_noise_frame,
  };
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (FAILED(ctx->Map(local.cb_params, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) || mapped.pData == nullptr) {
    release_ps();
    return false;
  }
  std::memcpy(mapped.pData, &params, sizeof(params));
  ctx->Unmap(local.cb_params, 0u);

  const bool diag = falcom_opt::g_diag_enabled.load(std::memory_order_relaxed);
  uint32_t timing_slot = SLOT_COUNT;
  ID3D11Query* timing_disjoint = nullptr;
  ID3D11Query* timing_start = nullptr;
  ID3D11Query* timing_mask_end = nullptr;
  ID3D11Query* timing_upsample_end = nullptr;
  if (diag) {
    uint32_t candidate = 0u;
    bool timing_available = false;
    bool need_create = false;
    {
      const std::shared_lock lock(g_state.mutex);
      if (!g_state.queries_failed) {
        candidate = g_state.write_slot;
        const auto& slot = g_state.slots[candidate];
        if (!slot.pending) {
          if (slot.disjoint != nullptr && slot.start != nullptr && slot.mask_end != nullptr
              && slot.upsample_end != nullptr) {
            timing_slot = candidate;
            timing_disjoint = slot.disjoint;
            timing_start = slot.start;
            timing_mask_end = slot.mask_end;
            timing_upsample_end = slot.upsample_end;
            timing_available = true;
          } else {
            need_create = true;
          }
        }
      }
    }
    if (need_create) {
      const D3D11_QUERY_DESC disjoint_desc = {
          .Query = D3D11_QUERY_TIMESTAMP_DISJOINT,
          .MiscFlags = 0u,
      };
      const D3D11_QUERY_DESC timestamp_desc = {
          .Query = D3D11_QUERY_TIMESTAMP,
          .MiscFlags = 0u,
      };
      ID3D11Query* created_queries[4] = {};
      bool created_ok = SUCCEEDED(native_device->CreateQuery(&disjoint_desc, &created_queries[0]));
      if (created_ok) created_ok = SUCCEEDED(native_device->CreateQuery(&timestamp_desc, &created_queries[1]));
      if (created_ok) created_ok = SUCCEEDED(native_device->CreateQuery(&timestamp_desc, &created_queries[2]));
      if (created_ok) created_ok = SUCCEEDED(native_device->CreateQuery(&timestamp_desc, &created_queries[3]));
      bool stored = false;
      if (created_ok) {
        const std::unique_lock lock(g_state.mutex);
        auto& slot = g_state.slots[candidate];
        if (!slot.pending && slot.disjoint == nullptr && g_state.write_slot == candidate) {
          slot.disjoint = created_queries[0];
          slot.start = created_queries[1];
          slot.mask_end = created_queries[2];
          slot.upsample_end = created_queries[3];
          timing_slot = candidate;
          timing_disjoint = created_queries[0];
          timing_start = created_queries[1];
          timing_mask_end = created_queries[2];
          timing_upsample_end = created_queries[3];
          timing_available = true;
          stored = true;
        }
      }
      if (!stored) {
        for (auto* query : created_queries) {
          if (query != nullptr) query->Release();
        }
        if (!created_ok) {
          const std::unique_lock lock(g_state.mutex);
          g_state.queries_failed = true;
        }
      }
    }
    if (!timing_available) {
      timing_slot = SLOT_COUNT;
      timing_disjoint = nullptr;
      timing_start = nullptr;
      timing_mask_end = nullptr;
      timing_upsample_end = nullptr;
    }
  }

  ID3D11ComputeShader* prev_cs = nullptr;
  ctx->CSGetShader(&prev_cs, nullptr, nullptr);
  ID3D11ShaderResourceView* prev_srvs[3] = {};
  ctx->CSGetShaderResources(0u, 3u, prev_srvs);
  ID3D11UnorderedAccessView* prev_uav = nullptr;
  ctx->CSGetUnorderedAccessViews(0u, 1u, &prev_uav);
  ID3D11Buffer* prev_cbs[2] = {};
  ctx->CSGetConstantBuffers(0u, 2u, prev_cbs);
  ID3D11Buffer* prev_cb13 = nullptr;
  ctx->CSGetConstantBuffers(13u, 1u, &prev_cb13);
  ID3D11SamplerState* prev_samplers[3] = {};
  ctx->CSGetSamplers(0u, 3u, prev_samplers);

  if (timing_slot < SLOT_COUNT) {
    ctx->Begin(timing_disjoint);
    ctx->End(timing_start);
  }

  ctx->CSSetShader(local.mask_cs, nullptr, 0u);
  ID3D11ShaderResourceView* mask_srvs[3] = {depth_srv, shadow_srv, isfast_srv};
  ctx->CSSetShaderResources(0u, 3u, mask_srvs);
  ID3D11SamplerState* cs_samplers[3] = {point_sampler, mirror_sampler, shadow_sampler};
  ctx->CSSetSamplers(0u, 3u, cs_samplers);
  ID3D11Buffer* cs_cbs[2] = {scene_cb, local.cb_params};
  ctx->CSSetConstantBuffers(0u, 2u, cs_cbs);
  ID3D11UnorderedAccessView* mask_uav = local.half_uav;
  ctx->CSSetUnorderedAccessViews(0u, 1u, &mask_uav, nullptr);
  ctx->Dispatch((half_width + 7u) / 8u, (half_height + 7u) / 8u, 1u);
  ID3D11UnorderedAccessView* null_uav = nullptr;
  ctx->CSSetUnorderedAccessViews(0u, 1u, &null_uav, nullptr);
  if (timing_slot < SLOT_COUNT) ctx->End(timing_mask_end);

  ctx->CSSetShader(local.upsample_cs, nullptr, 0u);
  ID3D11ShaderResourceView* upsample_srvs[3] = {local.half_srv, depth_srv, mrt_srv};
  ctx->CSSetShaderResources(0u, 3u, upsample_srvs);
  ID3D11UnorderedAccessView* full_uav = local.full_uav;
  ctx->CSSetUnorderedAccessViews(0u, 1u, &full_uav, nullptr);
  ctx->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
  ctx->CSSetUnorderedAccessViews(0u, 1u, &null_uav, nullptr);
  ID3D11ShaderResourceView* null_srvs[3] = {nullptr, nullptr, nullptr};
  ctx->CSSetShaderResources(0u, 3u, null_srvs);
  if (timing_slot < SLOT_COUNT) {
    ctx->End(timing_upsample_end);
    ctx->End(timing_disjoint);
  }

  ctx->CSSetConstantBuffers(0u, 2u, prev_cbs);
  ctx->CSSetConstantBuffers(13u, 1u, &prev_cb13);
  ctx->CSSetShaderResources(0u, 3u, prev_srvs);
  ctx->CSSetUnorderedAccessViews(0u, 1u, &prev_uav, nullptr);
  ctx->CSSetSamplers(0u, 3u, prev_samplers);
  ctx->CSSetShader(prev_cs, nullptr, 0u);
  if (prev_cs != nullptr) prev_cs->Release();
  for (auto* srv : prev_srvs) {
    if (srv != nullptr) srv->Release();
  }
  if (prev_uav != nullptr) prev_uav->Release();
  for (auto* cb : prev_cbs) {
    if (cb != nullptr) cb->Release();
  }
  if (prev_cb13 != nullptr) prev_cb13->Release();
  for (auto* sampler : prev_samplers) {
    if (sampler != nullptr) sampler->Release();
  }

  ctx->PSSetShaderResources(54u, 1u, &local.full_srv);
  data->opt_shadow_mask_bound = 1.f;
  {
    const std::unique_lock lock(g_state.mutex);
    g_state.stats.dispatches += 1u;
    g_state.frame_dispatches += 1u;
    if (timing_slot < SLOT_COUNT && !g_state.slots[timing_slot].pending) {
      g_state.slots[timing_slot].pending = true;
      g_state.write_slot = (timing_slot + 1u) % SLOT_COUNT;
    }
  }
  release_ps();
  return true;
}

inline void OnLightingDrawn(reshade::api::command_list* cmd_list, ShaderInjectData* data) {
  if (cmd_list != nullptr) {
    auto* device = cmd_list->get_device();
    if (device != nullptr && device->get_api() == reshade::api::device_api::d3d11) {
      auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
      if (ctx != nullptr) {
        ID3D11ShaderResourceView* null_srv = nullptr;
        ctx->PSSetShaderResources(54u, 1u, &null_srv);
      }
    }
  }
  if (data != nullptr) data->opt_shadow_mask_bound = 0.f;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  SyncEnabled();
  if (queue == nullptr) return;
  auto* device = queue->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* immediate = queue->get_immediate_command_list();
  if (immediate == nullptr) return;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (ctx == nullptr) return;
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;

  std::array<TimestampSlot, SLOT_COUNT> slots = {};
  {
    const std::shared_lock lock(g_state.mutex);
    slots = g_state.slots;
  }
  for (uint32_t index = 0u; index < SLOT_COUNT; ++index) {
    const auto& slot = slots[index];
    if (!slot.pending || slot.disjoint == nullptr) continue;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint_data = {};
    const HRESULT disjoint_result = ctx->GetData(slot.disjoint, &disjoint_data, sizeof(disjoint_data),
                                                 D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (disjoint_result == S_FALSE) continue;
    bool valid = false;
    double mask_ms = 0.0;
    double upsample_ms = 0.0;
    if (disjoint_result == S_OK && disjoint_data.Disjoint == FALSE && disjoint_data.Frequency > 0u
        && slot.start != nullptr && slot.mask_end != nullptr && slot.upsample_end != nullptr) {
      UINT64 start_ts = 0u;
      UINT64 mask_end_ts = 0u;
      UINT64 upsample_end_ts = 0u;
      if (ctx->GetData(slot.start, &start_ts, sizeof(start_ts), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
          && ctx->GetData(slot.mask_end, &mask_end_ts, sizeof(mask_end_ts),
                          D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
          && ctx->GetData(slot.upsample_end, &upsample_end_ts, sizeof(upsample_end_ts),
                          D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
          && mask_end_ts >= start_ts && upsample_end_ts >= mask_end_ts) {
        mask_ms = static_cast<double>(mask_end_ts - start_ts) * 1000.0
            / static_cast<double>(disjoint_data.Frequency);
        upsample_ms = static_cast<double>(upsample_end_ts - mask_end_ts) * 1000.0
            / static_cast<double>(disjoint_data.Frequency);
        valid = true;
      }
    }
    const std::unique_lock lock(g_state.mutex);
    if (!g_state.slots[index].pending) continue;
    g_state.slots[index].pending = false;
    if (valid) {
      auto& stats = g_state.stats;
      stats.mask_last_ms = mask_ms;
      stats.upsample_last_ms = upsample_ms;
      if (stats.has_sample) {
        stats.mask_avg_ms = stats.mask_avg_ms * (1.0 - EMA_ALPHA) + mask_ms * EMA_ALPHA;
        stats.upsample_avg_ms = stats.upsample_avg_ms * (1.0 - EMA_ALPHA) + upsample_ms * EMA_ALPHA;
      } else {
        stats.mask_avg_ms = mask_ms;
        stats.upsample_avg_ms = upsample_ms;
        stats.has_sample = true;
      }
    } else {
      g_state.stats.disjoint_skipped += 1u;
    }
  }

  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t half_width = 0u;
  uint32_t half_height = 0u;
  ShadowMaskStats stats;
  {
    const std::unique_lock lock(g_state.mutex);
    g_state.stats.last_frame_dispatches = g_state.frame_dispatches;
    g_state.frame_dispatches = 0u;
    width = g_state.resources.width;
    height = g_state.resources.height;
    half_width = g_state.resources.half_width;
    half_height = g_state.resources.half_height;
    stats = g_state.stats;
  }
  const bool enabled = g_enabled.load(std::memory_order_relaxed);
  const std::string section = std::format(
      "[shadow_mask]\n"
      "shadow_mask: {} | resolution={}x{} half={}x{} | dispatches={} last_frame={}\n"
      "csm_mask_gpu_ms: last={:.3f} avg={:.3f}\n"
      "csm_upsample_gpu_ms: last={:.3f} avg={:.3f}\n"
      "disjoint_skipped: {}",
      (enabled ? "on" : "off"), width, height, half_width, half_height, stats.dispatches,
      stats.last_frame_dispatches, stats.mask_last_ms, stats.mask_avg_ms, stats.upsample_last_ms,
      stats.upsample_avg_ms, stats.disjoint_skipped);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.shadow_mask_section = section;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  MaskResources resources{};
  std::array<TimestampSlot, SLOT_COUNT> slots = {};
  {
    const std::unique_lock lock(g_state.mutex);
    resources = g_state.resources;
    g_state.resources = MaskResources{};
    slots = g_state.slots;
    for (auto& slot : g_state.slots) slot = TimestampSlot{};
    g_state.write_slot = 0u;
    g_state.queries_failed = false;
    g_state.stats = ShadowMaskStats{};
    g_state.frame_dispatches = 0u;
  }
  ReleaseMaskResources(resources);
  for (auto& slot : slots) {
    if (slot.disjoint != nullptr) slot.disjoint->Release();
    if (slot.start != nullptr) slot.start->Release();
    if (slot.mask_end != nullptr) slot.mask_end->Release();
    if (slot.upsample_end != nullptr) slot.upsample_end->Release();
  }
}

}  // namespace falcom_opt::shadow_mask
