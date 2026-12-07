#pragma once

// WRV M1 backend: owns every WRV D3D11 texture, UAV/SRV, pipeline and CPU cache.
//
// Lifecycle: resources are created lazily on the first observed draw of an active frame and released the moment
// WRV Quality returns to Off (or on device destruction). World-space clipmap resources outlive screen-space ones; a
// change in the internal depth size only recreates wrv_radiance / wrv_debug_tex.
//
// Rules this file obeys:
//   - no mutex is held across a D3D11, ReShade or Win32 call (there are no locks on the render-thread path at all);
//   - Map always uses D3D11_MAP_FLAG_DO_NOT_WAIT and GetData always uses D3D11_ASYNC_GETDATA_DONOTFLUSH;
//   - nothing is ever sized from the swapchain or resolutionScaling_g; screen resources come from the lighting draw's
//     depth SRV dimensions;
//   - tier Off releases 100% of WRV GPU objects.
//
// Static capture is modeled on extended_shadows_diag.hpp: the admission rules are the shared OnInitPipeline
// classification, the cache keys mirror ComputeStaticDirectBaseKey / ComputeStaticIndirectKey, draws are re-issued with
// the game's exact state restored, and deduplication excludes the DSV, array slice and shadow group so a shadow caster is
// voxelized once per frame no matter how many slices/groups the game draws it into.

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <include/reshade.hpp>
#include <embed/shaders.h>

#include "../../../../utils/directx.hpp"
#include "../../../../utils/shader.hpp"
#include "../../world/contract/shader_contract.hpp"
#include "./wrv_report.hpp"
#include "./wrv_types.hpp"
#include "./wrv_voxelize_gs.hpp"

namespace falcom_wrv {
namespace backend {

inline constexpr uint32_t kPassVoxelize = 0u;
inline constexpr uint32_t kPassRadiance = 1u;
inline constexpr uint32_t kPassInject = 2u;
inline constexpr uint32_t kPassRelight = 3u;
inline constexpr uint32_t kPassMips = 4u;
inline constexpr uint32_t kPassDebug = 5u;
inline constexpr uint32_t kPassCount = 6u;

// Per-frame amortization budget for static voxelizer reissues. A steady camera re-issues nothing because every captured
// key stays valid for the current clipmap epoch. After an origin step the whole static set is re-queued (M1 has no CPU
// draw bounds, so no narrower invalidation is possible), and the budget must drain that set before walking exposes the
// next band: 48 draws/frame fell behind a walking camera and left the leading band empty, so the draw budget is 192 and
// the triangle budget 1M. Only the frames after a step pay it; nothing is re-issued while standing still.
inline constexpr uint32_t kMaxReissuesPerFrame = 192u;
inline constexpr uint64_t kMaxReissueTrianglesPerFrame = 1000000u;
inline constexpr uint64_t kIndirectTriangleEstimate = 20000u;

struct WrvBackendState {
  uint32_t tier = 0u;
  uint32_t cascade_count = 0u;
  uint32_t grid[3] = {0u, 0u, 0u};
  float voxel_size[kMaxWrvCascades] = {};
  int32_t origin[kMaxWrvCascades][3] = {};
  bool origin_valid[kMaxWrvCascades] = {};
  uint64_t clipmap_epoch = 1u;
  uint64_t vram_bytes = 0u;
  uint64_t frame_index = 0u;
  uint64_t last_seen_frame = std::numeric_limits<uint64_t>::max();
  uint32_t failed_tier = 0u;

  // World-space clipmap.
  ID3D11Texture3D* albedo_tex = nullptr;
  ID3D11ShaderResourceView* albedo_srv = nullptr;
  ID3D11UnorderedAccessView* albedo_uav = nullptr;
  ID3D11Texture3D* normal_tex = nullptr;
  ID3D11ShaderResourceView* normal_srv = nullptr;
  ID3D11UnorderedAccessView* normal_uav = nullptr;
  std::array<ID3D11Texture3D*, kWrvFaceCount> face_tex = {};
  std::array<ID3D11ShaderResourceView*, kWrvFaceCount> face_srv = {};
  std::array<std::array<ID3D11UnorderedAccessView*, kWrvAnisoMipCount>, kWrvFaceCount> face_mip_uav = {};
  std::array<std::array<ID3D11ShaderResourceView*, kWrvAnisoMipCount>, kWrvFaceCount> face_mip_srv = {};
  std::array<ID3D11Texture3D*, kWrvFaceCount> bounce_tex = {};
  std::array<ID3D11ShaderResourceView*, kWrvFaceCount> bounce_srv = {};
  ID3D11Texture3D* opacity_tex = nullptr;
  ID3D11ShaderResourceView* opacity_srv = nullptr;
  std::array<ID3D11UnorderedAccessView*, kWrvAnisoMipCount> opacity_mip_uav = {};
  std::array<ID3D11ShaderResourceView*, kWrvAnisoMipCount> opacity_mip_srv = {};
  ID3D11Buffer* octant_buffer = nullptr;
  ID3D11ShaderResourceView* octant_srv = nullptr;
  ID3D11UnorderedAccessView* octant_raw_uav = nullptr;
  std::array<ID3D11UnorderedAccessView*, 2> octant_clear_uav = {};

  // Screen-space targets, sized strictly from the lighting depth.
  ID3D11Texture2D* radiance_tex = nullptr;
  ID3D11ShaderResourceView* radiance_srv = nullptr;
  ID3D11UnorderedAccessView* radiance_uav = nullptr;
  ID3D11Texture2D* debug_tex = nullptr;
  ID3D11ShaderResourceView* debug_srv = nullptr;
  ID3D11UnorderedAccessView* debug_uav = nullptr;
  ID3D11Texture2D* dummy_tex = nullptr;
  ID3D11RenderTargetView* dummy_rtv = nullptr;
  uint32_t screen_w = 0u;
  uint32_t screen_h = 0u;
  uint32_t radiance_w = 0u;
  uint32_t radiance_h = 0u;
  uint64_t screen_bytes = 0u;

  // Constant buffers and pipelines.
  ID3D11Buffer* clipmap_cb = nullptr;
  ID3D11Buffer* pass_cb = nullptr;
  ID3D11Buffer* radiance_cb = nullptr;
  ID3D11Buffer* identity_shadow_cb = nullptr;
  ID3D11Buffer* lamp_buffer = nullptr;
  ID3D11ShaderResourceView* lamp_srv = nullptr;
  ID3D11Buffer* lamp_staging = nullptr;
  uint32_t lamp_staging_bytes = 0u;
  ID3D11Buffer* octant_staging = nullptr;
  ID3D11GeometryShader* voxelize_shadow_gs = nullptr;
  ID3D11GeometryShader* voxelize_camera_gs = nullptr;
  ID3D11PixelShader* voxelize_ps = nullptr;
  ID3D11ComputeShader* radiance_cs = nullptr;
  ID3D11ComputeShader* clear_cs = nullptr;
  ID3D11ComputeShader* inject_cs = nullptr;
  ID3D11ComputeShader* relight_cs = nullptr;
  ID3D11ComputeShader* aniso_cs = nullptr;
  ID3D11ComputeShader* debug_cs = nullptr;
  ID3D11RasterizerState* voxel_rasterizer = nullptr;
  ID3D11DepthStencilState* voxel_depth_state = nullptr;
  ID3D11BlendState* voxel_blend_state = nullptr;
  ID3D11SamplerState* point_sampler = nullptr;

  // Static capture cache. Keys never include the DSV, its array slice or the shadow group.
  std::unordered_map<uint64_t, uint64_t> captured_epoch = {};
  std::unordered_set<uint64_t> frame_keys = {};
  uint32_t frame_reissues = 0u;
  uint64_t frame_reissue_triangles = 0u;

  // Persistent world-space lamp cache (render-thread only).
  struct LampEntry {
    WrvCachedLamp lamp = {};
    uint64_t last_seen_ms = 0u;
  };
  std::unordered_map<uint64_t, LampEntry> lamp_map = {};
  std::array<WrvCachedLamp, kWrvLampCapacity> lamp_upload = {};
  uint32_t lamp_upload_count = 0u;
  bool lamp_table_dirty = false;
  bool lamp_copy_pending = false;
  bool lamp_map_pending = false;
  uint64_t lamp_copy_frame = 0u;
  uint32_t lamp_lit_samples = 0u;
  uint32_t lamp_empty_samples = 0u;
  uint32_t lamp_burst_frames = 0u;
  float lamp_camera[3] = {};
  bool lamp_camera_valid = false;
  bool octant_clipmap_reset = false;
  std::array<uint32_t, kMaxWrvCascades> relight_cursor = {};

  // Octant readback.
  bool octant_copy_pending = false;
  bool octant_map_pending = false;
  uint32_t octant_frame = 0u;
  uint32_t octant_clipmap = 0u;

  std::array<internal::QueryTriple, kPassCount> pass_timings = {};
  WrvPassTimings timings = {};
  bool t53_bound = false;

  uint64_t total_reissue_direct = 0u;
  uint64_t total_reissue_indirect = 0u;
  uint64_t total_cache_hits = 0u;
  uint64_t total_shadow_dedup = 0u;
};

inline WrvBackendState g_backend;
inline bool g_supported = false;
inline float* g_flag_enabled = nullptr;
inline float* g_flag_debug_view = nullptr;
inline float* g_flag_debug_bound = nullptr;

inline void SetSupported(bool supported) { g_supported = supported; }

inline void SetShaderFlagTargets(float* enabled, float* debug_view, float* debug_bound) {
  g_flag_enabled = enabled;
  g_flag_debug_view = debug_view;
  g_flag_debug_bound = debug_bound;
}

inline uint32_t DesiredTier() {
  if (!g_supported) return 0u;
  const int tier = static_cast<int>(std::lround(std::isfinite(g_quality) ? g_quality : 0.f));
  return static_cast<uint32_t>(std::clamp(tier, 0, static_cast<int>(WrvTier::High)));
}

template <typename T>
inline void ReleaseCom(T*& object) {
  if (object != nullptr) {
    object->Release();
    object = nullptr;
  }
}

inline uint64_t Bytes3D(uint32_t width, uint32_t height, uint32_t depth, uint32_t mip_count, uint32_t bytes_per_voxel) {
  uint64_t total = 0u;
  for (uint32_t mip = 0u; mip < mip_count; ++mip) {
    const uint64_t w = std::max(1u, width >> mip);
    const uint64_t h = std::max(1u, height >> mip);
    const uint64_t d = std::max(1u, depth >> mip);
    total += w * h * d * bytes_per_voxel;
  }
  return total;
}

inline uint32_t CeilDiv(uint32_t value, uint32_t divisor) { return (value + divisor - 1u) / divisor; }

inline int32_t SnapToFour(int32_t value) {
  const int32_t remainder = ((value % 4) + 4) % 4;
  return value - remainder;
}

inline ID3D11Texture3D* CreateTexture3D(ID3D11Device* device, DXGI_FORMAT format, uint32_t width, uint32_t height,
                                       uint32_t depth, uint32_t mip_count, uint32_t bind_flags) {
  const D3D11_TEXTURE3D_DESC desc = {
      .Width = width,
      .Height = height,
      .Depth = depth,
      .MipLevels = mip_count,
      .Format = format,
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = bind_flags,
      .CPUAccessFlags = 0u,
      .MiscFlags = 0u,
  };
  ID3D11Texture3D* texture = nullptr;
  if (FAILED(device->CreateTexture3D(&desc, nullptr, &texture))) return nullptr;
  return texture;
}

inline ID3D11UnorderedAccessView* CreateTexture3DUav(ID3D11Device* device, ID3D11Texture3D* texture,
                                                     DXGI_FORMAT format, uint32_t mip) {
  const D3D11_UNORDERED_ACCESS_VIEW_DESC desc = {
      .Format = format,
      .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D,
      .Texture3D = {.MipSlice = mip},
  };
  ID3D11UnorderedAccessView* view = nullptr;
  if (FAILED(device->CreateUnorderedAccessView(texture, &desc, &view))) return nullptr;
  return view;
}

// Single-mip SRV so a mip writer can read the previous mip without overlapping its own UAV subresource.
inline ID3D11ShaderResourceView* CreateTexture3DSrv(ID3D11Device* device, ID3D11Texture3D* texture,
                                                    DXGI_FORMAT format, uint32_t mip) {
  const D3D11_SHADER_RESOURCE_VIEW_DESC desc = {
      .Format = format,
      .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D,
      .Texture3D = {.MostDetailedMip = mip, .MipLevels = 1u},
  };
  ID3D11ShaderResourceView* view = nullptr;
  if (FAILED(device->CreateShaderResourceView(texture, &desc, &view))) return nullptr;
  return view;
}

inline void ReleaseScreenResources(WrvBackendState& state) {
  ReleaseCom(state.radiance_uav);
  ReleaseCom(state.radiance_srv);
  ReleaseCom(state.radiance_tex);
  ReleaseCom(state.debug_uav);
  ReleaseCom(state.debug_srv);
  ReleaseCom(state.debug_tex);
  state.screen_w = 0u;
  state.screen_h = 0u;
  state.radiance_w = 0u;
  state.radiance_h = 0u;
  state.screen_bytes = 0u;
}

inline void ReleaseAll(WrvBackendState& state) {
  for (uint32_t face = 0u; face < kWrvFaceCount; ++face) {
    for (auto& uav : state.face_mip_uav[face]) ReleaseCom(uav);
    for (auto& srv : state.face_mip_srv[face]) ReleaseCom(srv);
    ReleaseCom(state.face_srv[face]);
    ReleaseCom(state.face_tex[face]);
    ReleaseCom(state.bounce_srv[face]);
    ReleaseCom(state.bounce_tex[face]);
  }
  for (auto& uav : state.opacity_mip_uav) ReleaseCom(uav);
  for (auto& srv : state.opacity_mip_srv) ReleaseCom(srv);
  ReleaseCom(state.opacity_srv);
  ReleaseCom(state.opacity_tex);
  ReleaseCom(state.albedo_uav);
  ReleaseCom(state.albedo_srv);
  ReleaseCom(state.albedo_tex);
  ReleaseCom(state.normal_uav);
  ReleaseCom(state.normal_srv);
  ReleaseCom(state.normal_tex);
  ReleaseCom(state.octant_raw_uav);
  for (auto& uav : state.octant_clear_uav) ReleaseCom(uav);
  ReleaseCom(state.octant_srv);
  ReleaseCom(state.octant_buffer);
  ReleaseScreenResources(state);
  ReleaseCom(state.dummy_rtv);
  ReleaseCom(state.dummy_tex);

  ReleaseCom(state.voxelize_shadow_gs);
  ReleaseCom(state.voxelize_camera_gs);
  ReleaseCom(state.voxelize_ps);
  ReleaseCom(state.radiance_cs);
  ReleaseCom(state.clear_cs);
  ReleaseCom(state.inject_cs);
  ReleaseCom(state.relight_cs);
  ReleaseCom(state.aniso_cs);
  ReleaseCom(state.debug_cs);
  ReleaseCom(state.voxel_rasterizer);
  ReleaseCom(state.voxel_depth_state);
  ReleaseCom(state.voxel_blend_state);
  ReleaseCom(state.point_sampler);
  ReleaseCom(state.clipmap_cb);
  ReleaseCom(state.pass_cb);
  ReleaseCom(state.radiance_cb);
  ReleaseCom(state.identity_shadow_cb);
  ReleaseCom(state.lamp_srv);
  ReleaseCom(state.lamp_buffer);
  ReleaseCom(state.lamp_staging);
  ReleaseCom(state.octant_staging);
  state.lamp_staging_bytes = 0u;

  for (auto& triple : state.pass_timings) {
    ReleaseCom(triple.disjoint);
    ReleaseCom(triple.begin);
    ReleaseCom(triple.end);
    triple.open = false;
    triple.pending = false;
  }
  state.captured_epoch.clear();
  state.frame_keys.clear();
  state.lamp_map.clear();
  state.lamp_upload_count = 0u;
  state.lamp_table_dirty = false;
  state.lamp_copy_pending = false;
  state.lamp_map_pending = false;
  state.octant_copy_pending = false;
  state.octant_map_pending = false;
  for (bool& valid : state.origin_valid) valid = false;
  state.vram_bytes = 0u;
  state.tier = 0u;
  state.timings = {};
  state.failed_tier = 0u;
  state.t53_bound = false;
  state.frame_reissues = 0u;
  state.frame_reissue_triangles = 0u;
  state.frame_index = 0u;
  state.octant_clipmap_reset = false;
  for (auto& cursor : state.relight_cursor) cursor = 0u;
  state.total_reissue_direct = 0u;
  state.total_reissue_indirect = 0u;
  state.total_cache_hits = 0u;
  state.total_shadow_dedup = 0u;
  state.octant_frame = 0u;
  state.octant_clipmap = 0u;
}

inline bool CompileGeometryShader(ID3D11Device* device, const char* entry_point, ID3D11GeometryShader** out) {
  if (renodx::utils::directx::pD3DCompile == nullptr) {
    renodx::utils::directx::Initialize();
  }
  if (renodx::utils::directx::pD3DCompile == nullptr) {
    g_log_ring.Push(g_backend.frame_index, "wrv", "D3DCompile unavailable: d3dcompiler_47.dll could not be loaded");
    return false;
  }
  ID3DBlob* code = nullptr;
  ID3DBlob* errors = nullptr;
  const HRESULT result = renodx::utils::directx::pD3DCompile(
      internal::WRV_VOXELIZE_GS_SOURCE, std::strlen(internal::WRV_VOXELIZE_GS_SOURCE), "wrv_voxelize_gs", nullptr,
      nullptr, entry_point, "gs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &errors);
  if (FAILED(result)) {
    std::string message;
    if (errors != nullptr) {
      message.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
    }
    g_log_ring.Push(g_backend.frame_index, "wrv",
                    std::format("{} compile failed 0x{:08X} {}", entry_point, static_cast<uint32_t>(result), message));
  }
  if (errors != nullptr) errors->Release();
  if (FAILED(result) || code == nullptr) {
    if (code != nullptr) code->Release();
    return false;
  }
  const HRESULT create_result = device->CreateGeometryShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, out);
  code->Release();
  return SUCCEEDED(create_result);
}

template <typename T, typename CreateFn>
inline bool CreateShaderFromBytes(ID3D11Device* device, std::span<const uint8_t> bytes, T** out, CreateFn create) {
  T* shader = nullptr;
  if (FAILED(create(device, bytes.data(), bytes.size(), nullptr, &shader))) return false;
  *out = shader;
  return true;
}

inline bool CreateComputeShader(ID3D11Device* device, std::span<const uint8_t> bytes, ID3D11ComputeShader** out) {
  return CreateShaderFromBytes(device, bytes, out, [](ID3D11Device* dev, const void* data, size_t size,
                                                     ID3D11ClassLinkage* linkage, ID3D11ComputeShader** shader) {
    return dev->CreateComputeShader(data, size, linkage, shader);
  });
}

inline bool CreatePixelShader(ID3D11Device* device, std::span<const uint8_t> bytes, ID3D11PixelShader** out) {
  return CreateShaderFromBytes(device, bytes, out, [](ID3D11Device* dev, const void* data, size_t size,
                                                     ID3D11ClassLinkage* linkage, ID3D11PixelShader** shader) {
    return dev->CreatePixelShader(data, size, linkage, shader);
  });
}

inline bool EnsureSharedPipeline(ID3D11Device* device) {
  WrvBackendState& state = g_backend;
  if (state.clipmap_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(sizeof(WrvClipmapCb)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.clipmap_cb))) return false;
  }
  if (state.pass_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(sizeof(WrvPassCb)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.pass_cb))) return false;
  }
  if (state.radiance_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = 16u,
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.radiance_cb))) return false;
  }
  if (state.identity_shadow_cb == nullptr) {
    const std::array<float, 20> identity = {
        1.f, 0.f, 0.f, 0.f,
        0.f, 1.f, 0.f, 0.f,
        0.f, 0.f, 1.f, 0.f,
        0.f, 0.f, 0.f, 1.f,
        0.f, 0.f, 0.f, 0.f,
    };
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(identity.size() * sizeof(float)),
        .Usage = D3D11_USAGE_IMMUTABLE,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
    };
    const D3D11_SUBRESOURCE_DATA data = {.pSysMem = identity.data()};
    if (FAILED(device->CreateBuffer(&desc, &data, &state.identity_shadow_cb))) return false;
  }
  if (state.lamp_buffer == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(kWrvLampCapacity * sizeof(WrvCachedLamp)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
        .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,
        .StructureByteStride = static_cast<UINT>(sizeof(WrvCachedLamp)),
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.lamp_buffer))) return false;
    const D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {
        .Format = DXGI_FORMAT_UNKNOWN,
        .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = kWrvLampCapacity},
    };
    if (FAILED(device->CreateShaderResourceView(state.lamp_buffer, &srv_desc, &state.lamp_srv))) return false;
  }
  if (state.octant_buffer == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = 8u,
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.octant_buffer))) return false;
    const D3D11_UNORDERED_ACCESS_VIEW_DESC raw_desc = {
        .Format = DXGI_FORMAT_R32_TYPELESS,
        .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = 2u, .Flags = D3D11_BUFFER_UAV_FLAG_RAW},
    };
    if (FAILED(device->CreateUnorderedAccessView(state.octant_buffer, &raw_desc, &state.octant_raw_uav))) return false;
    for (uint32_t word = 0u; word < 2u; ++word) {
      const D3D11_UNORDERED_ACCESS_VIEW_DESC clear_desc = {
          .Format = DXGI_FORMAT_R32_UINT,
          .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
          .Buffer = {.FirstElement = word, .NumElements = 1u},
      };
      if (FAILED(device->CreateUnorderedAccessView(state.octant_buffer, &clear_desc, &state.octant_clear_uav[word]))) {
        return false;
      }
    }
    const D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {
        .Format = DXGI_FORMAT_R32_UINT,
        .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = 2u},
    };
    if (FAILED(device->CreateShaderResourceView(state.octant_buffer, &srv_desc, &state.octant_srv))) return false;

    const D3D11_BUFFER_DESC staging_desc = {
        .ByteWidth = 8u,
        .Usage = D3D11_USAGE_STAGING,
        .BindFlags = 0u,
        .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
    };
    if (FAILED(device->CreateBuffer(&staging_desc, nullptr, &state.octant_staging))) return false;
  }
  if (state.voxel_rasterizer == nullptr) {
    const D3D11_RASTERIZER_DESC desc = {
        .FillMode = D3D11_FILL_SOLID,
        .CullMode = D3D11_CULL_NONE,
        .FrontCounterClockwise = FALSE,
        .DepthClipEnable = TRUE,
        .ScissorEnable = TRUE,
    };
    if (FAILED(device->CreateRasterizerState(&desc, &state.voxel_rasterizer))) return false;
  }
  if (state.voxel_depth_state == nullptr) {
    const D3D11_DEPTH_STENCIL_DESC desc = {
        .DepthEnable = FALSE,
        .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO,
        .DepthFunc = D3D11_COMPARISON_ALWAYS,
        .StencilEnable = FALSE,
    };
    if (FAILED(device->CreateDepthStencilState(&desc, &state.voxel_depth_state))) return false;
  }
  if (state.voxel_blend_state == nullptr) {
    D3D11_BLEND_DESC desc = {};
    desc.RenderTarget[0].RenderTargetWriteMask = 0u;
    if (FAILED(device->CreateBlendState(&desc, &state.voxel_blend_state))) return false;
  }
  if (state.point_sampler == nullptr) {
    const D3D11_SAMPLER_DESC desc = {
        .Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .MinLOD = 0.f,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };
    if (FAILED(device->CreateSamplerState(&desc, &state.point_sampler))) return false;
  }
  if (state.voxelize_shadow_gs == nullptr
      && !CompileGeometryShader(device, "WrvVoxelizeShadowGS", &state.voxelize_shadow_gs)) {
    return false;
  }
  if (state.voxelize_camera_gs == nullptr
      && !CompileGeometryShader(device, "WrvVoxelizeCameraGS", &state.voxelize_camera_gs)) {
    return false;
  }
  if (state.voxelize_ps == nullptr && !CreatePixelShader(device, __wrv_voxelize, &state.voxelize_ps)) return false;
  if (state.radiance_cs == nullptr && !CreateComputeShader(device, __wrv_radiance, &state.radiance_cs)) return false;
  if (state.clear_cs == nullptr && !CreateComputeShader(device, __wrv_clear_slab, &state.clear_cs)) return false;
  if (state.inject_cs == nullptr && !CreateComputeShader(device, __wrv_inject_gbuf, &state.inject_cs)) return false;
  if (state.relight_cs == nullptr && !CreateComputeShader(device, __wrv_relight, &state.relight_cs)) return false;
  if (state.aniso_cs == nullptr && !CreateComputeShader(device, __wrv_aniso_mips, &state.aniso_cs)) return false;
  if (state.debug_cs == nullptr && !CreateComputeShader(device, __wrv_debug_view, &state.debug_cs)) return false;
  return true;
}

inline bool CreateWorldResources(ID3D11Device* device, WrvBackendState& state) {
  const uint32_t width = state.grid[0];
  const uint32_t height = state.grid[1];
  const uint32_t depth = state.grid[2] * state.cascade_count;
  const uint32_t bounce_width = std::max(1u, state.grid[0] / kWrvAnisoMipDivisor);
  const uint32_t bounce_height = std::max(1u, state.grid[1] / kWrvAnisoMipDivisor);
  const uint32_t bounce_depth = std::max(1u, state.grid[2] / kWrvAnisoMipDivisor) * state.cascade_count;

  state.albedo_tex = CreateTexture3D(device, DXGI_FORMAT_R32_UINT, width, height, depth, 1u,
                                     D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE);
  state.normal_tex = CreateTexture3D(device, DXGI_FORMAT_R32_UINT, width, height, depth, 1u,
                                     D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE);
  state.opacity_tex = CreateTexture3D(device, DXGI_FORMAT_R8_UNORM, width, height, depth, kWrvAnisoMipCount,
                                      D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE);
  if (state.albedo_tex == nullptr || state.normal_tex == nullptr || state.opacity_tex == nullptr) {
    g_log_ring.Push(g_backend.frame_index, "wrv", "world texture creation failed");
    return false;
  }
  if (FAILED(device->CreateShaderResourceView(state.albedo_tex, nullptr, &state.albedo_srv))
      || FAILED(device->CreateUnorderedAccessView(state.albedo_tex, nullptr, &state.albedo_uav))
      || FAILED(device->CreateShaderResourceView(state.normal_tex, nullptr, &state.normal_srv))
      || FAILED(device->CreateUnorderedAccessView(state.normal_tex, nullptr, &state.normal_uav))
      || FAILED(device->CreateShaderResourceView(state.opacity_tex, nullptr, &state.opacity_srv))) {
    g_log_ring.Push(g_backend.frame_index, "wrv", "world view creation failed");
    return false;
  }
  for (uint32_t mip = 0u; mip < kWrvAnisoMipCount; ++mip) {
    state.opacity_mip_uav[mip] = CreateTexture3DUav(device, state.opacity_tex, DXGI_FORMAT_R8_UNORM, mip);
    state.opacity_mip_srv[mip] = CreateTexture3DSrv(device, state.opacity_tex, DXGI_FORMAT_R8_UNORM, mip);
    if (state.opacity_mip_uav[mip] == nullptr || state.opacity_mip_srv[mip] == nullptr) return false;
  }

  for (uint32_t face = 0u; face < kWrvFaceCount; ++face) {
    state.face_tex[face] = CreateTexture3D(device, DXGI_FORMAT_R32_UINT, width, height, depth, kWrvAnisoMipCount,
                                           D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE);
    state.bounce_tex[face] = CreateTexture3D(device, DXGI_FORMAT_R32_UINT, bounce_width, bounce_height, bounce_depth,
                                             1u, D3D11_BIND_SHADER_RESOURCE);
    if (state.face_tex[face] == nullptr || state.bounce_tex[face] == nullptr) {
      g_log_ring.Push(g_backend.frame_index, "wrv", std::format("face {} texture creation failed", face));
      return false;
    }
    if (FAILED(device->CreateShaderResourceView(state.face_tex[face], nullptr, &state.face_srv[face]))
        || FAILED(device->CreateShaderResourceView(state.bounce_tex[face], nullptr, &state.bounce_srv[face]))) {
      return false;
    }
    for (uint32_t mip = 0u; mip < kWrvAnisoMipCount; ++mip) {
      state.face_mip_uav[face][mip] = CreateTexture3DUav(device, state.face_tex[face], DXGI_FORMAT_R32_UINT, mip);
      state.face_mip_srv[face][mip] = CreateTexture3DSrv(device, state.face_tex[face], DXGI_FORMAT_R32_UINT, mip);
      if (state.face_mip_uav[face][mip] == nullptr || state.face_mip_srv[face][mip] == nullptr) return false;
    }
  }

  state.dummy_tex = nullptr;
  {
    const D3D11_TEXTURE2D_DESC desc = {
        .Width = kWrvDummyRtvSize,
        .Height = kWrvDummyRtvSize,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = DXGI_FORMAT_R8_UNORM,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET,
    };
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &state.dummy_tex))
        || FAILED(device->CreateRenderTargetView(state.dummy_tex, nullptr, &state.dummy_rtv))) {
      return false;
    }
  }

  state.vram_bytes = Bytes3D(width, height, depth, 1u, 4u) * 2u
      + Bytes3D(width, height, depth, kWrvAnisoMipCount, 1u)
      + Bytes3D(width, height, depth, kWrvAnisoMipCount, 4u) * kWrvFaceCount
      + Bytes3D(bounce_width, bounce_height, bounce_depth, 1u, 4u) * kWrvFaceCount
      + kWrvDummyRtvSize * kWrvDummyRtvSize;
  return true;
}

inline bool CreateScreenResources(ID3D11Device* device, uint32_t depth_w, uint32_t depth_h) {
  WrvBackendState& state = g_backend;
  state.vram_bytes = state.vram_bytes >= state.screen_bytes ? state.vram_bytes - state.screen_bytes : 0u;
  ReleaseScreenResources(state);
  if (depth_w == 0u || depth_h == 0u) return false;
  const uint32_t radiance_w = std::max(1u, depth_w / 2u);
  const uint32_t radiance_h = std::max(1u, depth_h / 2u);
  // R11G11B10_FLOAT has no typed-UAV-store support at feature level 11_0, so the mutable radiance targets are
  // RGBA16F while the world-space face radiance uses the packed R11G11B10 bit layout in R32_UINT textures.
  const D3D11_TEXTURE2D_DESC radiance_desc = {
      .Width = radiance_w,
      .Height = radiance_h,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
  };
  const D3D11_TEXTURE2D_DESC debug_desc = {
      .Width = depth_w,
      .Height = depth_h,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
  };
  if (FAILED(device->CreateTexture2D(&radiance_desc, nullptr, &state.radiance_tex))
      || FAILED(device->CreateShaderResourceView(state.radiance_tex, nullptr, &state.radiance_srv))
      || FAILED(device->CreateUnorderedAccessView(state.radiance_tex, nullptr, &state.radiance_uav))
      || FAILED(device->CreateTexture2D(&debug_desc, nullptr, &state.debug_tex))
      || FAILED(device->CreateShaderResourceView(state.debug_tex, nullptr, &state.debug_srv))
      || FAILED(device->CreateUnorderedAccessView(state.debug_tex, nullptr, &state.debug_uav))) {
    g_log_ring.Push(g_backend.frame_index, "wrv", "screen target creation failed");
    ReleaseScreenResources(state);
    return false;
  }
  state.screen_w = depth_w;
  state.screen_h = depth_h;
  state.radiance_w = radiance_w;
  state.radiance_h = radiance_h;
  state.vram_bytes += static_cast<uint64_t>(radiance_w) * radiance_h * 8u
      + static_cast<uint64_t>(depth_w) * depth_h * 8u;
  state.screen_bytes = static_cast<uint64_t>(radiance_w) * radiance_h * 8u
      + static_cast<uint64_t>(depth_w) * depth_h * 8u;
  return true;
}

inline void ConfigureTier(uint32_t tier, WrvBackendState& state) {
  state.cascade_count = tier == static_cast<uint32_t>(WrvTier::Low) ? 3u : 4u;
  if (tier == static_cast<uint32_t>(WrvTier::High)) {
    state.grid[0] = 128u;
    state.grid[1] = 64u;
    state.grid[2] = 128u;
    const std::array<float, 4> voxel = {0.20f, 0.40f, 0.80f, 1.60f};
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      state.voxel_size[cascade] = voxel[cascade];
    }
  } else if (tier == static_cast<uint32_t>(WrvTier::Mid)) {
    state.grid[0] = 64u;
    state.grid[1] = 32u;
    state.grid[2] = 64u;
    const std::array<float, 4> voxel = {0.25f, 0.50f, 1.00f, 2.00f};
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      state.voxel_size[cascade] = voxel[cascade];
    }
  } else {
    state.grid[0] = 64u;
    state.grid[1] = 32u;
    state.grid[2] = 64u;
    const std::array<float, 3> voxel = {0.30f, 0.60f, 1.20f};
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      state.voxel_size[cascade] = cascade < voxel.size() ? voxel[cascade] : voxel.back();
    }
  }
}

inline bool EnsureWorldResources(ID3D11Device* device, uint32_t tier) {
  WrvBackendState& state = g_backend;
  if (state.failed_tier == tier) return false;
  if (state.tier == tier && state.albedo_tex != nullptr) return true;
  ReleaseAll(state);
  if (tier == 0u) return false;
  state.tier = tier;
  ConfigureTier(tier, state);
  if (!EnsureSharedPipeline(device)) {
    g_log_ring.Push(g_backend.frame_index, "wrv", "pipeline creation failed");
    ReleaseAll(state);
    state.failed_tier = tier;
    return false;
  }
  if (!CreateWorldResources(device, state)) {
    ReleaseAll(state);
    state.failed_tier = tier;
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- clipmap origin / slab clear

// Defined below; the slab clear must publish the new origin into b11 before it dispatches.
inline void UploadClipmapConstants(ID3D11DeviceContext* context);

inline void UpdateClipmapOrigins(ID3D11DeviceContext* context, const float camera_pos[3]) {
  WrvBackendState& state = g_backend;
  bool moved = false;
  int32_t delta[kMaxWrvCascades][3] = {};
  bool cascade_moved[kMaxWrvCascades] = {};
  for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
    const float voxel = state.voxel_size[cascade];
    int32_t desired[3];
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      const int32_t center = static_cast<int32_t>(std::floor(camera_pos[axis] / voxel));
      desired[axis] = SnapToFour(center - static_cast<int32_t>(state.grid[axis]) / 2);
    }
    if (!state.origin_valid[cascade]) {
      for (uint32_t axis = 0u; axis < 3u; ++axis) state.origin[cascade][axis] = desired[axis];
      state.origin_valid[cascade] = true;
      continue;
    }
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      delta[cascade][axis] = desired[axis] - state.origin[cascade][axis];
      if (delta[cascade][axis] != 0) cascade_moved[cascade] = true;
    }
    if (!cascade_moved[cascade]) continue;
    moved = true;
    // Publish the new origin before the clear dispatch. The clear shader resolves WrvStackedFromWindow, i.e.
    // wrap(origin + window), so it must see the origin the clipmap is about to use; clearing against the old origin
    // erases still-visible voxels and leaves the newly exposed band stale.
    for (uint32_t axis = 0u; axis < 3u; ++axis) state.origin[cascade][axis] = desired[axis];
  }
  if (!moved) return;

  UploadClipmapConstants(context);
  ID3D11Buffer* clipmap = state.clipmap_cb;
  context->CSSetConstantBuffers(11u, 1u, &clipmap);

  // Clear only the exposed band on each moved axis with the new origin already in b11. Mode 0 clears tier+normal at
  // u0/u1, mode 1 clears the six faces plus opacity at u0..u6. Two dispatches keep the UAV count legal at FL11.0.
  for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
    if (!cascade_moved[cascade]) continue;
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      if (delta[cascade][axis] == 0) continue;
      const int32_t count = std::min(std::abs(delta[cascade][axis]), static_cast<int32_t>(state.grid[axis]));
      // Origin increasing shifts stored content to lower local indices, so the high band is newly exposed.
      const int32_t minimum = delta[cascade][axis] > 0 ? static_cast<int32_t>(state.grid[axis]) - count : 0;
      WrvPassCb pass = {};
      pass.state[0] = cascade;
      pass.state[3] = 0u;
      pass.clear_min[axis] = minimum;
      pass.clear_extent[axis] = count;
      for (uint32_t other = 0u; other < 3u; ++other) {
        if (other == axis) continue;
        pass.clear_min[other] = 0;
        pass.clear_extent[other] = static_cast<int32_t>(state.grid[other]);
      }
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (FAILED(context->Map(state.pass_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) continue;
      std::memcpy(mapped.pData, &pass, sizeof(pass));
      context->Unmap(state.pass_cb, 0u);

      ID3D11Buffer* constants = state.pass_cb;
      context->CSSetConstantBuffers(12u, 1u, &constants);
      context->CSSetShader(state.clear_cs, nullptr, 0u);
      const UINT groups_x = CeilDiv(static_cast<uint32_t>(pass.clear_extent[0]), 8u);
      const UINT groups_y = CeilDiv(static_cast<uint32_t>(pass.clear_extent[1]), 8u);
      const UINT groups_z = CeilDiv(static_cast<uint32_t>(pass.clear_extent[2]), 4u);
      // Mode 0: albedo/normal, bound to the face slots 0/1 the shader reuses for them.
      {
        std::array<ID3D11UnorderedAccessView*, 2> uavs = {state.albedo_uav, state.normal_uav};
        context->CSSetUnorderedAccessViews(0u, 2u, uavs.data(), nullptr);
        context->Dispatch(groups_x, groups_y, groups_z);
        context->CSSetUnorderedAccessViews(0u, 2u, nullptr, nullptr);
      }
      // Mode 1: six faces plus opacity at u0..u6.
      {
        std::array<ID3D11UnorderedAccessView*, 7> uavs = {
            state.face_mip_uav[0][0], state.face_mip_uav[1][0], state.face_mip_uav[2][0], state.face_mip_uav[3][0],
            state.face_mip_uav[4][0], state.face_mip_uav[5][0], state.opacity_mip_uav[0]};
        pass.state[3] = 1u;
        if (SUCCEEDED(context->Map(state.pass_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
          std::memcpy(mapped.pData, &pass, sizeof(pass));
          context->Unmap(state.pass_cb, 0u);
          context->CSSetUnorderedAccessViews(0u, 7u, uavs.data(), nullptr);
          context->Dispatch(groups_x, groups_y, groups_z);
          context->CSSetUnorderedAccessViews(0u, 7u, nullptr, nullptr);
        }
      }
    }
  }
  context->CSSetConstantBuffers(11u, 1u, nullptr);

  // Every origin step invalidates all cached static draws. M1 has no CPU-side per-draw world bounds, so it cannot tell
  // which casters touch the newly exposed band and must re-queue the whole static set; the per-frame reissue budget in
  // kMaxReissuesPerFrame / kMaxReissueTrianglesPerFrame is sized so a Kai exterior drains in one or two frames instead
  // of falling behind the walk. A steady camera re-issues nothing.
  state.clipmap_epoch += 1u;
  state.captured_epoch.clear();
}

inline void UploadClipmapConstants(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  WrvClipmapCb cb = {};
  for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      cb.cascade_origin[cascade][axis] = state.origin[cascade][axis];
    }
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      cb.cascade_voxel_size[cascade][axis] = state.voxel_size[cascade];
    }
  }
  cb.grid_dim[0] = state.grid[0];
  cb.grid_dim[1] = state.grid[1];
  cb.grid_dim[2] = state.grid[2];
  cb.grid_dim[3] = state.cascade_count;
  cb.frame_index = static_cast<uint32_t>(state.frame_index);
  cb.lamp_count = state.lamp_upload_count;
  cb.voxel_octants_mask = state.octant_clipmap;
  const auto& render = internal::g_render;
  cb.camera_pos[0] = render.camera_pos[0];
  cb.camera_pos[1] = render.camera_pos[1];
  cb.camera_pos[2] = render.camera_pos[2];
  cb.camera_pos[3] = 0.70f;
  cb.internal_depth_w = state.screen_w;
  cb.internal_depth_h = state.screen_h;
  cb.sun_dir[0] = render.sun_dir[0];
  cb.sun_dir[1] = render.sun_dir[1];
  cb.sun_dir[2] = render.sun_dir[2];
  cb.sun_dir[3] = 0.f;
  cb.sun_color[0] = render.sun_color[0];
  cb.sun_color[1] = render.sun_color[1];
  cb.sun_color[2] = render.sun_color[2];
  cb.sun_color[3] = 0.f;
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (SUCCEEDED(context->Map(state.clipmap_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context->Unmap(state.clipmap_cb, 0u);
  }
}

inline void UploadPassConstants(ID3D11DeviceContext* context, const WrvPassCb& pass) {
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (SUCCEEDED(context->Map(g_backend.pass_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
    std::memcpy(mapped.pData, &pass, sizeof(pass));
    context->Unmap(g_backend.pass_cb, 0u);
  }
}

inline void PassBegin(ID3D11DeviceContext* context, uint32_t pass) {
  internal::QueryTripleBegin(context, &g_backend.pass_timings[pass]);
}

inline void PassEnd(ID3D11DeviceContext* context, uint32_t pass) {
  internal::QueryTripleEnd(context, &g_backend.pass_timings[pass]);
}

// ---------------------------------------------------------------- static voxelizer capture

inline uint64_t ComputeStaticKey(ID3D11DeviceContext* context, const internal::DrawCall& call, uint32_t vs_hash,
                                 uint32_t source_tag) {
  ID3D11Buffer* vb = nullptr;
  UINT vb_stride = 0u;
  UINT vb_offset = 0u;
  context->IAGetVertexBuffers(0u, 1u, &vb, &vb_stride, &vb_offset);
  const uint64_t vb_ptr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(vb));
  if (vb != nullptr) vb->Release();

  uint64_t ib_ptr = 0u;
  UINT ib_offset = 0u;
  if (call.indexed) {
    ID3D11Buffer* ib = nullptr;
    DXGI_FORMAT ib_format = DXGI_FORMAT_UNKNOWN;
    context->IAGetIndexBuffer(&ib, &ib_format, &ib_offset);
    ib_ptr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ib));
    if (ib != nullptr) ib->Release();
  }

  uint64_t key = 0x517CC1B727220A95ull;
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(source_tag));
  key = falcom_extended_shadows::MixKey64(key, vs_hash);

  if (call.indirect) {
    // DrawInstancedIndirect / DrawIndexedInstancedIndirect: the args buffer and offset are the draw identity. The bound
    // DSV, its array slice and the shadow group are deliberately absent so the same caster deduplicates across slices.
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(call.arguments)));
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(call.arguments_offset));
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(call.indexed ? 1u : 0u));
    key = falcom_extended_shadows::MixKey64(key, vb_ptr);
    key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(vb_offset) << 32u) | vb_stride);
    key = falcom_extended_shadows::MixKey64(key, ib_ptr);
    key = falcom_extended_shadows::MixKey64(key, ib_offset);
    return key;
  }

  key = falcom_extended_shadows::MixKey64(key, vb_ptr);
  key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(vb_offset) << 32u) | vb_stride);
  key = falcom_extended_shadows::MixKey64(key, ib_ptr);
  key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(ib_offset) << 32u)
                                                | static_cast<uint32_t>(call.indexed ? 1u : 0u));
  key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(call.first) << 32u) | call.count);
  key = falcom_extended_shadows::MixKey64(
      key, (static_cast<uint64_t>(call.vertex_offset) << 32u) | call.instance_count);
  key = falcom_extended_shadows::MixKey64(key, call.first_instance);

  // b1 instance constants are part of the draw identity, exactly like ComputeStaticDirectBaseKey.
  ID3D11Buffer* cb1 = nullptr;
  UINT cb1_first = 0u;
  UINT cb1_count = 0u;
  ID3D11DeviceContext1* context1 = nullptr;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->VSGetConstantBuffers1(1u, 1u, &cb1, &cb1_first, &cb1_count);
    context1->Release();
  } else {
    context->VSGetConstantBuffers(1u, 1u, &cb1);
  }
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cb1)));
  key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(cb1_first) << 32u) | cb1_count);
  if (cb1 != nullptr) cb1->Release();
  return key;
}

inline void ClearFrameOctantMask(ID3D11DeviceContext* context) {
  const UINT zero[4] = {0u, 0u, 0u, 0u};
  context->ClearUnorderedAccessViewUint(g_backend.octant_clear_uav[0], zero);
  if (g_backend.octant_clipmap_reset) {
    context->ClearUnorderedAccessViewUint(g_backend.octant_clear_uav[1], zero);
    g_backend.octant_clipmap_reset = false;
  }
}

inline void IssueVoxelizerDraw(ID3D11DeviceContext* context, const internal::DrawCall& call, bool shadow,
                               int32_t shadow_cb_slot, ID3D11Buffer* scene_cb) {
  WrvBackendState& state = g_backend;

  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> saved_rtvs = {};
  ID3D11DepthStencilView* saved_dsv = nullptr;
  std::array<ID3D11UnorderedAccessView*, 8> saved_uavs = {};
  context->OMGetRenderTargetsAndUnorderedAccessViews(static_cast<UINT>(saved_rtvs.size()), saved_rtvs.data(), &saved_dsv,
                                                     0u, static_cast<UINT>(saved_uavs.size()), saved_uavs.data());
  UINT saved_rtv_slot_count = 0u;
  for (UINT index = 0u; index < saved_rtvs.size(); ++index) {
    if (saved_rtvs[index] != nullptr) saved_rtv_slot_count = index + 1u;
  }

  std::array<ID3D11Buffer*, 14> saved_gs_cb = {};
  std::array<UINT, 14> saved_gs_first = {};
  std::array<UINT, 14> saved_gs_count = {};
  ID3D11GeometryShader* saved_gs = nullptr;
  ID3D11PixelShader* saved_ps = nullptr;
  ID3D11Buffer* saved_ps_cb11 = nullptr;
  UINT saved_ps_cb11_first = 0u;
  UINT saved_ps_cb11_count = 0u;
  ID3D11DeviceContext1* context1 = nullptr;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->GSGetConstantBuffers1(0u, 14u, saved_gs_cb.data(), saved_gs_first.data(), saved_gs_count.data());
    context1->PSGetConstantBuffers1(11u, 1u, &saved_ps_cb11, &saved_ps_cb11_first, &saved_ps_cb11_count);
  } else {
    context->GSGetConstantBuffers(0u, 14u, saved_gs_cb.data());
    context->PSGetConstantBuffers(11u, 1u, &saved_ps_cb11);
  }
  context->GSGetShader(&saved_gs, nullptr, nullptr);
  context->PSGetShader(&saved_ps, nullptr, nullptr);
  ID3D11Buffer* saved_shadow_cb = nullptr;
  UINT saved_shadow_first = 0u;
  UINT saved_shadow_count = 0u;
  const int32_t shadow_slot = shadow ? shadow_cb_slot : -1;
  if (shadow && shadow_slot >= 0) {
    if (context1 != nullptr) {
      context1->VSGetConstantBuffers1(static_cast<UINT>(shadow_slot), 1u, &saved_shadow_cb, &saved_shadow_first,
                                      &saved_shadow_count);
    } else {
      context->VSGetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &saved_shadow_cb);
    }
  }
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> saved_viewports = {};
  UINT saved_viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  context->RSGetViewports(&saved_viewport_count, saved_viewports.data());
  std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> saved_scissors = {};
  UINT saved_scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  context->RSGetScissorRects(&saved_scissor_count, saved_scissors.data());
  ID3D11RasterizerState* saved_rasterizer = nullptr;
  context->RSGetState(&saved_rasterizer);
  ID3D11DepthStencilState* saved_depth_state = nullptr;
  UINT saved_stencil_reference = 0u;
  context->OMGetDepthStencilState(&saved_depth_state, &saved_stencil_reference);
  ID3D11BlendState* saved_blend_state = nullptr;
  FLOAT saved_blend_factor[4] = {};
  UINT saved_sample_mask = 0u;
  context->OMGetBlendState(&saved_blend_state, saved_blend_factor, &saved_sample_mask);

  const D3D11_VIEWPORT voxel_viewport = {
      .TopLeftX = 0.f,
      .TopLeftY = 0.f,
      .Width = static_cast<float>(std::max(state.grid[0], state.grid[2])),
      .Height = static_cast<float>(std::max(state.grid[0], state.grid[2])),
      .MinDepth = 0.f,
      .MaxDepth = 1.f,
  };
  const D3D11_RECT voxel_scissor = {.left = 0,
                                    .top = 0,
                                    .right = static_cast<LONG>(std::max(state.grid[0], state.grid[2])),
                                    .bottom = static_cast<LONG>(std::max(state.grid[0], state.grid[2]))};
  context->GSSetShader(shadow ? state.voxelize_shadow_gs : state.voxelize_camera_gs, nullptr, 0u);
  context->PSSetShader(state.voxelize_ps, nullptr, 0u);
  ID3D11Buffer* clipmap_cb = state.clipmap_cb;
  context->GSSetConstantBuffers(11u, 1u, &clipmap_cb);
  context->PSSetConstantBuffers(11u, 1u, &clipmap_cb);
  if (!shadow && scene_cb != nullptr) {
    context->GSSetConstantBuffers(2u, 1u, &scene_cb);
  }
  if (shadow && shadow_slot >= 0) {
    context->VSSetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &state.identity_shadow_cb);
  }
  context->OMSetRenderTargetsAndUnorderedAccessViews(
      1u, &state.dummy_rtv, nullptr, 1u, 3u,
      std::array<ID3D11UnorderedAccessView*, 3>{state.albedo_uav, state.normal_uav, state.octant_raw_uav}.data(), nullptr);
  context->RSSetViewports(1u, &voxel_viewport);
  context->RSSetScissorRects(1u, &voxel_scissor);
  context->RSSetState(state.voxel_rasterizer);
  context->OMSetDepthStencilState(state.voxel_depth_state, 0u);
  context->OMSetBlendState(state.voxel_blend_state, nullptr, 0xFFFFFFFFu);

  if (call.indirect) {
    if (call.indexed) {
      context->DrawIndexedInstancedIndirect(call.arguments, call.arguments_offset);
    } else {
      context->DrawInstancedIndirect(call.arguments, call.arguments_offset);
    }
  } else if (call.indexed) {
    context->DrawIndexedInstanced(call.count, call.instance_count, call.first, call.vertex_offset, call.first_instance);
  } else {
    context->DrawInstanced(call.count, call.instance_count, call.first, call.first_instance);
  }

  context->OMSetDepthStencilState(saved_depth_state, saved_stencil_reference);
  context->OMSetBlendState(saved_blend_state, saved_blend_factor, saved_sample_mask);
  context->RSSetState(saved_rasterizer);
  context->RSSetScissorRects(saved_scissor_count, saved_scissors.data());
  context->RSSetViewports(saved_viewport_count, saved_viewports.data());
  context->OMSetRenderTargetsAndUnorderedAccessViews(saved_rtv_slot_count,
                                                     saved_rtv_slot_count != 0u ? saved_rtvs.data() : nullptr,
                                                     saved_dsv, 0u, static_cast<UINT>(saved_uavs.size()),
                                                     saved_uavs.data(), nullptr);
  context->PSSetShader(saved_ps, nullptr, 0u);
  context->GSSetShader(saved_gs, nullptr, 0u);
  if (context1 != nullptr) {
    context1->GSSetConstantBuffers1(0u, 14u, saved_gs_cb.data(), saved_gs_first.data(), saved_gs_count.data());
    if (saved_ps_cb11 == nullptr || (saved_ps_cb11_first == 0u && saved_ps_cb11_count == 4096u)) {
      context->PSSetConstantBuffers(11u, 1u, &saved_ps_cb11);
    } else {
      context1->PSSetConstantBuffers1(11u, 1u, &saved_ps_cb11, &saved_ps_cb11_first, &saved_ps_cb11_count);
    }
    if (shadow && shadow_slot >= 0) {
      if (saved_shadow_cb == nullptr || (saved_shadow_first == 0u && saved_shadow_count == 4096u)) {
        context->VSSetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &saved_shadow_cb);
      } else {
        context1->VSSetConstantBuffers1(static_cast<UINT>(shadow_slot), 1u, &saved_shadow_cb, &saved_shadow_first,
                                        &saved_shadow_count);
      }
    }
    context1->Release();
  } else {
    context->GSSetConstantBuffers(0u, 14u, saved_gs_cb.data());
    context->PSSetConstantBuffers(11u, 1u, &saved_ps_cb11);
    if (shadow && shadow_slot >= 0) {
      context->VSSetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &saved_shadow_cb);
    }
  }
  if (saved_shadow_cb != nullptr) saved_shadow_cb->Release();
  if (saved_ps_cb11 != nullptr) saved_ps_cb11->Release();
  for (auto* buffer : saved_gs_cb) {
    if (buffer != nullptr) buffer->Release();
  }
  if (saved_ps != nullptr) saved_ps->Release();
  if (saved_gs != nullptr) saved_gs->Release();
  if (saved_rasterizer != nullptr) saved_rasterizer->Release();
  if (saved_depth_state != nullptr) saved_depth_state->Release();
  if (saved_blend_state != nullptr) saved_blend_state->Release();
  for (auto* uav : saved_uavs) {
    if (uav != nullptr) uav->Release();
  }
  for (auto* rtv : saved_rtvs) {
    if (rtv != nullptr) rtv->Release();
  }
  if (saved_dsv != nullptr) saved_dsv->Release();
}

// ---------------------------------------------------------------- lamp cache

inline uint64_t QuantizedLampKey(const float position[3]) {
  const auto quantize = [](float value) {
    return static_cast<int64_t>(std::floor(value * 4.f));
  };
  uint64_t key = 0x9E3779B97F4A7C15ull;
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(position[0])));
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(position[1])));
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(position[2])));
  return key;
}

inline void WipeLampCache() {
  WrvBackendState& state = g_backend;
  state.lamp_map.clear();
  state.lamp_upload_count = 0u;
  state.lamp_table_dirty = true;
  state.lamp_empty_samples = 0u;
  state.lamp_camera_valid = false;
  state.octant_clipmap_reset = true;
}

// Called at the lighting draw with t11 bound. Copies the game's (frustum-culled) lamp records into a staging buffer on a
// fast cadence. Parsing happens at present with a non-blocking Map.
inline void SampleLampBuffer(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  const auto& render = internal::g_render;
  if (render.camera_valid) {
    if (!state.lamp_camera_valid) {
      std::copy(std::begin(render.camera_pos), std::end(render.camera_pos), std::begin(state.lamp_camera));
      state.lamp_camera_valid = true;
    } else {
      const float dx = render.camera_pos[0] - state.lamp_camera[0];
      const float dy = render.camera_pos[1] - state.lamp_camera[1];
      const float dz = render.camera_pos[2] - state.lamp_camera[2];
      const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
      if (distance > kWrvLampWipeMeters) {
        WipeLampCache();
        state.lamp_burst_frames = kWrvLampBurstFrames;
      } else if (distance > kWrvLampBurstMeters) {
        state.lamp_burst_frames = kWrvLampBurstFrames;
      }
      std::copy(std::begin(render.camera_pos), std::end(render.camera_pos), std::begin(state.lamp_camera));
    }
  }

  if (state.lamp_copy_pending) return;
  const bool burst = state.lamp_burst_frames != 0u;
  if (!burst && state.frame_index % kWrvLampSampleIntervalFrames != 0u) return;
  if (state.lamp_copy_frame == state.frame_index) return;

  ID3D11ShaderResourceView* lights_srv = nullptr;
  context->PSGetShaderResources(falcom_world::game_lights::kLightingLightsRegister, 1u, &lights_srv);
  if (lights_srv == nullptr) return;
  ID3D11Resource* resource = nullptr;
  lights_srv->GetResource(&resource);
  lights_srv->Release();
  if (resource == nullptr) return;
  D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  resource->GetType(&dimension);
  if (dimension == D3D11_RESOURCE_DIMENSION_BUFFER) {
    D3D11_BUFFER_DESC desc = {};
    static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
    if (desc.ByteWidth != 0u) {
      ID3D11Device* device = nullptr;
      context->GetDevice(&device);
      if (state.lamp_staging == nullptr || state.lamp_staging_bytes < desc.ByteWidth) {
        ReleaseCom(state.lamp_staging);
        const D3D11_BUFFER_DESC staging_desc = {
            .ByteWidth = desc.ByteWidth,
            .Usage = D3D11_USAGE_STAGING,
            .BindFlags = 0u,
            .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
        };
        if (device != nullptr && SUCCEEDED(device->CreateBuffer(&staging_desc, nullptr, &state.lamp_staging))) {
          state.lamp_staging_bytes = desc.ByteWidth;
        }
      }
      if (device != nullptr) device->Release();
      if (state.lamp_staging != nullptr) {
        const D3D11_BOX box = {.left = 0u, .top = 0u, .front = 0u,
                               .right = desc.ByteWidth, .bottom = 1u, .back = 1u};
        context->CopySubresourceRegion(state.lamp_staging, 0u, 0u, 0u, 0u, resource, 0u, &box);
        state.lamp_copy_pending = true;
        state.lamp_map_pending = true;
        state.lamp_copy_frame = state.frame_index;
        if (state.lamp_burst_frames != 0u) state.lamp_burst_frames -= 1u;
      }
    }
  }
  resource->Release();
}

inline void PollLampReadback(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  if (!state.lamp_map_pending || state.lamp_staging == nullptr) return;
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  const HRESULT result = context->Map(state.lamp_staging, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == DXGI_ERROR_WAS_STILL_DRAWING) return;
  if (result != S_OK) {
    state.lamp_map_pending = false;
    state.lamp_copy_pending = false;
    return;
  }
  const uint64_t now = GetTickCount64();
  const auto* records = static_cast<const falcom_world::game_lights::LightParamCpu*>(mapped.pData);
  const uint64_t record_count = state.lamp_staging_bytes / sizeof(falcom_world::game_lights::LightParamCpu);
  uint64_t lit = 0u;
  for (uint64_t index = 0u; index < record_count; ++index) {
    const auto& record = records[index];
    const float color_max = std::max({record.color[0], record.color[1], record.color[2]});
    if (record.radius <= 0.f || color_max <= 0.f) continue;
    lit += 1u;
    WrvBackendState::LampEntry entry = {};
    std::copy(std::begin(record.pos), std::end(record.pos), std::begin(entry.lamp.pos));
    entry.lamp.pos[3] = record.radius;
    std::copy(std::begin(record.color), std::end(record.color), std::begin(entry.lamp.color));
    entry.lamp.color[3] = 1.f;
    entry.last_seen_ms = now;
    state.lamp_map.insert_or_assign(QuantizedLampKey(record.pos), entry);
  }

  if (lit == 0u && state.lamp_lit_samples != 0u) {
    state.lamp_empty_samples += 1u;
    if (state.lamp_empty_samples >= 2u) {
      WipeLampCache();
    }
  } else if (lit != 0u) {
    state.lamp_empty_samples = 0u;
  }
  state.lamp_lit_samples = static_cast<uint32_t>(lit);
  for (auto iterator = state.lamp_map.begin(); iterator != state.lamp_map.end();) {
    if (now > iterator->second.last_seen_ms && now - iterator->second.last_seen_ms > kWrvLampTtlMs) {
      iterator = state.lamp_map.erase(iterator);
    } else {
      ++iterator;
    }
  }
  state.lamp_table_dirty = true;
  context->Unmap(state.lamp_staging, 0u);
  state.lamp_map_pending = false;
  state.lamp_copy_pending = false;
}

inline void UploadLampTable(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  if (!state.lamp_table_dirty) return;
  state.lamp_upload_count = 0u;
  for (const auto& entry : state.lamp_map) {
    if (state.lamp_upload_count >= kWrvLampCapacity) break;
    state.lamp_upload[state.lamp_upload_count] = entry.second.lamp;
    state.lamp_upload_count += 1u;
  }
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (SUCCEEDED(context->Map(state.lamp_buffer, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
    std::memcpy(mapped.pData, state.lamp_upload.data(), state.lamp_upload_count * sizeof(WrvCachedLamp));
    context->Unmap(state.lamp_buffer, 0u);
    state.lamp_table_dirty = false;
  }
}

// ---------------------------------------------------------------- GPU passes

inline void BindComputeConstants(ID3D11DeviceContext* context, ID3D11Buffer* scene_cb) {
  std::array<ID3D11Buffer*, 2> wrv_constants = {g_backend.clipmap_cb, g_backend.pass_cb};
  context->CSSetConstantBuffers(11u, 2u, wrv_constants.data());
  if (scene_cb != nullptr) {
    context->CSSetConstantBuffers(0u, 1u, &scene_cb);
  }
}

inline void RunVoxelPasses(ID3D11DeviceContext* context, ID3D11ShaderResourceView* color,
                           ID3D11ShaderResourceView* mrt0, ID3D11ShaderResourceView* mrt1,
                           ID3D11ShaderResourceView* depth, ID3D11ShaderResourceView* deferred,
                           ID3D11ShaderResourceView* lamps, ID3D11ShaderResourceView* lamp_tiles,
                           ID3D11ShaderResourceView* csm, ID3D11Buffer* scene_cb) {
  WrvBackendState& state = g_backend;

  // Radiance.
  {
    PassBegin(context, kPassRadiance);
    std::array<ID3D11ShaderResourceView*, 8> srvs = {color, mrt0, mrt1, depth, deferred, lamps, lamp_tiles, csm};
    std::array<ID3D11ShaderResourceView*, 6> faces = {state.bounce_srv[0], state.bounce_srv[1], state.bounce_srv[2],
                                                       state.bounce_srv[3], state.bounce_srv[4], state.bounce_srv[5]};
    context->CSSetShaderResources(0u, 8u, srvs.data());
    context->CSSetShaderResources(10u, 6u, faces.data());
    BindComputeConstants(context, scene_cb);
    WrvPassCb radiance_pass = {};
    radiance_pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
    UploadPassConstants(context, radiance_pass);
    const float constants[4] = {2.f, 0.70f, 32.f, 0.f};
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(context->Map(state.radiance_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      std::memcpy(mapped.pData, constants, sizeof(constants));
      context->Unmap(state.radiance_cb, 0u);
      ID3D11Buffer* radiance_cb = state.radiance_cb;
      context->CSSetConstantBuffers(13u, 1u, &radiance_cb);
      context->CSSetSamplers(0u, 1u, &state.point_sampler);
      context->CSSetShader(state.radiance_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 1u, &state.radiance_uav, nullptr);
      context->Dispatch(CeilDiv(state.radiance_w, 8u), CeilDiv(state.radiance_h, 8u), 1u);
      context->CSSetUnorderedAccessViews(0u, 1u, nullptr, nullptr);
      context->CSSetSamplers(0u, 1u, nullptr);
    }
    context->CSSetShaderResources(0u, 8u, nullptr);
    context->CSSetShaderResources(10u, 6u, nullptr);
    PassEnd(context, kPassRadiance);
  }

  // Inject: 8 UAVs, u0/u1 tier+normal, u2..u7 faces.
  {
    PassBegin(context, kPassInject);
    std::array<ID3D11ShaderResourceView*, 4> srvs = {depth, mrt0, color, state.radiance_srv};
    std::array<ID3D11UnorderedAccessView*, 8> uavs = {
        state.albedo_uav, state.normal_uav, state.face_mip_uav[0][0], state.face_mip_uav[1][0],
        state.face_mip_uav[2][0], state.face_mip_uav[3][0], state.face_mip_uav[4][0], state.face_mip_uav[5][0]};
    WrvPassCb pass = {};
    pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
    UploadPassConstants(context, pass);
    context->CSSetShaderResources(0u, 4u, srvs.data());
    BindComputeConstants(context, scene_cb);
    context->CSSetShader(state.inject_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 8u, uavs.data(), nullptr);
    context->Dispatch(CeilDiv(state.screen_w, 8u), CeilDiv(state.screen_h, 8u), 1u);
    context->CSSetUnorderedAccessViews(0u, 8u, nullptr, nullptr);
    context->CSSetShaderResources(0u, 4u, nullptr);
    PassEnd(context, kPassInject);
  }

  // Relight: amortized slices per cascade. opacity_srv is deliberately absent at t2: the pass writes opacity mip 0
  // (u6), and a whole-chain SRV over the same texture would overlap that UAV subresource.
  {
    PassBegin(context, kPassRelight);
    std::array<ID3D11ShaderResourceView*, 4> srvs = {state.albedo_srv, state.normal_srv, nullptr, state.lamp_srv};
    std::array<ID3D11ShaderResourceView*, 6> faces = {state.bounce_srv[0], state.bounce_srv[1], state.bounce_srv[2],
                                                       state.bounce_srv[3], state.bounce_srv[4], state.bounce_srv[5]};
    std::array<ID3D11UnorderedAccessView*, 7> uavs = {
        state.face_mip_uav[0][0], state.face_mip_uav[1][0], state.face_mip_uav[2][0], state.face_mip_uav[3][0],
        state.face_mip_uav[4][0], state.face_mip_uav[5][0], state.opacity_mip_uav[0]};
    context->CSSetShaderResources(0u, 4u, srvs.data());
    context->CSSetShaderResources(10u, 6u, faces.data());
    BindComputeConstants(context, nullptr);
    context->CSSetShader(state.relight_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 7u, uavs.data(), nullptr);
    for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
      const uint32_t divisor = (state.tier == static_cast<uint32_t>(WrvTier::Low) || cascade != 0u) ? 4u : 2u;
      const uint32_t slices = std::max(1u, CeilDiv(state.grid[2], divisor));
      const uint32_t start = state.relight_cursor[cascade] < state.grid[2] ? state.relight_cursor[cascade] : 0u;
      const uint32_t count = std::min(slices, state.grid[2] - start);
      WrvPassCb pass = {};
      pass.state[0] = cascade;
      pass.state[1] = start;
      pass.state[2] = count;
      UploadPassConstants(context, pass);
      context->Dispatch(CeilDiv(state.grid[0], 8u), CeilDiv(state.grid[1], 8u), count);
      state.relight_cursor[cascade] = (start + count) % state.grid[2];
    }
    context->CSSetUnorderedAccessViews(0u, 7u, nullptr, nullptr);
    context->CSSetShaderResources(0u, 4u, nullptr);
    context->CSSetShaderResources(10u, 6u, nullptr);
    PassEnd(context, kPassRelight);
  }

  // Aniso mips: per cascade/per face two downsample levels, then copy mip 2 into the bounce texture. Source and
  // destination are adjacent mips of the same texture, so the bindings use single-mip SRVs: binding the whole chain
  // while writing a mip UAV overlaps and D3D11 rejects the dispatch.
  {
    PassBegin(context, kPassMips);
    context->CSSetShader(state.aniso_cs, nullptr, 0u);
    for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
      for (uint32_t face = 0u; face < kWrvFaceCount; ++face) {
        for (uint32_t mip = 1u; mip < kWrvAnisoMipCount; ++mip) {
          std::array<ID3D11ShaderResourceView*, 2> srvs = {state.face_mip_srv[face][mip - 1u],
                                                           state.opacity_mip_srv[mip - 1u]};
          std::array<ID3D11UnorderedAccessView*, 2> uavs = {state.face_mip_uav[face][mip],
                                                            state.opacity_mip_uav[mip]};
          WrvPassCb pass = {};
          pass.state[0] = cascade;
          pass.state[3] = face;
          pass.flags[2] = mip;
          UploadPassConstants(context, pass);
          context->CSSetShaderResources(0u, 2u, srvs.data());
          BindComputeConstants(context, nullptr);
          context->CSSetUnorderedAccessViews(0u, 2u, uavs.data(), nullptr);
          const uint32_t width = std::max(1u, state.grid[0] >> mip);
          const uint32_t height = std::max(1u, state.grid[1] >> mip);
          const uint32_t depth = std::max(1u, state.grid[2] >> mip);
          context->Dispatch(CeilDiv(width, 4u), CeilDiv(height, 4u), CeilDiv(depth, 4u));
          context->CSSetUnorderedAccessViews(0u, 2u, nullptr, nullptr);
          context->CSSetShaderResources(0u, 2u, nullptr);
        }
      }
    }
    for (uint32_t face = 0u; face < kWrvFaceCount; ++face) {
      const D3D11_BOX box = {
          .left = 0u,
          .top = 0u,
          .front = 0u,
          .right = std::max(1u, state.grid[0] / kWrvAnisoMipDivisor),
          .bottom = std::max(1u, state.grid[1] / kWrvAnisoMipDivisor),
          .back = std::max(1u, state.grid[2] / kWrvAnisoMipDivisor) * state.cascade_count,
      };
      context->CopySubresourceRegion(state.bounce_tex[face], 0u, 0u, 0u, 0u, state.face_tex[face],
                                     kWrvAnisoMipCount - 1u, &box);
    }
    PassEnd(context, kPassMips);
  }
}

inline void RunDebugPass(ID3D11DeviceContext* context, ID3D11ShaderResourceView* depth, ID3D11Buffer* scene_cb,
                         uint32_t view) {
  WrvBackendState& state = g_backend;
  if (view == 0u) return;
  std::array<ID3D11ShaderResourceView*, 6> first = {state.albedo_srv, state.normal_srv, state.opacity_srv,
                                                    depth, state.radiance_srv, state.octant_srv};
  std::array<ID3D11ShaderResourceView*, 6> faces = {state.face_srv[0], state.face_srv[1], state.face_srv[2],
                                                    state.face_srv[3], state.face_srv[4], state.face_srv[5]};
  WrvPassCb pass = {};
  pass.flags[0] = view;
  pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
  UploadPassConstants(context, pass);
  context->CSSetShaderResources(0u, 6u, first.data());
  context->CSSetShaderResources(10u, 6u, faces.data());
  BindComputeConstants(context, scene_cb);
  context->CSSetShader(state.debug_cs, nullptr, 0u);
  context->CSSetUnorderedAccessViews(0u, 1u, &state.debug_uav, nullptr);
  context->Dispatch(CeilDiv(state.screen_w, 8u), CeilDiv(state.screen_h, 8u), 1u);
  context->CSSetUnorderedAccessViews(0u, 1u, nullptr, nullptr);
  context->CSSetShaderResources(0u, 6u, nullptr);
  context->CSSetShaderResources(10u, 6u, nullptr);
}

inline float* TimingField(WrvPassTimings& timings, uint32_t pass) {
  switch (pass) {
    case kPassVoxelize: return &timings.voxelize_ms;
    case kPassRadiance: return &timings.radiance_ms;
    case kPassInject: return &timings.inject_ms;
    case kPassRelight: return &timings.relight_ms;
    case kPassMips: return &timings.mips_ms;
    default: return &timings.total_ms;
  }
}

inline bool IsKaiLightingHash(uint32_t hash) { return hash == 0x430ED091u || hash == 0xF6C55E5Fu; }

inline ID3D11DeviceContext* GetImmediateContext(reshade::api::command_list* cmd_list) {
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return nullptr;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return nullptr;
  return context;
}

// Releasing a debug texture while its SRV is still bound to t53 keeps the resource alive; always unbind first.
inline void UnbindDebug(ID3D11DeviceContext* context) {
  if (context == nullptr || !g_backend.t53_bound) return;
  ID3D11ShaderResourceView* null_view = nullptr;
  context->PSSetShaderResources(53u, 1u, &null_view);
  g_backend.t53_bound = false;
}

// Exact pipeline state is saved and restored around each reissue; the game's draw continues untouched afterwards.
inline bool AdmitVoxelizerDraw(ID3D11DeviceContext* context) {
  D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  context->IAGetPrimitiveTopology(&topology);
  if (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) {
    return false;
  }
  ID3D11GeometryShader* geometry = nullptr;
  context->GSGetShader(&geometry, nullptr, nullptr);
  ID3D11HullShader* hull = nullptr;
  context->HSGetShader(&hull, nullptr, nullptr);
  ID3D11DomainShader* domain = nullptr;
  context->DSGetShader(&domain, nullptr, nullptr);
  std::array<ID3D11Buffer*, D3D11_SO_BUFFER_SLOT_COUNT> stream_output = {};
  context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, stream_output.data());
  bool stream_output_bound = false;
  for (auto* target : stream_output) {
    if (target == nullptr) continue;
    stream_output_bound = true;
    target->Release();
  }
  if (geometry != nullptr) geometry->Release();
  if (hull != nullptr) hull->Release();
  if (domain != nullptr) domain->Release();
  if (stream_output_bound) return false;
  ID3D11PixelShader* pixel_shader = nullptr;
  std::array<ID3D11ClassInstance*, 1> class_instances = {};
  UINT class_instance_count = 1u;
  context->PSGetShader(&pixel_shader, class_instances.data(), &class_instance_count);
  if (pixel_shader != nullptr) pixel_shader->Release();
  if (class_instances[0] != nullptr) class_instances[0]->Release();
  return class_instance_count == 0u;
}

inline void CaptureStaticDraw(ID3D11DeviceContext* context, const internal::DrawCall& call,
                              const internal::VertexShaderInfo& vertex, bool shadow) {
  WrvBackendState& state = g_backend;
  if (shadow && (!vertex.shadow_world_compatible || vertex.shadow_cb_slot < 0)) return;
  if (!(call.indirect == false || call.indirect_draw_count == 1u)) return;

  const uint32_t source_tag = shadow ? 0u : 1u;
  const uint64_t key = ComputeStaticKey(context, call, vertex.hash, source_tag);
  const bool first_this_frame = state.frame_keys.insert(key).second;
  if (!first_this_frame) {
    if (shadow) state.total_shadow_dedup += 1u;
    return;
  }
  const auto captured = state.captured_epoch.find(key);
  if (captured != state.captured_epoch.end() && captured->second == state.clipmap_epoch) {
    state.total_cache_hits += 1u;
    return;
  }

  uint64_t triangles = kIndirectTriangleEstimate;
  if (!call.indirect) {
    const D3D11_PRIMITIVE_TOPOLOGY topology = [context]() {
      D3D11_PRIMITIVE_TOPOLOGY value = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
      context->IAGetPrimitiveTopology(&value);
      return value;
    }();
    const uint64_t primitives = topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
        ? static_cast<uint64_t>(call.count) / 3u
        : (call.count >= 3u ? static_cast<uint64_t>(call.count) - 2u : 0u);
    triangles = primitives * call.instance_count;
  }
  if (state.frame_reissues >= kMaxReissuesPerFrame
      || (state.frame_reissue_triangles != 0u
          && state.frame_reissue_triangles + triangles > kMaxReissueTrianglesPerFrame)) {
    return;
  }
  if (!AdmitVoxelizerDraw(context)) return;

  ID3D11Buffer* scene_cb = nullptr;
  if (!shadow && vertex.scene_cb_slot >= 0) {
    context->VSGetConstantBuffers(static_cast<UINT>(vertex.scene_cb_slot), 1u, &scene_cb);
    if (scene_cb == nullptr) return;
  }

  // Bracket the reissued draw so the sample covers voxelizer work and not the game commands around it. Only the first
  // reissue of a frame is sampled: a single query triple cannot hold more than one pending sample, so this is a
  // per-draw sample reported as voxelize_draw, not a pass total. Accumulating every reissue needs a query pool (M2).
  PassBegin(context, kPassVoxelize);
  IssueVoxelizerDraw(context, call, shadow, vertex.shadow_cb_slot, scene_cb);
  PassEnd(context, kPassVoxelize);
  if (scene_cb != nullptr) scene_cb->Release();

  state.captured_epoch.insert_or_assign(key, state.clipmap_epoch);
  state.frame_reissues += 1u;
  state.frame_reissue_triangles += triangles;
  if (call.indirect) {
    state.total_reissue_indirect += 1u;
  } else {
    state.total_reissue_direct += 1u;
  }
}

inline void RunLightingPasses(ID3D11DeviceContext* context, uint32_t ps_hash) {
  WrvBackendState& state = g_backend;
  if (!IsKaiLightingHash(ps_hash) || state.radiance_tex == nullptr || state.albedo_tex == nullptr) {
    if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = 0.f;
    UnbindDebug(context);
    return;
  }

  const uint32_t depth_register = g_lighting_depth_register.load(std::memory_order_relaxed);
  const bool depth_register_valid = depth_register != std::numeric_limits<uint32_t>::max();
  auto fetch = [context](uint32_t reg) -> ID3D11ShaderResourceView* {
    ID3D11ShaderResourceView* view = nullptr;
    context->PSGetShaderResources(reg, 1u, &view);
    return view;
  };
  ID3D11ShaderResourceView* color = fetch(0u);
  ID3D11ShaderResourceView* mrt0 = fetch(1u);
  ID3D11ShaderResourceView* mrt1 = fetch(2u);
  ID3D11ShaderResourceView* depth = depth_register_valid ? fetch(depth_register) : nullptr;
  ID3D11ShaderResourceView* deferred = fetch(5u);
  ID3D11ShaderResourceView* lamps = fetch(11u);
  ID3D11ShaderResourceView* lamp_tiles = fetch(12u);
  ID3D11ShaderResourceView* csm = fetch(16u);
  ID3D11Buffer* scene_cb = nullptr;
  context->PSGetConstantBuffers(falcom_world::contract::kSceneCbSlot, 1u, &scene_cb);

  const bool inputs_ready = color != nullptr && mrt0 != nullptr && mrt1 != nullptr && depth != nullptr
      && deferred != nullptr && lamps != nullptr && lamp_tiles != nullptr && csm != nullptr && scene_cb != nullptr;
  if (!inputs_ready) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      g_log_ring.Push(state.frame_index, "wrv",
                      std::format("lighting inputs incomplete color={} mrt0={} mrt1={} depth={} deferred={} "
                                  "lamps={} tiles={} csm={} scene={}",
                                  color != nullptr, mrt0 != nullptr, mrt1 != nullptr, depth != nullptr,
                                  deferred != nullptr, lamps != nullptr, lamp_tiles != nullptr, csm != nullptr,
                                  scene_cb != nullptr));
    }
    if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = 0.f;
    UnbindDebug(context);
    for (ID3D11ShaderResourceView* view : {color, mrt0, mrt1, depth, deferred, lamps, lamp_tiles, csm}) {
      if (view != nullptr) view->Release();
    }
    if (scene_cb != nullptr) scene_cb->Release();
    return;
  }

  SampleLampBuffer(context);
  UploadLampTable(context);
  UploadClipmapConstants(context);
  RunVoxelPasses(context, color, mrt0, mrt1, depth, deferred, lamps, lamp_tiles, csm, scene_cb);

  const uint32_t debug_view = static_cast<uint32_t>(std::clamp(
      static_cast<int>(std::lround(std::isfinite(g_debug_view) ? g_debug_view : 0.f)), 0,
      static_cast<int>(WrvDebugView::COUNT) - 1));
  ID3D11ShaderResourceView* null_view = nullptr;
  if (debug_view != 0u) {
    RunDebugPass(context, depth, scene_cb, debug_view);
    context->PSSetShaderResources(53u, 1u, &state.debug_srv);
    state.t53_bound = true;
  } else {
    context->PSSetShaderResources(53u, 1u, &null_view);
    state.t53_bound = false;
  }
  if (g_flag_enabled != nullptr) *g_flag_enabled = 1.f;
  if (g_flag_debug_view != nullptr) *g_flag_debug_view = static_cast<float>(debug_view);
  if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = debug_view != 0u ? 1.f : 0.f;

  for (ID3D11ShaderResourceView* view : {color, mrt0, mrt1, depth, deferred, lamps, lamp_tiles, csm}) {
    if (view != nullptr) view->Release();
  }
  if (scene_cb != nullptr) scene_cb->Release();
}

inline void ObserveWrvDraw(reshade::api::command_list* cmd_list, const internal::DrawCall& call) {
  const uint32_t tier = DesiredTier();
  WrvBackendState& state = g_backend;
  if (tier == 0u) {
    if (state.tier != 0u || state.t53_bound) {
      if (state.t53_bound) {
        if (ID3D11DeviceContext* context = GetImmediateContext(cmd_list); context != nullptr) {
          ID3D11ShaderResourceView* null_view = nullptr;
          context->PSSetShaderResources(53u, 1u, &null_view);
        }
      }
      if (state.tier != 0u) ReleaseAll(state);
      state.t53_bound = false;
    }
    state.failed_tier = 0u;
    if (g_flag_enabled != nullptr) *g_flag_enabled = 0.f;
    if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = 0.f;
    return;
  }
  ID3D11DeviceContext* context = GetImmediateContext(cmd_list);
  if (context == nullptr) return;

  ID3D11Device* device = nullptr;
  context->GetDevice(&device);
  if (device == nullptr) return;
  if (state.tier != 0u && state.tier != tier) UnbindDebug(context);
  const bool resources_ready = EnsureWorldResources(device, tier);
  if (!resources_ready) {
    device->Release();
    return;
  }

  const auto& render = internal::g_render;
  const uint64_t frame = render.frame;
  if (state.last_seen_frame != frame) {
    state.last_seen_frame = frame;
    state.frame_index = frame;
    state.frame_keys.clear();
    state.frame_reissues = 0u;
    state.frame_reissue_triangles = 0u;
    ClearFrameOctantMask(context);
    UpdateClipmapOrigins(context, render.camera_pos);
    UploadClipmapConstants(context);
  }
  if (render.depth_w != 0u && render.depth_h != 0u
      && (state.screen_w != render.depth_w || state.screen_h != render.depth_h || state.radiance_tex == nullptr)) {
    UnbindDebug(context);
    CreateScreenResources(device, render.depth_w, render.depth_h);
    UploadClipmapConstants(context);
  }
  device->Release();

  uint32_t ps_hash = renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader);
  if (IsKaiLightingHash(ps_hash)) {
    RunLightingPasses(context, ps_hash);
    return;
  }

  uint64_t vertex_pipeline = 0u;
  uint64_t pixel_pipeline = 0u;
  if (auto* shader_state = renodx::utils::shader::GetCurrentState(cmd_list); shader_state != nullptr) {
    vertex_pipeline = shader_state->stage_states[renodx::utils::shader::VERTEX_INDEX].pipeline.handle;
    pixel_pipeline = shader_state->stage_states[renodx::utils::shader::PIXEL_INDEX].pipeline.handle;
  }
  internal::VertexShaderInfo vertex = {};
  internal::PixelShaderInfo pixel = {};
  bool pixel_known = false;
  {
    const std::shared_lock lock(internal::g_shaders.mutex);
    if (const auto found = internal::g_shaders.vertex.find(vertex_pipeline); found != internal::g_shaders.vertex.end()) {
      vertex = found->second;
    }
    if (const auto found = internal::g_shaders.pixel.find(pixel_pipeline); found != internal::g_shaders.pixel.end()) {
      pixel = found->second;
      pixel_known = true;
    }
  }

  std::array<ID3D11RenderTargetView*, 8> rtvs = {};
  ID3D11DepthStencilView* dsv = nullptr;
  context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv);
  uint32_t rtv_count = 0u;
  for (auto* rtv : rtvs) {
    if (rtv != nullptr) rtv_count += 1u;
  }

  const bool shadow = dsv != nullptr && vertex.view == falcom_world::contract::VsView::Light;
  const bool gbuffer = dsv != nullptr && vertex.view == falcom_world::contract::VsView::Camera && rtv_count >= 2u
      && vertex.vs_class == falcom_world::contract::VsClass::Rigid && pixel_known && !pixel.alpha_tested
      && !pixel.non_static_caster;
  if ((shadow || gbuffer) && (!call.indirect || call.indirect_draw_count == 1u)) {
    CaptureStaticDraw(context, call, vertex, shadow);
  }

  for (auto* rtv : rtvs) {
    if (rtv != nullptr) rtv->Release();
  }
  if (dsv != nullptr) dsv->Release();
}

inline void PollOctantReadback(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  if (state.octant_staging == nullptr) return;
  if (!state.octant_map_pending) {
    const D3D11_BOX box = {.left = 0u, .top = 0u, .front = 0u, .right = 8u, .bottom = 1u, .back = 1u};
    context->CopySubresourceRegion(state.octant_staging, 0u, 0u, 0u, 0u, state.octant_buffer, 0u, &box);
    state.octant_map_pending = true;
    return;
  }
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  const HRESULT result = context->Map(state.octant_staging, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == DXGI_ERROR_WAS_STILL_DRAWING) return;
  if (result == S_OK) {
    std::array<uint32_t, 2> words = {};
    std::memcpy(words.data(), mapped.pData, sizeof(words));
    state.octant_frame = words[0];
    state.octant_clipmap = words[1];
    context->Unmap(state.octant_staging, 0u);
  }
  state.octant_map_pending = false;
}

inline void PollPassTimings(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  for (uint32_t pass = 0u; pass < kPassCount; ++pass) {
    const double measured = internal::QueryTriplePoll(context, &state.pass_timings[pass]);
    if (measured < 0.0) continue;
    float& field = *TimingField(state.timings, pass);
    field = field <= 0.f ? static_cast<float>(measured) : field * 0.9f + static_cast<float>(measured) * 0.1f;
  }
}

inline void PublishRuntimeStats() {
  WrvBackendState& state = g_backend;
  const std::unique_lock lock(g_runtime_stats.mutex);
  g_runtime_stats.tier = state.tier;
  g_runtime_stats.debug_view = static_cast<uint32_t>(std::clamp(
      static_cast<int>(std::lround(std::isfinite(g_debug_view) ? g_debug_view : 0.f)), 0,
      static_cast<int>(WrvDebugView::COUNT) - 1));
  g_runtime_stats.internal_depth_w = state.screen_w;
  g_runtime_stats.internal_depth_h = state.screen_h;
  g_runtime_stats.wrv_vram_bytes = state.vram_bytes;
  g_runtime_stats.voxel_octants_frame = state.octant_frame;
  g_runtime_stats.voxel_octants_clipmap = state.octant_clipmap;
  g_runtime_stats.static_reissue_direct = state.total_reissue_direct;
  g_runtime_stats.static_reissue_indirect = state.total_reissue_indirect;
  g_runtime_stats.static_cache_hits = state.total_cache_hits;
  g_runtime_stats.static_shadow_dedup_hits = state.total_shadow_dedup;
  g_runtime_stats.lamp_cache_active = state.lamp_upload_count;
  // total_ms belongs to WRV: it is the sum of the four passes measured as whole-frame passes. voxelize_ms is a
  // one-draw sample (see the reissue path) and is deliberately excluded from this sum. The M0 frame total
  // (g_render.total_ms) is a different measurement and must not overwrite it.
  WrvPassTimings timings = state.timings;
  timings.total_ms = timings.radiance_ms + timings.inject_ms + timings.relight_ms + timings.mips_ms;
  g_runtime_stats.timings = timings;
}

// ---------------------------------------------------------------- public callbacks

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                   uint32_t first_vertex, uint32_t first_instance) {
  internal::DrawCall call = {.count = vertex_count, .instance_count = instance_count, .first = first_vertex,
                             .first_instance = first_instance};
  ObserveWrvDraw(cmd_list, call);
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  internal::DrawCall call = {.indexed = true, .count = index_count, .instance_count = instance_count,
                             .first = first_index, .vertex_offset = static_cast<uint32_t>(vertex_offset),
                             .first_instance = first_instance};
  ObserveWrvDraw(cmd_list, call);
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource buffer, uint64_t offset, uint32_t draw_count,
                                     uint32_t stride) {
  (void)stride;
  if (type == reshade::api::indirect_command::draw || type == reshade::api::indirect_command::draw_indexed) {
    internal::DrawCall call = {
        .indexed = type == reshade::api::indirect_command::draw_indexed,
        .indirect = true,
        .arguments = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(buffer.handle)),  // NOLINT(performance-no-int-to-ptr)
        .arguments_offset = static_cast<uint32_t>(offset),
        .indirect_draw_count = draw_count,
    };
    ObserveWrvDraw(cmd_list, call);
  }
  return false;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                      const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
  (void)swapchain;
  if (DesiredTier() == 0u) {
    WrvBackendState& state = g_backend;
    if (state.t53_bound && queue != nullptr) {
      if (auto* immediate = queue->get_immediate_command_list(); immediate != nullptr) {
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
        if (context != nullptr) {
          ID3D11ShaderResourceView* null_view = nullptr;
          context->PSSetShaderResources(53u, 1u, &null_view);
        }
      }
      state.t53_bound = false;
    }
    if (state.tier != 0u) ReleaseAll(state);
    state.failed_tier = 0u;
    if (g_flag_enabled != nullptr) *g_flag_enabled = 0.f;
    if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = 0.f;
    PublishRuntimeStats();
    return;
  }
  if (queue == nullptr) return;
  auto* immediate = queue->get_immediate_command_list();
  if (immediate == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return;
  WrvBackendState& state = g_backend;
  if (state.tier == 0u) return;

  PollLampReadback(context);
  PollOctantReadback(context);
  PollPassTimings(context);
  PublishRuntimeStats();
}

inline void OnDestroyDevice(reshade::api::device* device) {
  (void)device;
  ReleaseAll(g_backend);
  if (g_flag_enabled != nullptr) *g_flag_enabled = 0.f;
  if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = 0.f;
}

}  // namespace backend
}  // namespace falcom_wrv
