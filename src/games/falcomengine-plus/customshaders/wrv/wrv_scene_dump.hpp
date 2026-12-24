#pragma once

// WRV full 3D scene dumper: captures one complete frame of Falcom's world geometry via D3D11 Stream-Out after the game's
// own vertex shaders, plus unique t0 diffuse textures, constant buffers, and key WRV/engine GPU textures to
// <game_dir>/renodx-dev/falcomengine-plus/wrv_scene/.

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "../../../../utils/directx.hpp"
#include "../../../../utils/path.hpp"
#include "../../world/contract/shader_registry.hpp"
#include "./wrv_report.hpp"
#include "./wrv_types.hpp"

namespace falcom_wrv {
namespace scene_dump {

inline constexpr uint32_t kMaxSoVertices = 131072u;  // 4 MB / 32 bytes
inline constexpr uint32_t kMaxTexDim = 512u;
inline constexpr uint32_t kSoQueryTimeoutMs = 1000u;

enum class Phase : uint32_t {
  Idle = 0,
  Armed,
  Capturing,
  Done,
  Failed,
};

inline bool IsBusy(Phase phase) {
  return phase == Phase::Armed || phase == Phase::Capturing;
}

struct alignas(4) WrvDumpVertex {
  float pos[3];
  float normal[3];
  float uv[2];
};
static_assert(sizeof(WrvDumpVertex) == 32u);

struct TextureHeader {
  uint32_t width;
  uint32_t height;
  uint32_t slices;
  uint32_t dxgi_format;
};
static_assert(sizeof(TextureHeader) == 16u);

enum class DrawCategory : uint32_t {
  GBufferRigid = 0,
  Shadow = 1,
  Skinned = 2,
  Foliage = 3,
  AlphaTested = 4,
  Forward = 5,
  Other = 6,
};

struct DrawRecord {
  uint32_t id = 0u;
  uint64_t vertex_offset = 0u;
  uint32_t vertex_count = 0u;
  uint32_t shadow = 0u;
  uint32_t foliage = 0u;
  uint32_t has_uv = 0u;
  int32_t tex_id = -1;
  uint32_t vs_hash = 0u;
  uint32_t ps_hash = 0u;
  uint32_t category = 0u;
};

struct DumpPublication {
  mutable std::shared_mutex mutex;
  uint32_t draw_count = 0u;
  uint64_t vertex_count = 0u;
  uint32_t texture_count = 0u;
  std::string output_directory = {};
  std::string error = {};
};
inline DumpPublication g_publication;

struct DumpStatus {
  Phase phase = Phase::Idle;
  uint32_t draw_count = 0u;
  uint64_t vertex_count = 0u;
  uint32_t texture_count = 0u;
  std::string output_directory = {};
  std::string error = {};
};

struct DumpState {
  std::filesystem::path directory = {};
  std::filesystem::path textures_directory = {};
  std::ofstream vertices_file = {};
  std::vector<DrawRecord> draws = {};
  std::unordered_map<ID3D11Resource*, int32_t> texture_map = {};
  uint64_t total_vertices = 0u;
  uint32_t next_texture_id = 0u;
  bool lighting_dumped = false;
  bool water_dumped = false;

  // Manifest metadata recorded during the dump frame.
  WrvGameProfile game_profile = WrvGameProfile::Unsupported;
  bool depth_inverted = false;
  uint32_t internal_w = 0u;
  uint32_t internal_h = 0u;
  uint32_t water_w = 0u;
  uint32_t water_h = 0u;
  uint32_t probe_res = 0u;
  float probe_range = 0.f;
  std::array<float, 3> camera_pos = {};
  std::array<float, 3> probe_centre = {};

  // Temporary D3D11 resources allocated for the dump frame and released on finish/abort.
  ID3D11GeometryShader* shadow_so_gs = nullptr;
  ID3D11GeometryShader* camera_so_gs = nullptr;
  std::array<ID3D11GeometryShader*, 6> camera_uv_so_gs = {};
  ID3D11ComputeShader* tex_resolve_cs = nullptr;
  ID3D11ComputeShader* env_cube_cs = nullptr;
  ID3D11SamplerState* linear_sampler = nullptr;
  ID3D11Buffer* so_buffer = nullptr;
  ID3D11Buffer* so_staging = nullptr;
  ID3D11Query* so_query = nullptr;
};

inline DumpState g_dump;
inline std::atomic<uint32_t> g_phase{static_cast<uint32_t>(Phase::Idle)};
inline std::atomic<bool> g_requested{false};

inline Phase CurrentPhase() {
  return static_cast<Phase>(g_phase.load(std::memory_order_relaxed));
}

inline void RequestDump() {
  g_requested.store(true, std::memory_order_relaxed);
}

inline void PublishState(Phase phase, uint32_t draw_count, uint64_t vertex_count, uint32_t texture_count,
                         std::string_view directory, std::string_view error) {
  {
    const std::unique_lock lock(g_publication.mutex);
    g_publication.draw_count = draw_count;
    g_publication.vertex_count = vertex_count;
    g_publication.texture_count = texture_count;
    g_publication.output_directory.assign(directory);
    g_publication.error.assign(error);
  }
  g_phase.store(static_cast<uint32_t>(phase), std::memory_order_relaxed);
}

inline DumpStatus GetStatus() {
  DumpStatus status = {};
  status.phase = CurrentPhase();
  {
    const std::shared_lock lock(g_publication.mutex);
    status.draw_count = g_publication.draw_count;
    status.vertex_count = g_publication.vertex_count;
    status.texture_count = g_publication.texture_count;
    status.output_directory = g_publication.output_directory;
    status.error = g_publication.error;
  }
  return status;
}

inline constexpr const char WRV_DUMP_HLSL_SOURCE[] = R"hlsl(
cbuffer WrvCameraScene : register(b2)
{
  float4x4 wrv_view_proj_inv : packoffset(c20);
};

cbuffer WrvProbe : register(b9)
{
  float4 wrv_probe_front_centre;
  float4 wrv_probe_back_centre;
  float4 wrv_probe_params;
};

struct WrvDumpInput
{
  float4 position : SV_Position;
};

struct WrvDumpOutput
{
  float3 pos : POSITION;
  float3 normal : NORMAL;
  float2 uv : TEXCOORD;
};

bool WrvShadowWorldTriangle(float4 clip[3], inout float3 world[3])
{
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    if (abs(clip[corner].w) <= 1e-4) return false;
    world[corner] = clip[corner].xyz / clip[corner].w;
  }
  return true;
}

bool WrvCameraWorldTriangle(float4 clip[3], inout float3 world[3])
{
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    if (!all(isfinite(clip[corner]))) return false;
    const float4 world_h = mul(clip[corner], wrv_view_proj_inv);
    if (!all(isfinite(world_h)) || abs(world_h.w) <= 1e-4) return false;
    world[corner] = world_h.xyz / world_h.w;
  }
  return true;
}

void EmitDumpTriangle(float3 world[3], float2 uv[3], inout TriangleStream<WrvDumpOutput> stream)
{
  float3 normal = cross(world[1] - world[0], world[2] - world[0]);
  const float len_sq = dot(normal, normal);
  if (!isfinite(len_sq) || len_sq < 1e-12) return;
  normal = normal * rsqrt(len_sq);
  [unroll]
  for (uint i = 0u; i < 3u; ++i)
  {
    if (!all(isfinite(world[i]))) return;
  }
  WrvDumpOutput output;
  output.normal = normal;
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    output.pos = world[corner];
    output.uv = all(isfinite(uv[corner])) ? uv[corner] : float2(0.0, 0.0);
    stream.Append(output);
  }
  stream.RestartStrip();
}

[maxvertexcount(3)]
void WrvDumpShadowGS(triangle WrvDumpInput input[3], inout TriangleStream<WrvDumpOutput> stream)
{
  float4 clip[3] = {input[0].position, input[1].position, input[2].position};
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)};
  float2 uv[3] = {float2(0.0, 0.0), float2(0.0, 0.0), float2(0.0, 0.0)};
  if (!WrvShadowWorldTriangle(clip, world)) return;
  EmitDumpTriangle(world, uv, stream);
}

[maxvertexcount(3)]
void WrvDumpCameraGS(triangle WrvDumpInput input[3], inout TriangleStream<WrvDumpOutput> stream)
{
  float4 clip[3] = {input[0].position, input[1].position, input[2].position};
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)};
  float2 uv[3] = {float2(0.0, 0.0), float2(0.0, 0.0), float2(0.0, 0.0)};
  if (!WrvCameraWorldTriangle(clip, world)) return;
  EmitDumpTriangle(world, uv, stream);
}

struct WrvDumpUvReg1Input { float4 position : SV_Position; float2 uv : TEXCOORD0; };
struct WrvDumpUvReg2Input { float4 position : SV_Position; float4 p1 : PAD0; float2 uv : TEXCOORD0; };
struct WrvDumpUvReg3Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float2 uv : TEXCOORD0; };
struct WrvDumpUvReg4Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 p3 : PAD2; float2 uv : TEXCOORD0; };
struct WrvDumpUvReg5Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 p3 : PAD2; float4 p4 : PAD3; float2 uv : TEXCOORD0; };
struct WrvDumpUvReg6Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 p3 : PAD2; float4 p4 : PAD3; float4 p5 : PAD4; float2 uv : TEXCOORD0; };

#define WRV_DUMP_CAMERA_UV_GS(NAME, INPUT_TYPE, UV_EXPR) \
[maxvertexcount(3)] \
void NAME(triangle INPUT_TYPE input[3], inout TriangleStream<WrvDumpOutput> stream) \
{ \
  const float zero = step(1e30, wrv_probe_params.x); \
  float4 clip[3] = {input[0].position, input[1].position, input[2].position}; \
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)}; \
  float2 uv[3] = {UV_EXPR(0), UV_EXPR(1), UV_EXPR(2)}; \
  if (!WrvCameraWorldTriangle(clip, world)) return; \
  EmitDumpTriangle(world, uv, stream); \
}

#define WRV_DUMP_UV1(c) (input[c].uv)
#define WRV_DUMP_UV2(c) (input[c].uv + input[c].p1.xy * zero)
#define WRV_DUMP_UV3(c) (input[c].uv + (input[c].p1.xy + input[c].p2.xy) * zero)
#define WRV_DUMP_UV4(c) (input[c].uv + (input[c].p1.xy + input[c].p2.xy + input[c].p3.xy) * zero)
#define WRV_DUMP_UV5(c) (input[c].uv + (input[c].p1.xy + input[c].p2.xy + input[c].p3.xy + input[c].p4.xy) * zero)
#define WRV_DUMP_UV6(c) (input[c].uv + (input[c].p1.xy + input[c].p2.xy + input[c].p3.xy + input[c].p4.xy + input[c].p5.xy) * zero)

WRV_DUMP_CAMERA_UV_GS(WrvDumpCameraUvReg1GS, WrvDumpUvReg1Input, WRV_DUMP_UV1)
WRV_DUMP_CAMERA_UV_GS(WrvDumpCameraUvReg2GS, WrvDumpUvReg2Input, WRV_DUMP_UV2)
WRV_DUMP_CAMERA_UV_GS(WrvDumpCameraUvReg3GS, WrvDumpUvReg3Input, WRV_DUMP_UV3)
WRV_DUMP_CAMERA_UV_GS(WrvDumpCameraUvReg4GS, WrvDumpUvReg4Input, WRV_DUMP_UV4)
WRV_DUMP_CAMERA_UV_GS(WrvDumpCameraUvReg5GS, WrvDumpUvReg5Input, WRV_DUMP_UV5)
WRV_DUMP_CAMERA_UV_GS(WrvDumpCameraUvReg6GS, WrvDumpUvReg6Input, WRV_DUMP_UV6)
)hlsl";

inline constexpr const char WRV_DUMP_CS_SOURCE[] = R"hlsl(
Texture2D<float4> src_tex : register(t0);
TextureCube<float4> src_cube : register(t1);
SamplerState src_sampler : register(s0);
RWTexture2D<unorm float4> dst_tex : register(u0);
RWTexture2DArray<float4> dst_cube : register(u1);

[numthreads(8, 8, 1)]
void WrvDumpTexCS(uint3 tid : SV_DispatchThreadID)
{
  uint w, h;
  dst_tex.GetDimensions(w, h);
  if (tid.x >= w || tid.y >= h) return;
  const float2 uv = (float2(tid.xy) + 0.5) / float2(w, h);
  dst_tex[tid.xy] = saturate(src_tex.SampleLevel(src_sampler, uv, 0.0));
}

[numthreads(8, 8, 1)]
void WrvDumpEnvCubeCS(uint3 tid : SV_DispatchThreadID)
{
  uint w, h, d;
  dst_cube.GetDimensions(w, h, d);
  if (tid.x >= w || tid.y >= h || tid.z >= d) return;
  const float2 uv = (float2(tid.xy) + 0.5) / float2(w, h) * 2.0 - 1.0;
  float3 dir = float3(0.0, 0.0, 1.0);
  if (tid.z == 0u)      dir = float3( 1.0, -uv.y, -uv.x);
  else if (tid.z == 1u) dir = float3(-1.0, -uv.y,  uv.x);
  else if (tid.z == 2u) dir = float3( uv.x,  1.0,  uv.y);
  else if (tid.z == 3u) dir = float3( uv.x, -1.0, -uv.y);
  else if (tid.z == 4u) dir = float3( uv.x, -uv.y,  1.0);
  else                  dir = float3(-uv.x, -uv.y, -1.0);
  dst_cube[tid] = src_cube.SampleLevel(src_sampler, dir, 0.0);
}
)hlsl";

inline void ReleaseGpuResources() {
  DumpState& dump = g_dump;
  auto release = [](auto*& ptr) {
    if (ptr != nullptr) {
      ptr->Release();
      ptr = nullptr;
    }
  };
  release(dump.shadow_so_gs);
  release(dump.camera_so_gs);
  for (auto*& gs : dump.camera_uv_so_gs) release(gs);
  release(dump.tex_resolve_cs);
  release(dump.env_cube_cs);
  release(dump.linear_sampler);
  release(dump.so_buffer);
  release(dump.so_staging);
  release(dump.so_query);
}

inline void CloseSession() {
  DumpState& dump = g_dump;
  if (dump.vertices_file.is_open()) {
    dump.vertices_file.flush();
    dump.vertices_file.close();
  }
  dump.draws.clear();
  dump.texture_map.clear();
  ReleaseGpuResources();
}

inline void AbortDump(std::string_view reason) {
  DumpState& dump = g_dump;
  const uint32_t draws = static_cast<uint32_t>(dump.draws.size());
  const uint64_t verts = dump.total_vertices;
  const uint32_t textures = dump.next_texture_id;
  const std::string dir = dump.directory.string();
  CloseSession();
  PublishState(Phase::Failed, draws, verts, textures, dir, reason);
}

inline bool EnsureDumpResources(ID3D11Device* device) {
  DumpState& dump = g_dump;
  if (dump.so_buffer != nullptr) return true;
  if (renodx::utils::directx::pD3DCompile == nullptr) {
    renodx::utils::directx::Initialize();
  }
  if (renodx::utils::directx::pD3DCompile == nullptr) {
    AbortDump("D3DCompile unavailable");
    return false;
  }

  const D3D11_SO_DECLARATION_ENTRY so_decl[] = {
      {.Stream = 0u, .SemanticName = "POSITION", .SemanticIndex = 0u, .StartComponent = 0u, .ComponentCount = 3u, .OutputSlot = 0u},
      {.Stream = 0u, .SemanticName = "NORMAL", .SemanticIndex = 0u, .StartComponent = 0u, .ComponentCount = 3u, .OutputSlot = 0u},
      {.Stream = 0u, .SemanticName = "TEXCOORD", .SemanticIndex = 0u, .StartComponent = 0u, .ComponentCount = 2u, .OutputSlot = 0u},
  };
  const UINT stride = sizeof(WrvDumpVertex);

  const auto compile_so_gs = [&](const char* entry, ID3D11GeometryShader** out) -> bool {
    ID3DBlob* code = nullptr;
    ID3DBlob* errors = nullptr;
    const HRESULT hr = renodx::utils::directx::pD3DCompile(
        WRV_DUMP_HLSL_SOURCE, std::strlen(WRV_DUMP_HLSL_SOURCE), "wrv_scene_dump_gs", nullptr, nullptr, entry,
        "gs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &errors);
    if (errors != nullptr) errors->Release();
    if (FAILED(hr) || code == nullptr) {
      if (code != nullptr) code->Release();
      return false;
    }
    const HRESULT create_hr = device->CreateGeometryShaderWithStreamOutput(
        code->GetBufferPointer(), code->GetBufferSize(), so_decl, static_cast<UINT>(std::size(so_decl)), &stride, 1u,
        D3D11_SO_NO_RASTERIZED_STREAM, nullptr, out);
    code->Release();
    return SUCCEEDED(create_hr);
  };

  if (!compile_so_gs("WrvDumpShadowGS", &dump.shadow_so_gs)
      || !compile_so_gs("WrvDumpCameraGS", &dump.camera_so_gs)) {
    AbortDump("failed to compile SO geometry shaders");
    return false;
  }
  const std::array<const char*, 6> uv_entries = {
      "WrvDumpCameraUvReg1GS", "WrvDumpCameraUvReg2GS", "WrvDumpCameraUvReg3GS",
      "WrvDumpCameraUvReg4GS", "WrvDumpCameraUvReg5GS", "WrvDumpCameraUvReg6GS"};
  for (size_t i = 0u; i < uv_entries.size(); ++i) {
    if (!compile_so_gs(uv_entries[i], &dump.camera_uv_so_gs[i])) {
      AbortDump(std::format("failed to compile {}", uv_entries[i]));
      return false;
    }
  }

  const auto compile_cs = [&](const char* entry, ID3D11ComputeShader** out) -> bool {
    ID3DBlob* code = nullptr;
    ID3DBlob* errors = nullptr;
    const HRESULT hr = renodx::utils::directx::pD3DCompile(
        WRV_DUMP_CS_SOURCE, std::strlen(WRV_DUMP_CS_SOURCE), "wrv_scene_dump_cs", nullptr, nullptr, entry,
        "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &errors);
    if (errors != nullptr) errors->Release();
    if (FAILED(hr) || code == nullptr) {
      if (code != nullptr) code->Release();
      return false;
    }
    const HRESULT create_hr = device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, out);
    code->Release();
    return SUCCEEDED(create_hr);
  };

  if (!compile_cs("WrvDumpTexCS", &dump.tex_resolve_cs)
      || !compile_cs("WrvDumpEnvCubeCS", &dump.env_cube_cs)) {
    AbortDump("failed to compile dump compute shaders");
    return false;
  }

  const D3D11_SAMPLER_DESC sampler_desc = {
      .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
      .AddressU = D3D11_TEXTURE_ADDRESS_WRAP,
      .AddressV = D3D11_TEXTURE_ADDRESS_WRAP,
      .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
      .MaxLOD = D3D11_FLOAT32_MAX,
  };
  if (FAILED(device->CreateSamplerState(&sampler_desc, &dump.linear_sampler))) {
    AbortDump("failed to create linear sampler");
    return false;
  }

  const UINT so_bytes = kMaxSoVertices * sizeof(WrvDumpVertex);
  const D3D11_BUFFER_DESC so_desc = {
      .ByteWidth = so_bytes,
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_STREAM_OUTPUT,
  };
  if (FAILED(device->CreateBuffer(&so_desc, nullptr, &dump.so_buffer))) {
    AbortDump("failed to create SO buffer");
    return false;
  }
  const D3D11_BUFFER_DESC staging_desc = {
      .ByteWidth = so_bytes,
      .Usage = D3D11_USAGE_STAGING,
      .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
  };
  if (FAILED(device->CreateBuffer(&staging_desc, nullptr, &dump.so_staging))) {
    AbortDump("failed to create SO staging buffer");
    return false;
  }
  const D3D11_QUERY_DESC query_desc = {
      .Query = D3D11_QUERY_SO_STATISTICS,
  };
  if (FAILED(device->CreateQuery(&query_desc, &dump.so_query))) {
    AbortDump("failed to create SO statistics query");
    return false;
  }
  return true;
}

inline uint32_t DxgiBytesPerPixel(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
      return 16u;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32_TYPELESS:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
      return 8u;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UINT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SNORM:
    case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
      return 4u;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R8G8_UNORM:
      return 2u;
    case DXGI_FORMAT_R8_TYPELESS:
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
      return 1u;
    default:
      return 0u;
  }
}

inline void DumpBuffer(ID3D11DeviceContext* context, ID3D11Device* device, ID3D11Buffer* buffer,
                       const std::filesystem::path& path) {
  if (context == nullptr || device == nullptr || buffer == nullptr) return;
  D3D11_BUFFER_DESC desc = {};
  buffer->GetDesc(&desc);
  if (desc.ByteWidth == 0u) return;
  const D3D11_BUFFER_DESC staging_desc = {
      .ByteWidth = desc.ByteWidth,
      .Usage = D3D11_USAGE_STAGING,
      .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
  };
  ID3D11Buffer* staging = nullptr;
  if (FAILED(device->CreateBuffer(&staging_desc, nullptr, &staging))) return;
  context->CopyResource(staging, buffer);
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (SUCCEEDED(context->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped))) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (out.is_open()) {
      out.write(static_cast<const char*>(mapped.pData), static_cast<std::streamsize>(desc.ByteWidth));
    }
    context->Unmap(staging, 0u);
  }
  staging->Release();
}

inline void DumpTexture2D(ID3D11DeviceContext* context, ID3D11Device* device, ID3D11Texture2D* texture,
                          const std::filesystem::path& path, uint32_t expected_slices = 0u) {
  if (context == nullptr || device == nullptr || texture == nullptr) return;
  D3D11_TEXTURE2D_DESC desc = {};
  texture->GetDesc(&desc);
  const uint32_t bpp = DxgiBytesPerPixel(desc.Format);
  if (desc.Width == 0u || desc.Height == 0u || desc.ArraySize == 0u || bpp == 0u) return;
  const uint32_t slices = (expected_slices > 0u) ? std::min(expected_slices, desc.ArraySize) : desc.ArraySize;
  const D3D11_TEXTURE2D_DESC staging_desc = {
      .Width = desc.Width,
      .Height = desc.Height,
      .MipLevels = 1u,
      .ArraySize = slices,
      .Format = desc.Format,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_STAGING,
      .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
  };
  ID3D11Texture2D* staging = nullptr;
  if (FAILED(device->CreateTexture2D(&staging_desc, nullptr, &staging))) return;
  for (uint32_t slice = 0u; slice < slices; ++slice) {
    const UINT src_sub = D3D11CalcSubresource(0u, slice, desc.MipLevels);
    context->CopySubresourceRegion(staging, slice, 0u, 0u, 0u, texture, src_sub, nullptr);
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (out.is_open()) {
    const TextureHeader header = {
        .width = desc.Width,
        .height = desc.Height,
        .slices = slices,
        .dxgi_format = static_cast<uint32_t>(desc.Format),
    };
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    const size_t row_bytes = static_cast<size_t>(desc.Width) * bpp;
    for (uint32_t slice = 0u; slice < slices; ++slice) {
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (SUCCEEDED(context->Map(staging, slice, D3D11_MAP_READ, 0u, &mapped))) {
        const auto* base = static_cast<const char*>(mapped.pData);
        for (uint32_t y = 0u; y < desc.Height; ++y) {
          out.write(base + static_cast<size_t>(y) * mapped.RowPitch, static_cast<std::streamsize>(row_bytes));
        }
        context->Unmap(staging, slice);
      }
    }
  }
  staging->Release();
}

inline void DumpSrvTexture2D(ID3D11DeviceContext* context, ID3D11Device* device, ID3D11ShaderResourceView* srv,
                             const std::filesystem::path& path) {
  if (context == nullptr || device == nullptr || srv == nullptr) return;
  ID3D11Resource* res = nullptr;
  srv->GetResource(&res);
  if (res == nullptr) return;
  D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  res->GetType(&dim);
  if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    DumpTexture2D(context, device, static_cast<ID3D11Texture2D*>(res), path, 1u);
  }
  res->Release();
}

inline void DumpEnvCube(ID3D11DeviceContext* context, ID3D11Device* device, ID3D11ShaderResourceView* env_srv,
                        const std::filesystem::path& path) {
  DumpState& dump = g_dump;
  if (context == nullptr || device == nullptr || env_srv == nullptr || dump.env_cube_cs == nullptr
      || dump.linear_sampler == nullptr) {
    return;
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
  env_srv->GetDesc(&srv_desc);
  if (srv_desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURECUBE
      && srv_desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURECUBEARRAY) {
    return;
  }
  ID3D11Resource* res = nullptr;
  env_srv->GetResource(&res);
  if (res == nullptr) return;
  D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  res->GetType(&dim);
  D3D11_TEXTURE2D_DESC desc = {};
  if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    static_cast<ID3D11Texture2D*>(res)->GetDesc(&desc);
  }
  res->Release();
  if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D || desc.Width == 0u || desc.Height == 0u) return;

  const uint32_t face_size = std::clamp(desc.Width, 1u, 512u);
  const D3D11_TEXTURE2D_DESC out_desc = {
      .Width = face_size,
      .Height = face_size,
      .MipLevels = 1u,
      .ArraySize = 6u,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
  };
  ID3D11Texture2D* out_tex = nullptr;
  if (FAILED(device->CreateTexture2D(&out_desc, nullptr, &out_tex))) return;
  const D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY,
      .Texture2DArray = {.MipSlice = 0u, .FirstArraySlice = 0u, .ArraySize = 6u},
  };
  ID3D11UnorderedAccessView* out_uav = nullptr;
  if (FAILED(device->CreateUnorderedAccessView(out_tex, &uav_desc, &out_uav))) {
    out_tex->Release();
    return;
  }

  ID3D11ComputeShader* saved_cs = nullptr;
  ID3D11ShaderResourceView* saved_srv = nullptr;
  ID3D11UnorderedAccessView* saved_uav = nullptr;
  ID3D11SamplerState* saved_sampler = nullptr;
  context->CSGetShader(&saved_cs, nullptr, nullptr);
  context->CSGetShaderResources(1u, 1u, &saved_srv);
  context->CSGetUnorderedAccessViews(1u, 1u, &saved_uav);
  context->CSGetSamplers(0u, 1u, &saved_sampler);

  context->CSSetShader(dump.env_cube_cs, nullptr, 0u);
  context->CSSetShaderResources(1u, 1u, &env_srv);
  context->CSSetUnorderedAccessViews(1u, 1u, &out_uav, nullptr);
  context->CSSetSamplers(0u, 1u, &dump.linear_sampler);
  const UINT groups = (face_size + 7u) / 8u;
  context->Dispatch(groups, groups, 6u);

  ID3D11ShaderResourceView* null_srv = nullptr;
  ID3D11UnorderedAccessView* null_uav = nullptr;
  context->CSSetUnorderedAccessViews(1u, 1u, &null_uav, nullptr);
  context->CSSetShaderResources(1u, 1u, &null_srv);

  DumpTexture2D(context, device, out_tex, path, 6u);

  context->CSSetShader(saved_cs, nullptr, 0u);
  context->CSSetShaderResources(1u, 1u, &saved_srv);
  context->CSSetUnorderedAccessViews(1u, 1u, &saved_uav, nullptr);
  context->CSSetSamplers(0u, 1u, &saved_sampler);
  if (saved_cs != nullptr) saved_cs->Release();
  if (saved_srv != nullptr) saved_srv->Release();
  if (saved_uav != nullptr) saved_uav->Release();
  if (saved_sampler != nullptr) saved_sampler->Release();
  out_uav->Release();
  out_tex->Release();
}

inline int32_t CaptureDiffuseTexture(ID3D11DeviceContext* context, ID3D11Device* device) {
  DumpState& dump = g_dump;
  if (dump.tex_resolve_cs == nullptr || dump.linear_sampler == nullptr) return -1;
  ID3D11ShaderResourceView* srv = nullptr;
  context->PSGetShaderResources(0u, 1u, &srv);
  if (srv == nullptr) return -1;
  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
  srv->GetDesc(&srv_desc);
  if (srv_desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) {
    srv->Release();
    return -1;
  }
  ID3D11Resource* res = nullptr;
  srv->GetResource(&res);
  if (res == nullptr) {
    srv->Release();
    return -1;
  }
  if (const auto found = dump.texture_map.find(res); found != dump.texture_map.end()) {
    res->Release();
    srv->Release();
    return found->second;
  }
  D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  res->GetType(&dim);
  D3D11_TEXTURE2D_DESC desc = {};
  if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    static_cast<ID3D11Texture2D*>(res)->GetDesc(&desc);
  }
  if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D || desc.Width == 0u || desc.Height == 0u) {
    dump.texture_map.emplace(res, -1);
    res->Release();
    srv->Release();
    return -1;
  }

  const uint32_t dst_w = std::clamp(desc.Width, 1u, kMaxTexDim);
  const uint32_t dst_h = std::clamp(desc.Height, 1u, kMaxTexDim);
  const D3D11_TEXTURE2D_DESC out_desc = {
      .Width = dst_w,
      .Height = dst_h,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
  };
  ID3D11Texture2D* out_tex = nullptr;
  if (FAILED(device->CreateTexture2D(&out_desc, nullptr, &out_tex))) {
    res->Release();
    srv->Release();
    return -1;
  }
  ID3D11UnorderedAccessView* out_uav = nullptr;
  if (FAILED(device->CreateUnorderedAccessView(out_tex, nullptr, &out_uav))) {
    out_tex->Release();
    res->Release();
    srv->Release();
    return -1;
  }

  ID3D11ComputeShader* saved_cs = nullptr;
  ID3D11ShaderResourceView* saved_srv = nullptr;
  ID3D11UnorderedAccessView* saved_uav = nullptr;
  ID3D11SamplerState* saved_sampler = nullptr;
  context->CSGetShader(&saved_cs, nullptr, nullptr);
  context->CSGetShaderResources(0u, 1u, &saved_srv);
  context->CSGetUnorderedAccessViews(0u, 1u, &saved_uav);
  context->CSGetSamplers(0u, 1u, &saved_sampler);

  context->CSSetShader(dump.tex_resolve_cs, nullptr, 0u);
  context->CSSetShaderResources(0u, 1u, &srv);
  context->CSSetUnorderedAccessViews(0u, 1u, &out_uav, nullptr);
  context->CSSetSamplers(0u, 1u, &dump.linear_sampler);
  context->Dispatch((dst_w + 7u) / 8u, (dst_h + 7u) / 8u, 1u);

  ID3D11ShaderResourceView* null_srv = nullptr;
  ID3D11UnorderedAccessView* null_uav = nullptr;
  context->CSSetUnorderedAccessViews(0u, 1u, &null_uav, nullptr);
  context->CSSetShaderResources(0u, 1u, &null_srv);

  const int32_t tex_id = static_cast<int32_t>(dump.next_texture_id);
  dump.next_texture_id += 1u;
  DumpTexture2D(context, device, out_tex, dump.textures_directory / std::format("tex_{}.bin", tex_id), 1u);

  context->CSSetShader(saved_cs, nullptr, 0u);
  context->CSSetShaderResources(0u, 1u, &saved_srv);
  context->CSSetUnorderedAccessViews(0u, 1u, &saved_uav, nullptr);
  context->CSSetSamplers(0u, 1u, &saved_sampler);
  if (saved_cs != nullptr) saved_cs->Release();
  if (saved_srv != nullptr) saved_srv->Release();
  if (saved_uav != nullptr) saved_uav->Release();
  if (saved_sampler != nullptr) saved_sampler->Release();
  out_uav->Release();
  out_tex->Release();

  dump.texture_map.emplace(res, tex_id);
  res->Release();
  srv->Release();
  return tex_id;
}

inline void OnFrameStart(ID3D11Device* device, WrvGameProfile profile, bool depth_inverted, uint32_t internal_w,
                         uint32_t internal_h, const float camera_pos[3]) {
  if (CurrentPhase() != Phase::Armed) return;
  DumpState& dump = g_dump;
  dump.directory = renodx::utils::path::GetOutputPath() / "falcomengine-plus" / "wrv_scene";
  dump.textures_directory = dump.directory / "textures";
  std::error_code error;
  std::filesystem::create_directories(dump.textures_directory, error);
  if (error) {
    AbortDump(std::format("could not create {}", dump.textures_directory.string()));
    return;
  }
  dump.vertices_file.open(dump.directory / "vertices.bin", std::ios::binary | std::ios::trunc);
  if (!dump.vertices_file.is_open()) {
    AbortDump("could not open vertices.bin");
    return;
  }
  dump.draws.clear();
  dump.texture_map.clear();
  dump.total_vertices = 0u;
  dump.next_texture_id = 0u;
  dump.lighting_dumped = false;
  dump.water_dumped = false;
  dump.game_profile = profile;
  dump.depth_inverted = depth_inverted;
  dump.internal_w = internal_w;
  dump.internal_h = internal_h;
  dump.water_w = 0u;
  dump.water_h = 0u;
  dump.probe_res = 0u;
  dump.probe_range = 0.f;
  dump.camera_pos = {camera_pos[0], camera_pos[1], camera_pos[2]};
  dump.probe_centre = {};

  if (!EnsureDumpResources(device)) return;
  PublishState(Phase::Capturing, 0u, 0u, 0u, dump.directory.string(), {});
}

inline void ObserveDraw(ID3D11DeviceContext* context, ID3D11Device* device, bool shadow, bool foliage,
                        const falcom_wrv::internal::VertexShaderInfo& vertex,
                        const falcom_wrv::internal::DrawCall& call, uint32_t ps_hash,
                        ID3D11Buffer* identity_shadow_cb, ID3D11Buffer* probe_cb, DrawCategory category) {
  if (CurrentPhase() != Phase::Capturing) return;
  DumpState& dump = g_dump;
  if (dump.so_buffer == nullptr || dump.so_staging == nullptr || dump.so_query == nullptr) return;

  ID3D11Buffer* scene_cb = nullptr;
  if (!shadow) {
    if (vertex.scene_cb_slot < 0) return;
    context->VSGetConstantBuffers(static_cast<UINT>(vertex.scene_cb_slot), 1u, &scene_cb);
    if (scene_cb == nullptr) return;
  }

  ID3D11GeometryShader* so_gs = dump.camera_so_gs;
  bool has_uv = false;
  if (shadow) {
    so_gs = dump.shadow_so_gs;
  } else if (vertex.texcoord0_reg >= 1 && vertex.texcoord0_reg <= 6
             && dump.camera_uv_so_gs[static_cast<size_t>(vertex.texcoord0_reg - 1)] != nullptr) {
    so_gs = dump.camera_uv_so_gs[static_cast<size_t>(vertex.texcoord0_reg - 1)];
    has_uv = true;
  }
  if (so_gs == nullptr) {
    if (scene_cb != nullptr) scene_cb->Release();
    return;
  }

  // Save pipeline state touched by the SO replay.
  ID3D11GeometryShader* saved_gs = nullptr;
  ID3D11PixelShader* saved_ps = nullptr;
  context->GSGetShader(&saved_gs, nullptr, nullptr);
  context->PSGetShader(&saved_ps, nullptr, nullptr);

  ID3D11Buffer* saved_gs_b2 = nullptr;
  ID3D11Buffer* saved_gs_b9 = nullptr;
  UINT saved_gs_b2_first = 0u, saved_gs_b2_count = 0u;
  UINT saved_gs_b9_first = 0u, saved_gs_b9_count = 0u;
  ID3D11Buffer* saved_shadow_cb = nullptr;
  UINT saved_shadow_first = 0u, saved_shadow_count = 0u;
  ID3D11DeviceContext1* context1 = nullptr;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->GSGetConstantBuffers1(2u, 1u, &saved_gs_b2, &saved_gs_b2_first, &saved_gs_b2_count);
    context1->GSGetConstantBuffers1(9u, 1u, &saved_gs_b9, &saved_gs_b9_first, &saved_gs_b9_count);
    if (shadow && vertex.shadow_cb_slot >= 0) {
      context1->VSGetConstantBuffers1(static_cast<UINT>(vertex.shadow_cb_slot), 1u, &saved_shadow_cb,
                                      &saved_shadow_first, &saved_shadow_count);
    }
  } else {
    context->GSGetConstantBuffers(2u, 1u, &saved_gs_b2);
    context->GSGetConstantBuffers(9u, 1u, &saved_gs_b9);
    if (shadow && vertex.shadow_cb_slot >= 0) {
      context->VSGetConstantBuffers(static_cast<UINT>(vertex.shadow_cb_slot), 1u, &saved_shadow_cb);
    }
  }

  std::array<ID3D11Buffer*, D3D11_SO_BUFFER_SLOT_COUNT> saved_so = {};
  context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, saved_so.data());

  context->GSSetShader(so_gs, nullptr, 0u);
  context->PSSetShader(nullptr, nullptr, 0u);
  if (!shadow) {
    context->GSSetConstantBuffers(2u, 1u, &scene_cb);
  }
  if (probe_cb != nullptr) {
    context->GSSetConstantBuffers(9u, 1u, &probe_cb);
  }
  if (shadow && vertex.shadow_cb_slot >= 0 && identity_shadow_cb != nullptr) {
    context->VSSetConstantBuffers(static_cast<UINT>(vertex.shadow_cb_slot), 1u, &identity_shadow_cb);
  }
  const UINT so_offset = 0u;
  context->SOSetTargets(1u, &dump.so_buffer, &so_offset);

  context->Begin(dump.so_query);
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
  context->End(dump.so_query);

  // Restore pipeline state immediately before polling/copying.
  const std::array<UINT, D3D11_SO_BUFFER_SLOT_COUNT> keep_offsets = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                                                                     0xFFFFFFFFu};
  context->SOSetTargets(D3D11_SO_BUFFER_SLOT_COUNT, saved_so.data(), keep_offsets.data());
  context->PSSetShader(saved_ps, nullptr, 0u);
  context->GSSetShader(saved_gs, nullptr, 0u);
  if (context1 != nullptr) {
    context1->GSSetConstantBuffers1(2u, 1u, &saved_gs_b2, &saved_gs_b2_first, &saved_gs_b2_count);
    context1->GSSetConstantBuffers1(9u, 1u, &saved_gs_b9, &saved_gs_b9_first, &saved_gs_b9_count);
    if (shadow && vertex.shadow_cb_slot >= 0) {
      context1->VSSetConstantBuffers1(static_cast<UINT>(vertex.shadow_cb_slot), 1u, &saved_shadow_cb,
                                      &saved_shadow_first, &saved_shadow_count);
    }
    context1->Release();
  } else {
    context->GSSetConstantBuffers(2u, 1u, &saved_gs_b2);
    context->GSSetConstantBuffers(9u, 1u, &saved_gs_b9);
    if (shadow && vertex.shadow_cb_slot >= 0) {
      context->VSSetConstantBuffers(static_cast<UINT>(vertex.shadow_cb_slot), 1u, &saved_shadow_cb);
    }
  }
  for (auto*& buf : saved_so) {
    if (buf != nullptr) buf->Release();
  }
  if (saved_gs_b2 != nullptr) saved_gs_b2->Release();
  if (saved_gs_b9 != nullptr) saved_gs_b9->Release();
  if (saved_shadow_cb != nullptr) saved_shadow_cb->Release();
  if (saved_ps != nullptr) saved_ps->Release();
  if (saved_gs != nullptr) saved_gs->Release();
  if (scene_cb != nullptr) scene_cb->Release();

  D3D11_QUERY_DATA_SO_STATISTICS stats = {};
  const auto start_time = std::chrono::steady_clock::now();
  HRESULT query_hr = S_FALSE;
  while ((query_hr = context->GetData(dump.so_query, &stats, sizeof(stats), 0u)) == S_FALSE) {
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_time).count();
    if (elapsed_ms >= static_cast<long long>(kSoQueryTimeoutMs)) break;
  }
  if (query_hr != S_OK || stats.NumPrimitivesWritten == 0u) return;

  const uint64_t verts_written = std::min<uint64_t>(stats.NumPrimitivesWritten * 3u, kMaxSoVertices);
  const UINT copy_bytes = static_cast<UINT>(verts_written * sizeof(WrvDumpVertex));
  const D3D11_BOX box = {.left = 0u, .top = 0u, .front = 0u, .right = copy_bytes, .bottom = 1u, .back = 1u};
  context->CopySubresourceRegion(dump.so_staging, 0u, 0u, 0u, 0u, dump.so_buffer, 0u, &box);
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (FAILED(context->Map(dump.so_staging, 0u, D3D11_MAP_READ, 0u, &mapped))) return;
  dump.vertices_file.write(static_cast<const char*>(mapped.pData), static_cast<std::streamsize>(copy_bytes));
  context->Unmap(dump.so_staging, 0u);

  const int32_t tex_id = (!shadow && has_uv) ? CaptureDiffuseTexture(context, device) : -1;
  dump.draws.push_back(DrawRecord{
      .id = static_cast<uint32_t>(dump.draws.size()),
      .vertex_offset = dump.total_vertices,
      .vertex_count = static_cast<uint32_t>(verts_written),
      .shadow = shadow ? 1u : 0u,
      .foliage = foliage ? 1u : 0u,
      .has_uv = has_uv ? 1u : 0u,
      .tex_id = tex_id,
      .vs_hash = vertex.hash,
      .ps_hash = ps_hash,
      .category = static_cast<uint32_t>(category),
  });
  dump.total_vertices += verts_written;
}

inline void OnLighting(ID3D11DeviceContext* context, ID3D11Buffer* scene_cb, ID3D11Buffer* probe_cb,
                       ID3D11Buffer* refl_cb, ID3D11Buffer* clipmap_cb, ID3D11Texture2D* sky_resolved,
                       ID3D11ShaderResourceView* env_cube_srv, ID3D11Texture2D* probe_front,
                       ID3D11Texture2D* probe_colour, ID3D11Texture2D* scene_color,
                       ID3D11ShaderResourceView* gbuffer_depth_srv, ID3D11ShaderResourceView* gbuffer_mrt0_srv,
                       ID3D11ShaderResourceView* gbuffer_mrt1_srv, ID3D11ShaderResourceView* gbuffer_mrt2_srv,
                       uint32_t probe_res, float probe_range, const std::array<float, 3>& probe_centre) {
  if (CurrentPhase() != Phase::Capturing || g_dump.lighting_dumped) return;
  ID3D11Device* device = nullptr;
  context->GetDevice(&device);
  if (device == nullptr) return;
  DumpState& dump = g_dump;
  dump.probe_res = probe_res;
  dump.probe_range = probe_range;
  dump.probe_centre = probe_centre;

  DumpBuffer(context, device, scene_cb, dump.directory / "cb_scene.bin");
  DumpBuffer(context, device, probe_cb, dump.directory / "cb_probe.bin");
  DumpBuffer(context, device, refl_cb, dump.directory / "cb_refl.bin");
  DumpBuffer(context, device, clipmap_cb, dump.directory / "cb_clipmap.bin");
  DumpTexture2D(context, device, sky_resolved, dump.directory / "sky_resolved.bin", 1u);
  DumpEnvCube(context, device, env_cube_srv, dump.directory / "env_cube.bin");
  DumpTexture2D(context, device, probe_front, dump.directory / "probe_front.bin", 6u);
  DumpTexture2D(context, device, probe_colour, dump.directory / "probe_colour.bin", 6u);
  DumpTexture2D(context, device, scene_color, dump.directory / "scene_color.bin", 1u);
  DumpSrvTexture2D(context, device, gbuffer_depth_srv, dump.directory / "gbuffer_depth.bin");
  DumpSrvTexture2D(context, device, gbuffer_mrt0_srv, dump.directory / "gbuffer_mrt0.bin");
  DumpSrvTexture2D(context, device, gbuffer_mrt1_srv, dump.directory / "gbuffer_mrt1.bin");
  DumpSrvTexture2D(context, device, gbuffer_mrt2_srv, dump.directory / "gbuffer_mrt2.bin");
  device->Release();
  dump.lighting_dumped = true;
}

inline void OnWater(ID3D11DeviceContext* context, ID3D11ShaderResourceView* water_depth_srv,
                    ID3D11ShaderResourceView* water_mrt0_srv, uint32_t water_w, uint32_t water_h) {
  if (CurrentPhase() != Phase::Capturing || g_dump.water_dumped) return;
  ID3D11Device* device = nullptr;
  context->GetDevice(&device);
  if (device == nullptr) return;
  DumpState& dump = g_dump;
  dump.water_w = water_w;
  dump.water_h = water_h;

  DumpSrvTexture2D(context, device, water_depth_srv, dump.directory / "water_depth.bin");
  DumpSrvTexture2D(context, device, water_mrt0_srv, dump.directory / "water_mrt0.bin");
  device->Release();
  dump.water_dumped = true;
}

inline void OnPresent() {
  const Phase phase = CurrentPhase();
  if (phase != Phase::Capturing) {
    if (!IsBusy(phase) && g_requested.load(std::memory_order_relaxed)) {
      g_requested.store(false, std::memory_order_relaxed);
      PublishState(Phase::Armed, 0u, 0u, 0u, {}, {});
    }
    return;
  }

  DumpState& dump = g_dump;
  if (dump.vertices_file.is_open()) {
    dump.vertices_file.flush();
    dump.vertices_file.close();
  }

  // Write draws.csv.
  {
    std::ofstream draws_file(dump.directory / "draws.csv", std::ios::trunc);
    if (draws_file.is_open()) {
      draws_file << "id,vertex_offset,vertex_count,shadow,foliage,has_uv,tex_id,vs_hash,ps_hash,category\n";
      for (const DrawRecord& record : dump.draws) {
        draws_file << std::format("{},{},{},{},{},{},{},{},{},{}\n", record.id, record.vertex_offset,
                                  record.vertex_count, record.shadow, record.foliage, record.has_uv, record.tex_id,
                                  record.vs_hash, record.ps_hash, record.category);
      }
    }
  }

  // Write manifest.txt.
  {
    std::string game_name = "unknown";
    switch (dump.game_profile) {
      case WrvGameProfile::Kai:
        game_name = "kai";
        break;
      case WrvGameProfile::Sora1st:
        game_name = "sora1st";
        break;
      case WrvGameProfile::Sora2nd:
        game_name = "sora2nd";
        break;
      default:
        break;
    }
    std::ofstream manifest_file(dump.directory / "manifest.txt", std::ios::trunc);
    if (manifest_file.is_open()) {
      manifest_file << std::format(
          "version=2\n"
          "game={}\n"
          "depth_inverted={}\n"
          "internal_w={}\n"
          "internal_h={}\n"
          "water_w={}\n"
          "water_h={}\n"
          "probe_res={}\n"
          "probe_range={}\n"
          "camera_pos={},{},{}\n"
          "probe_centre={},{},{}\n"
          "vertex_count={}\n"
          "draw_count={}\n"
          "texture_count={}\n",
          game_name, dump.depth_inverted ? 1 : 0, dump.internal_w, dump.internal_h, dump.water_w, dump.water_h,
          dump.probe_res, dump.probe_range, dump.camera_pos[0], dump.camera_pos[1], dump.camera_pos[2],
          dump.probe_centre[0], dump.probe_centre[1], dump.probe_centre[2], dump.total_vertices,
          static_cast<uint32_t>(dump.draws.size()), dump.next_texture_id);
    }
  }

  const uint32_t draw_count = static_cast<uint32_t>(dump.draws.size());
  const uint64_t vertex_count = dump.total_vertices;
  const uint32_t texture_count = dump.next_texture_id;
  const std::string output_dir = dump.directory.string();
  CloseSession();
  PublishState(Phase::Done, draw_count, vertex_count, texture_count, output_dir, {});
}

inline void OnDestroyDevice() {
  g_requested.store(false, std::memory_order_relaxed);
  const Phase phase = CurrentPhase();
  CloseSession();
  if (IsBusy(phase)) {
    PublishState(Phase::Failed, 0u, 0u, 0u, {}, "device lost during scene dump");
  }
}

}  // namespace scene_dump
}  // namespace falcom_wrv
