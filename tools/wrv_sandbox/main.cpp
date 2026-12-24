// Standalone headless D3D11 1:1 scene renderer + WRV shader replay harness.
//
// Loads a dumped Falcom/Sora 2nd scene directory produced by the Part A in-game
// dumper, re-rasterizes it into the 6-face WRV reflection probe using the exact
// repo HLSL shaders, renders a main camera view and a ground-truth planar mirror
// water reflection, replays wrv_water_trace.cs_5_0.hlsl, outputs clean
// equirectangular probe panoramas, and writes probe_audit.txt.

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

constexpr uint32_t kProbeFaces = 6u;
constexpr uint32_t kPanoWidth = 1024u;
constexpr uint32_t kPanoHeight = 512u;
constexpr uint32_t kWrvViewWaterSource = 23u;
constexpr float kPi = 3.14159265358979323846f;

// Exact Part A binary contract.
struct WrvDumpVertex {
  float pos[3];
  float normal[3];
  float uv[2];
};
static_assert(sizeof(WrvDumpVertex) == 32u);

struct DrawRecord {
  uint32_t id = 0u;
  uint32_t vertex_offset = 0u;
  uint32_t vertex_count = 0u;
  uint32_t shadow = 0u;
  uint32_t foliage = 0u;
  uint32_t has_uv = 0u;
  int32_t tex_id = -1;
  std::string vs_hash;
  std::string ps_hash;
};

struct BinTextureData {
  uint32_t w = 0u;
  uint32_t h = 0u;
  uint32_t slices = 1u;
  uint32_t dxgi_format = 0u;
  std::vector<uint8_t> pixels;
  bool valid() const { return w > 0u && h > 0u && slices > 0u && !pixels.empty(); }
};

struct ManifestData {
  uint32_t version = 0u;
  std::string game;
  uint32_t depth_inverted = 1u;
  uint32_t internal_w = 0u;
  uint32_t internal_h = 0u;
  uint32_t water_w = 0u;
  uint32_t water_h = 0u;
  uint32_t probe_res = 256u;
  float probe_range = 128.0f;
  std::array<float, 3> camera_pos = {0.0f, 0.0f, 0.0f};
  std::array<float, 3> probe_centre = {0.0f, 0.0f, 0.0f};
  uint64_t vertex_count = 0u;
  uint64_t draw_count = 0u;
  uint64_t texture_count = 0u;
};

struct CliOptions {
  fs::path scene_dir;
  fs::path out_dir;
  fs::path shaders_dir = fs::path("src/games/falcomengine-plus/customshaders/wrv");
  bool use_dumped_probe = false;
  bool use_env_cube = false;
  bool skip_shadow = false;
  bool skip_foliage = false;
  std::vector<std::string> skip_ps_hashes;
  bool has_audit_rect = false;
  int32_t audit_x0 = 0;
  int32_t audit_y0 = 0;
  int32_t audit_x1 = 0;
  int32_t audit_y1 = 0;
};

// Mirror of wrv_types.hpp constant buffers.
struct alignas(16) WrvClipmapCb {
  int32_t cascade_origin[8][4] = {};
  float cascade_voxel_size[8][4] = {};
  uint32_t grid_dim[4] = {};
  uint32_t frame_index = 0u;
  uint32_t lamp_count = 0u;
  uint32_t voxel_octants_mask = 0u;
  float cascade_blend_width = 4.0f;
  float camera_pos[4] = {};
  uint32_t internal_depth_w = 0u;
  uint32_t internal_depth_h = 0u;
  float sun_shadow[2] = {};
  float sun_dir[4] = {0.0f, 1.0f, 0.0f, 0.0f};
  float sun_color[4] = {1.0f, 1.0f, 1.0f, 0.0f};
  float relight_scale[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};
static_assert(sizeof(WrvClipmapCb) == 368u);

struct alignas(16) WrvPassCb {
  uint32_t state[4] = {};
  int32_t clear_min[4] = {};
  int32_t clear_extent[4] = {};
  uint32_t flags[4] = {};
  uint32_t trace_state[4] = {};
  float ao_params[4] = {};
  float micro_params[4] = {};
};
static_assert(sizeof(WrvPassCb) == 112u);

struct alignas(16) WrvProbeCb {
  float front_centre[4] = {};
  float back_centre[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  float params[4] = {};
  float trace[4] = {};
};
static_assert(sizeof(WrvProbeCb) == 64u);

struct alignas(16) WrvReflectionCb {
  uint32_t dims[4] = {};
  uint32_t flags[4] = {};
  float miss[4] = {};
  float denoise[4] = {};
  float roughness[4] = {};
  float trace[4] = {};
  float apply[4] = {};
  float fallback[4] = {};
  uint32_t ssr[4] = {};
  float ssr_fade[4] = {};
  float ssr_hit[4] = {};
  uint32_t ssr_flags[4] = {};
  float denoiser[4] = {};
  float variance[4] = {};
  float cache[4] = {};
  uint32_t world_cache[4] = {};
};
static_assert(sizeof(WrvReflectionCb) == 256u);

struct alignas(16) DrawConstantsCb {
  uint32_t draw_id = 0u;
  uint32_t has_uv = 0u;
  uint32_t is_shadow = 0u;
  uint32_t is_foliage = 0u;
};

struct alignas(16) RenderViewCb {
  float view_proj[16] = {};
  float view_proj_inv[16] = {};
  float camera_pos[4] = {};
  float sun_dir[4] = {};
  float sun_color[4] = {};
  float water_plane[4] = {};  // x = water_y, y = has_water, z = use_sky, w = use_env
  float fog_params[4] = {};   // x = near, y = fade_inv, z = intensity, w = exp
  float fog_color[4] = {};
  float light_probe[4][4] = {};
  float map_tint[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  float shadow_color[4] = {};
  float tex_flags[4] = {};  // x = has_uv, y = is_foliage, z = is_reflect, w = exposure
};

struct alignas(16) PanoCb {
  uint32_t width = kPanoWidth;
  uint32_t height = kPanoHeight;
  uint32_t probe_res = 256u;
  uint32_t mode = 0u;  // 0 = depth/normal, 1 = colour
  float probe_range = 128.0f;
  float exposure = 1.0f;
  float pad[2] = {};
};

struct alignas(16) AuditCb {
  uint32_t water_w = 0u;
  uint32_t water_h = 0u;
  int32_t x0 = 0;
  int32_t y0 = 0;
  int32_t x1 = 0;
  int32_t y1 = 0;
  uint32_t max_draw_id = 0u;
  uint32_t pad = 0u;
};

struct Mat4 {
  float m[4][4] = {};
};

constexpr const char kProbeInlineSource[] = R"hlsl(
cbuffer WrvProbe : register(b9) {
  float4 wrv_probe_front_centre;
  float4 wrv_probe_back_centre;
  float4 wrv_probe_params;
  float4 wrv_probe_trace;
};

cbuffer DrawConstants : register(b3) {
  uint g_draw_id;
  uint g_draw_has_uv;
  uint g_draw_is_shadow;
  uint g_draw_is_foliage;
};

struct VSIn {
  float3 pos : POSITION;
  float3 normal : NORMAL;
  float2 uv : TEXCOORD0;
};

struct VSOut {
  float4 pos : SV_Position;
  float3 normal : NORMAL;
  float2 uv : TEXCOORD0;
};

struct WrvProbeOutput {
  float4 position : SV_Position;
  nointerpolation uint face : TEXCOORD0;
  float3 world : TEXCOORD1;
  float3 normal : TEXCOORD2;
  float2 uv : TEXCOORD3;
  nointerpolation float has_uv : TEXCOORD4;
  uint rt_index : SV_RenderTargetArrayIndex;
};

static const float3 kWrvProbeFaceForward[6] = {
    float3(1.0, 0.0, 0.0), float3(-1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0),
    float3(0.0, -1.0, 0.0), float3(0.0, 0.0, 1.0), float3(0.0, 0.0, -1.0)};
static const float3 kWrvProbeFaceU[6] = {
    float3(0.0, 0.0, -1.0), float3(0.0, 0.0, 1.0), float3(1.0, 0.0, 0.0),
    float3(1.0, 0.0, 0.0), float3(1.0, 0.0, 0.0), float3(-1.0, 0.0, 0.0)};
static const float3 kWrvProbeFaceV[6] = {
    float3(0.0, -1.0, 0.0), float3(0.0, -1.0, 0.0), float3(0.0, 0.0, 1.0),
    float3(0.0, 0.0, -1.0), float3(0.0, -1.0, 0.0), float3(0.0, -1.0, 0.0)};

VSOut ProbeVS(VSIn input) {
  VSOut output;
  output.pos = float4(input.pos, 1.0);
  output.normal = input.normal;
  output.uv = input.uv;
  return output;
}

void EmitProbeFace(float3 world[3], float2 uv[3], bool has_uv, uint face, inout TriangleStream<WrvProbeOutput> stream) {
  if (face >= 6u) return;
  const float4 centre = wrv_probe_params.z >= 0.5 ? wrv_probe_back_centre : wrv_probe_front_centre;
  const float range = wrv_probe_params.x;
  const float3 box_min = min(min(world[0], world[1]), world[2]);
  const float3 box_max = max(max(world[0], world[1]), world[2]);
  const float3 to_box = max(box_min - centre.xyz, 0.0) + max(centre.xyz - box_max, 0.0);
  if (dot(to_box, to_box) > range * range) return;

  float3 normal = cross(world[1] - world[0], world[2] - world[0]);
  if (dot(normal, normal) < 1e-12) return;
  normal = normalize(normal);
  if (dot(normal, centre.xyz - (world[0] + world[1] + world[2]) * (1.0 / 3.0)) < 0.0) {
    normal = -normal;
  }

  const float near_plane = 0.05;
  const float far_plane = max(range, near_plane + 0.1);
  const float depth_scale = far_plane / (far_plane - near_plane);

  float4 clip[3];
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner) {
    const float3 offset = world[corner] - centre.xyz;
    const float depth = dot(offset, kWrvProbeFaceForward[face]);
    const float z = (depth - near_plane) * depth_scale + (has_uv ? 0.0 : 0.002 * max(depth, 0.0));
    clip[corner] = float4(dot(offset, kWrvProbeFaceU[face]), -dot(offset, kWrvProbeFaceV[face]), z, depth);
  }
  if (clip[0].w <= 0.0 && clip[1].w <= 0.0 && clip[2].w <= 0.0) return;
  if ((clip[0].x > clip[0].w && clip[1].x > clip[1].w && clip[2].x > clip[2].w)
      || (-clip[0].x > clip[0].w && -clip[1].x > clip[1].w && -clip[2].x > clip[2].w)
      || (clip[0].y > clip[0].w && clip[1].y > clip[1].w && clip[2].y > clip[2].w)
      || (-clip[0].y > clip[0].w && -clip[1].y > clip[1].w && -clip[2].y > clip[2].w)) {
    return;
  }

  WrvProbeOutput output;
  output.face = face;
  output.normal = normal;
  output.has_uv = has_uv ? 1.0 : 0.0;
  output.rt_index = face;
  [unroll]
  for (uint emit_corner = 0u; emit_corner < 3u; ++emit_corner) {
    output.position = clip[emit_corner];
    output.world = world[emit_corner];
    output.uv = uv[emit_corner];
    stream.Append(output);
  }
  stream.RestartStrip();
}

[instance(6)]
[maxvertexcount(3)]
void ProbeGS(triangle VSOut input[3], uint instance : SV_GSInstanceID, inout TriangleStream<WrvProbeOutput> stream) {
  float3 world[3] = {input[0].pos.xyz, input[1].pos.xyz, input[2].pos.xyz};
  float2 uv[3] = {input[0].uv, input[1].uv, input[2].uv};
  EmitProbeFace(world, uv, g_draw_has_uv != 0u, instance, stream);
}

RWTexture2DArray<uint> g_probe_draw_id : register(u0);

void ProbeDrawIdPS(WrvProbeOutput input) {
  const uint resolution = (uint)round(wrv_probe_params.y);
  const float range = wrv_probe_params.x;
  const int2 pixel = (int2)floor(input.position.xy);
  if (resolution == 0u || pixel.x < 0 || pixel.y < 0 || pixel.x >= (int)resolution || pixel.y >= (int)resolution) {
    discard;
  }
  if (input.face >= 6u) discard;
  const float4 centre = wrv_probe_params.z >= 0.5 ? wrv_probe_back_centre : wrv_probe_front_centre;
  const float distance = length(input.world - centre.xyz);
  if (!(distance <= range)) discard;
  if (input.has_uv < 0.5 && distance > 64.0) discard;
  g_probe_draw_id[uint3((uint2)pixel, input.face)] = g_draw_id;
}
)hlsl";

constexpr const char kSceneRenderSource[] = R"hlsl(
cbuffer RenderView : register(b0) {
  float4x4 g_view_proj;
  float4x4 g_view_proj_inv;
  float4 g_camera_pos;
  float4 g_sun_dir;
  float4 g_sun_color;
  float4 g_water_plane;
  float4 g_fog_params;
  float4 g_fog_color;
  float4 g_light_probe[4];
  float4 g_map_tint;
  float4 g_shadow_color;
  float4 g_tex_flags;
};

Texture2D<float4> g_albedo : register(t0);
Texture2D<float4> g_sky : register(t1);
TextureCube<float4> g_env_cube : register(t2);
SamplerState g_linear_sampler : register(s0);

struct VSIn {
  float3 pos : POSITION;
  float3 normal : NORMAL;
  float2 uv : TEXCOORD0;
};

struct VSOut {
  float4 pos : SV_Position;
  float3 world : TEXCOORD0;
  float3 normal : TEXCOORD1;
  float2 uv : TEXCOORD2;
};

float2 HemiOctEncode(float3 v) {
  float2 p = v.xz / max(abs(v.x) + abs(v.y) + abs(v.z), 1e-6);
  return float2(p.x + p.y, p.x - p.y);
}

VSOut SceneVS(VSIn input) {
  VSOut output;
  output.pos = mul(float4(input.pos, 1.0), g_view_proj);
  output.world = input.pos;
  output.normal = input.normal;
  output.uv = input.uv;
  return output;
}

float4 ScenePS(VSOut input) : SV_Target0 {
  if (g_tex_flags.z > 0.5) {
    clip(input.world.y - g_water_plane.x);
  }
  float3 albedo = float3(0.45, 0.45, 0.45);
  if (g_tex_flags.x > 0.5) {
    const float2 sample_uv = float2(input.uv.x, 1.0 - input.uv.y);
    const float4 tex = g_albedo.Sample(g_linear_sampler, sample_uv);
    if (tex.a < 0.5) discard;
    albedo = all(isfinite(tex.rgb)) ? pow(max(tex.rgb, 0.0), 2.2) : albedo;
  }
  float3 normal = input.normal;
  if (dot(normal, normal) < 1e-6) {
    normal = normalize(cross(ddx(input.world), ddy(input.world)));
  } else {
    normal = normalize(normal);
  }
  if (dot(normal, g_camera_pos.xyz - input.world) < 0.0) {
    normal = -normal;
  }

  const float3 sh_raw = g_light_probe[0].xyz + g_light_probe[1].xyz * normal.x
      + g_light_probe[2].xyz * normal.y + g_light_probe[3].xyz * normal.z;
  const bool sh_valid = all(isfinite(sh_raw))
      && dot(max(g_light_probe[0].xyz, 0.0), float3(1.0, 1.0, 1.0)) > 1e-4;
  const float3 hemi_fallback = lerp(float3(0.14, 0.13, 0.12), float3(0.36, 0.40, 0.48), normal.y * 0.5 + 0.5);
  const float3 ambient = sh_valid ? max(sh_raw, 0.0) + max(g_shadow_color.rgb, 0.0) * 0.25 : hemi_fallback;

  const float sun_len_sq = dot(g_sun_dir.xyz, g_sun_dir.xyz);
  const float ndl = sun_len_sq > 1e-6 ? saturate(dot(normal, g_sun_dir.xyz * rsqrt(sun_len_sq))) : 0.0;
  const float3 direct_sun = max(g_sun_color.rgb, 0.0) * ndl * (sh_valid ? 0.35 : 1.0);
  const float3 map_tint = any(g_map_tint.rgb > 0.0) ? clamp(g_map_tint.rgb, 0.0, 2.0) : float3(1.0, 1.0, 1.0);
  float3 lit = max(albedo * (direct_sun + ambient) * map_tint, 0.0);

  const float distance = length(input.world - g_camera_pos.xyz);
  if (g_fog_params.y > 0.0 && g_fog_params.z > 0.0) {
    const float fog_dist = saturate((distance - g_fog_params.x) * g_fog_params.y);
    const float fog_exp = g_fog_params.w > 0.0 ? g_fog_params.w : 1.0;
    const float fog_factor = saturate((1.0 - pow(max(1.0 - fog_dist, 1e-6), fog_exp)) * g_fog_params.z);
    lit = lerp(lit, max(g_fog_color.rgb, 0.0), fog_factor);
  }
  return float4(lit, 1.0);
}

struct SkyOut {
  float4 pos : SV_Position;
  float2 uv : TEXCOORD0;
};

SkyOut SkyVS(uint vid : SV_VertexID) {
  SkyOut output;
  const float2 uv = float2((vid << 1) & 2, vid & 2);
  output.uv = uv;
  output.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
  return output;
}

float4 SkyPS(SkyOut input) : SV_Target0 {
  const float2 ndc = float2(input.uv.x * 2.0 - 1.0, 1.0 - input.uv.y * 2.0);
  const float4 far_h = mul(float4(ndc, 0.5, 1.0), g_view_proj_inv);
  const float3 far_w = far_h.xyz / max(abs(far_h.w), 1e-6);
  float3 dir = normalize(far_w - g_camera_pos.xyz);
  if (g_water_plane.z > 0.5) {
    float3 sky_dir = normalize(float3(dir.x, max(dir.y, 0.0), dir.z));
    const float4 sky = g_sky.SampleLevel(g_linear_sampler, saturate(HemiOctEncode(sky_dir) * 0.5 + 0.5), 0.0);
    if (all(isfinite(sky.rgb)) && sky.a > 0.01) {
      return float4(max(sky.rgb, 0.0), 1.0);
    }
  }
  if (g_water_plane.w > 0.5) {
    const float3 env = g_env_cube.SampleLevel(g_linear_sampler, float3(-1.0, 1.0, 1.0) * dir, 0.0).rgb;
    if (all(isfinite(env)) && dot(env, float3(1.0, 1.0, 1.0)) > 1e-4) {
      return float4(max(env, 0.0), 1.0);
    }
  }
  const float t = saturate(dir.y * 0.5 + 0.5);
  return float4(lerp(float3(0.08, 0.10, 0.14), float3(0.22, 0.42, 0.78), t), 1.0);
}
)hlsl";

constexpr const char kPanoramaSource[] = R"hlsl(
cbuffer PanoCb : register(b0) {
  uint g_width;
  uint g_height;
  uint g_probe_res;
  uint g_mode;
  float g_probe_range;
  float g_exposure;
  float2 g_pad;
};

Texture2DArray<uint> g_probe_front : register(t0);
Texture2DArray<float4> g_probe_colour : register(t1);
RWTexture2D<float4> g_out : register(u0);

static const float3 kFaceForward[6] = {
    float3(1.0, 0.0, 0.0), float3(-1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0),
    float3(0.0, -1.0, 0.0), float3(0.0, 0.0, 1.0), float3(0.0, 0.0, -1.0)};
static const float3 kFaceU[6] = {
    float3(0.0, 0.0, -1.0), float3(0.0, 0.0, 1.0), float3(1.0, 0.0, 0.0),
    float3(1.0, 0.0, 0.0), float3(1.0, 0.0, 0.0), float3(-1.0, 0.0, 0.0)};
static const float3 kFaceV[6] = {
    float3(0.0, -1.0, 0.0), float3(0.0, -1.0, 0.0), float3(0.0, 0.0, 1.0),
    float3(0.0, 0.0, -1.0), float3(0.0, -1.0, 0.0), float3(0.0, -1.0, 0.0)};

float3 DecodeNormal(uint packed) {
  const float2 oct = float2((packed >> 6u) & 63u, packed & 63u) * (2.0 / 63.0) - 1.0;
  float3 d = float3(oct, 1.0 - abs(oct.x) - abs(oct.y));
  if (d.z < 0.0) {
    d.xy = (1.0 - abs(d.yx)) * float2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
  }
  return normalize(d);
}

void TexelFromDir(float3 dir, uint res, out uint face, out uint2 texel) {
  const float3 m = abs(dir);
  if (m.x >= m.y && m.x >= m.z) face = dir.x >= 0.0 ? 0u : 1u;
  else if (m.y >= m.z) face = dir.y >= 0.0 ? 2u : 3u;
  else face = dir.z >= 0.0 ? 4u : 5u;
  const float inv = 1.0 / max(dot(dir, kFaceForward[face]), 1e-6);
  const float2 plane = float2(dot(dir, kFaceU[face]), dot(dir, kFaceV[face])) * inv;
  texel = (uint2)clamp((int2)floor((plane * 0.5 + 0.5) * (float)res), int2(0, 0), int2((int)res - 1, (int)res - 1));
}

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
  if (tid.x >= g_width || tid.y >= g_height || g_probe_res == 0u) return;
  const float u = (tid.x + 0.5) / (float)g_width;
  const float v = (tid.y + 0.5) / (float)g_height;
  const float phi = (u - 0.5) * 6.28318530718;
  const float theta = v * 3.14159265359;
  const float sin_t = sin(theta);
  const float3 dir = float3(sin_t * sin(phi), cos(theta), sin_t * cos(phi));

  uint face = 0u;
  uint2 texel = uint2(0u, 0u);
  TexelFromDir(dir, g_probe_res, face, texel);

  if (g_mode == 0u) {
    const uint word = g_probe_front.Load(int4((int2)texel, (int)face, 0));
    if (word == 0xFFFFFFFFu) {
      g_out[tid.xy] = float4(0.02, 0.03, 0.08, 1.0);
      return;
    }
    const float dist = (float)((word & 0x7FFFFFFFu) >> 12u) * (g_probe_range / 524287.0);
    const float d_norm = saturate(dist / max(g_probe_range, 1.0));
    const float3 n = DecodeNormal(word);
    const float shade = 0.35 + 0.65 * saturate(dot(n, -dir));
    const float3 heat = lerp(float3(0.95, 0.25, 0.15), float3(0.15, 0.85, 0.95), pow(d_norm, 0.45));
    g_out[tid.xy] = float4(heat * shade, 1.0);
  } else {
    const float4 c = g_probe_colour.Load(int4((int2)texel, (int)face, 0));
    if (c.a <= 1e-4) {
      g_out[tid.xy] = float4(0.02, 0.02, 0.03, 1.0);
      return;
    }
    g_out[tid.xy] = float4(max(c.rgb / c.a, 0.0) * g_exposure, 1.0);
  }
}
)hlsl";

constexpr const char kAuditSourcePrefix[] = R"hlsl(
#include "wrv_common.hlsli"
#include "wrv_reflection_probe.hlsli"
#include "../../include/mrt_normal.hlsli"

cbuffer cb_scene : register(b0) {
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

cbuffer AuditCb : register(b1) {
  uint g_water_w;
  uint g_water_h;
  int g_x0;
  int g_y0;
  int g_x1;
  int g_y1;
  uint g_max_draw_id;
  uint g_pad;
};

Texture2D<float4> g_water_depth : register(t0);
Texture2D<uint4> g_water_mrt0 : register(t1);
Texture2DArray<uint> g_probe_front : register(t2);
Texture2DArray<uint> g_probe_draw_id : register(t3);
RWByteAddressBuffer g_hit_counts : register(u0);

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID) {
  if (p.x >= g_water_w || p.y >= g_water_h) return;
  if ((int)p.x < g_x0 || (int)p.x >= g_x1 || (int)p.y < g_y0 || (int)p.y >= g_y1) return;
  const uint4 mrt0 = g_water_mrt0.Load(int3(p, 0));
  if ((mrt0.w & 2u) == 0u) return;
  const float depth = g_water_depth.Load(int3(p, 0)).x;
  if ((wrv_pass_flags.y != 0u) ? (depth <= 0.0) : (depth >= 1.0)) return;
  const float2 uv = (float2(p) + 0.5) / float2(g_water_w, g_water_h);
  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 position = world_h.xyz / max(world_h.w, 1e-6);
  const float3 normal = DecodeFalcomMrtNormalAsGame(mrt0.xy);
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float3 refl_dir = reflect(normalize(position - camera), normal);
  float3 hit = 0.0;
  float march_dist = 0.0;
  const uint code = WrvTraceProbe(position, normal, refl_dir, g_probe_front, hit, march_dist);
  if (code != 3u && code != 2u) return;
  uint face = 0u;
  uint2 texel = uint2(0u, 0u);
  WrvProbeTexelFromDirection(hit - wrv_probe_front_centre.xyz, (uint)round(wrv_probe_params.y), face, texel);
  const uint draw_id = g_probe_draw_id.Load(int4((int2)texel, (int)face, 0));
  if (draw_id < g_max_draw_id) {
    uint old_val = 0u;
    g_hit_counts.InterlockedAdd(draw_id * 4u, 1u, old_val);
  }
}
)hlsl";

std::string Trim(std::string_view s) {
  size_t start = 0u;
  while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
    ++start;
  }
  size_t end = s.size();
  while (end > start && (s[end - 1u] == ' ' || s[end - 1u] == '\t' || s[end - 1u] == '\r' || s[end - 1u] == '\n')) {
    --end;
  }
  return std::string(s.substr(start, end - start));
}

std::array<float, 3> ParseVec3(const std::string& text) {
  std::string cleaned = text;
  for (char& ch : cleaned) {
    if (ch == ',' || ch == '(' || ch == ')' || ch == '[' || ch == ']') {
      ch = ' ';
    }
  }
  std::istringstream iss(cleaned);
  std::array<float, 3> out = {0.0f, 0.0f, 0.0f};
  iss >> out[0] >> out[1] >> out[2];
  return out;
}

bool ReadFileBytes(const fs::path& path, std::vector<uint8_t>* out) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) return false;
  const std::streamsize size = file.tellg();
  if (size < 0) return false;
  file.seekg(0, std::ios::beg);
  out->resize(static_cast<size_t>(size));
  if (size > 0 && !file.read(reinterpret_cast<char*>(out->data()), size)) return false;
  return true;
}

bool LoadManifest(const fs::path& path, ManifestData* out) {
  std::ifstream file(path);
  if (!file) return false;
  std::string line;
  while (std::getline(file, line)) {
    const std::string trimmed = Trim(line);
    if (trimmed.empty() || trimmed[0] == '#') continue;
    const size_t eq = trimmed.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = Trim(trimmed.substr(0u, eq));
    const std::string val = Trim(trimmed.substr(eq + 1u));
    if (key == "version") {
      out->version = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "game") {
      out->game = val;
    } else if (key == "depth_inverted") {
      out->depth_inverted = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "internal_w") {
      out->internal_w = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "internal_h") {
      out->internal_h = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "water_w") {
      out->water_w = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "water_h") {
      out->water_h = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "probe_res") {
      out->probe_res = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "probe_range") {
      out->probe_range = std::stof(val);
    } else if (key == "camera_pos") {
      out->camera_pos = ParseVec3(val);
    } else if (key == "probe_centre") {
      out->probe_centre = ParseVec3(val);
    } else if (key == "vertex_count") {
      out->vertex_count = std::stoull(val);
    } else if (key == "draw_count") {
      out->draw_count = std::stoull(val);
    } else if (key == "texture_count") {
      out->texture_count = std::stoull(val);
    }
  }
  return true;
}

bool LoadDrawsCsv(const fs::path& path, std::vector<DrawRecord>* out) {
  std::ifstream file(path);
  if (!file) return false;
  std::string line;
  bool first = true;
  while (std::getline(file, line)) {
    const std::string trimmed = Trim(line);
    if (trimmed.empty()) continue;
    if (first && trimmed.find("vertex_offset") != std::string::npos) {
      first = false;
      continue;
    }
    first = false;
    std::vector<std::string> cols;
    std::stringstream ss(trimmed);
    std::string col;
    while (std::getline(ss, col, ',')) {
      cols.push_back(Trim(col));
    }
    if (cols.size() < 9u) continue;
    DrawRecord rec = {
        .id = static_cast<uint32_t>(std::stoul(cols[0])),
        .vertex_offset = static_cast<uint32_t>(std::stoul(cols[1])),
        .vertex_count = static_cast<uint32_t>(std::stoul(cols[2])),
        .shadow = static_cast<uint32_t>(std::stoul(cols[3])),
        .foliage = static_cast<uint32_t>(std::stoul(cols[4])),
        .has_uv = static_cast<uint32_t>(std::stoul(cols[5])),
        .tex_id = std::stoi(cols[6]),
        .vs_hash = cols[7],
        .ps_hash = cols[8],
    };
    out->push_back(std::move(rec));
  }
  return true;
}

std::string NormalizeHexHash(std::string_view s) {
  std::string out = Trim(s);
  if (out.size() >= 2u && out[0] == '0' && (out[1] == 'x' || out[1] == 'X')) {
    out.erase(0u, 2u);
  }
  for (char& ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

bool ShouldSkipPs(const CliOptions& opts, const std::string& ps_hash) {
  if (opts.skip_ps_hashes.empty()) return false;
  const std::string norm = NormalizeHexHash(ps_hash);
  for (const auto& skip : opts.skip_ps_hashes) {
    if (norm == skip) return true;
  }
  return false;
}

DXGI_FORMAT DxgiSrvFormat(DXGI_FORMAT fmt) {
  switch (fmt) {
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
      return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
      return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_D16_UNORM:
      return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
      return DXGI_FORMAT_R8G8B8A8_UNORM;
    default:
      return fmt;
  }
}

uint32_t DxgiBytesPerPixel(DXGI_FORMAT fmt) {
  switch (fmt) {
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
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT:
      return 8u;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UINT:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_UINT:
      return 4u;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R8G8_UINT:
      return 2u;
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
      return 1u;
    default:
      return 4u;
  }
}

bool LoadBinTexture(const fs::path& path, BinTextureData* out) {
  std::vector<uint8_t> raw;
  if (!ReadFileBytes(path, &raw) || raw.size() < 16u) return false;
  uint32_t header[4] = {};
  std::memcpy(header, raw.data(), 16u);
  out->w = header[0];
  out->h = header[1];
  out->slices = std::max(1u, header[2]);
  out->dxgi_format = header[3];
  out->pixels.assign(raw.begin() + 16, raw.end());
  return out->valid();
}

float HalfToFloat(uint16_t h) {
  const uint32_t sign = (static_cast<uint32_t>(h & 0x8000u)) << 16u;
  const uint32_t exp = (h >> 10u) & 0x1Fu;
  const uint32_t mant = h & 0x03FFu;
  uint32_t f_bits = 0u;
  if (exp == 0u) {
    if (mant == 0u) {
      f_bits = sign;
    } else {
      uint32_t e = 127u - 15u + 1u;
      uint32_t m = mant;
      while ((m & 0x0400u) == 0u) {
        m <<= 1u;
        --e;
      }
      m &= 0x03FFu;
      f_bits = sign | (e << 23u) | (m << 13u);
    }
  } else if (exp == 31u) {
    f_bits = sign | 0x7F800000u | (mant << 13u);
  } else {
    f_bits = sign | ((exp + 127u - 15u) << 23u) | (mant << 13u);
  }
  float result = 0.0f;
  std::memcpy(&result, &f_bits, sizeof(result));
  return result;
}

uint8_t LinearToSrgb8(float v) {
  if (!std::isfinite(v) || v <= 0.0f) return 0u;
  const float mapped = v / (1.0f + v);
  const float srgb = (mapped <= 0.0031308f) ? (mapped * 12.92f) : (1.055f * std::pow(mapped, 1.0f / 2.4f) - 0.055f);
  return static_cast<uint8_t>(std::clamp(std::lround(srgb * 255.0f), 0L, 255L));
}

bool SavePngRgba8(const fs::path& path, uint32_t width, uint32_t height, const std::vector<uint8_t>& bgra_pixels) {
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
    return false;
  }
  ComPtr<IWICStream> stream;
  if (FAILED(factory->CreateStream(&stream))) return false;
  if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
  ComPtr<IWICBitmapEncoder> encoder;
  if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) return false;
  if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
  ComPtr<IWICBitmapFrameEncode> frame;
  if (FAILED(encoder->CreateNewFrame(&frame, nullptr))) return false;
  if (FAILED(frame->Initialize(nullptr))) return false;
  if (FAILED(frame->SetSize(width, height))) return false;
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(frame->SetPixelFormat(&format))) return false;
  if (FAILED(frame->WritePixels(height, width * 4u, static_cast<UINT>(bgra_pixels.size()),
                                const_cast<BYTE*>(bgra_pixels.data())))) {
    return false;
  }
  if (FAILED(frame->Commit())) return false;
  return SUCCEEDED(encoder->Commit());
}

bool ReadTextureBgra8(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, bool tonemap_srgb,
                      std::vector<uint8_t>* out_bgra, uint32_t* out_w, uint32_t* out_h,
                      std::vector<float>* out_alpha = nullptr) {
  D3D11_TEXTURE2D_DESC desc = {};
  tex->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0u;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0u;
  desc.MipLevels = 1u;
  desc.ArraySize = 1u;

  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;
  ctx->CopySubresourceRegion(staging.Get(), 0u, 0u, 0u, 0u, tex, 0u, nullptr);

  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (FAILED(ctx->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) return false;

  const size_t pixel_count = static_cast<size_t>(desc.Width) * desc.Height;
  out_bgra->assign(pixel_count * 4u, 0u);
  if (out_alpha != nullptr) {
    out_alpha->assign(pixel_count, 1.0f);
  }
  const bool is_fp16 = (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);
  const bool is_fp32 = (desc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT);
  for (uint32_t y = 0u; y < desc.Height; ++y) {
    const uint8_t* src_row = static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch;
    uint8_t* dst_row = out_bgra->data() + static_cast<size_t>(y) * desc.Width * 4u;
    for (uint32_t x = 0u; x < desc.Width; ++x) {
      float r = 0.0f;
      float g = 0.0f;
      float b = 0.0f;
      float a = 1.0f;
      if (is_fp16) {
        const uint16_t* px = reinterpret_cast<const uint16_t*>(src_row) + x * 4u;
        r = HalfToFloat(px[0]);
        g = HalfToFloat(px[1]);
        b = HalfToFloat(px[2]);
        a = HalfToFloat(px[3]);
      } else if (is_fp32) {
        const float* px = reinterpret_cast<const float*>(src_row) + x * 4u;
        r = px[0];
        g = px[1];
        b = px[2];
        a = px[3];
      } else {
        const uint8_t* px = src_row + x * 4u;
        dst_row[x * 4u + 0u] = px[2];
        dst_row[x * 4u + 1u] = px[1];
        dst_row[x * 4u + 2u] = px[0];
        dst_row[x * 4u + 3u] = 255u;
        if (out_alpha != nullptr) (*out_alpha)[static_cast<size_t>(y) * desc.Width + x] = px[3] / 255.0f;
        continue;
      }
      if (out_alpha != nullptr) (*out_alpha)[static_cast<size_t>(y) * desc.Width + x] = a;
      if (tonemap_srgb) {
        dst_row[x * 4u + 0u] = LinearToSrgb8(b);
        dst_row[x * 4u + 1u] = LinearToSrgb8(g);
        dst_row[x * 4u + 2u] = LinearToSrgb8(r);
      } else {
        dst_row[x * 4u + 0u] = static_cast<uint8_t>(std::clamp(std::lround(b * 255.0f), 0L, 255L));
        dst_row[x * 4u + 1u] = static_cast<uint8_t>(std::clamp(std::lround(g * 255.0f), 0L, 255L));
        dst_row[x * 4u + 2u] = static_cast<uint8_t>(std::clamp(std::lround(r * 255.0f), 0L, 255L));
      }
      dst_row[x * 4u + 3u] = 255u;
    }
  }
  ctx->Unmap(staging.Get(), 0u);
  if (out_w != nullptr) *out_w = desc.Width;
  if (out_h != nullptr) *out_h = desc.Height;
  return true;
}

bool SaveTexturePng(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, const fs::path& path,
                    bool tonemap_srgb) {
  std::vector<uint8_t> bgra;
  uint32_t w = 0u;
  uint32_t h = 0u;
  if (!ReadTextureBgra8(device, ctx, tex, tonemap_srgb, &bgra, &w, &h)) return false;
  return SavePngRgba8(path, w, h, bgra);
}

ComPtr<ID3DBlob> CompileHlslFile(const fs::path& path, const char* entry, const char* profile) {
  ComPtr<ID3DBlob> blob;
  ComPtr<ID3DBlob> errors;
  const HRESULT hr = D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, profile,
                                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &blob, &errors);
  if (FAILED(hr)) {
    std::cerr << "Failed to compile " << path.string() << " (" << entry << ", " << profile << "): 0x" << std::hex
              << hr << std::dec << "\n";
    if (errors) {
      std::cerr << static_cast<const char*>(errors->GetBufferPointer()) << "\n";
    }
    return nullptr;
  }
  return blob;
}

ComPtr<ID3DBlob> CompileHlslString(std::string_view src, const char* debug_name, const char* entry,
                                   const char* profile) {
  ComPtr<ID3DBlob> blob;
  ComPtr<ID3DBlob> errors;
  const HRESULT hr = D3DCompile(src.data(), src.size(), debug_name, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry,
                                profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &blob, &errors);
  if (FAILED(hr)) {
    std::cerr << "Failed to compile inline " << debug_name << " (" << entry << ", " << profile << "): 0x" << std::hex
              << hr << std::dec << "\n";
    if (errors) {
      std::cerr << static_cast<const char*>(errors->GetBufferPointer()) << "\n";
    }
    return nullptr;
  }
  return blob;
}

ComPtr<ID3D11Buffer> CreateConstantBuffer(ID3D11Device* device, const void* data, size_t byte_size) {
  const UINT aligned = static_cast<UINT>((byte_size + 15u) & ~15u);
  std::vector<uint8_t> padded(aligned, 0u);
  if (data != nullptr && byte_size > 0u) {
    std::memcpy(padded.data(), data, byte_size);
  }
  D3D11_BUFFER_DESC desc = {
      .ByteWidth = aligned,
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
  };
  D3D11_SUBRESOURCE_DATA init = {.pSysMem = padded.data()};
  ComPtr<ID3D11Buffer> buffer;
  if (FAILED(device->CreateBuffer(&desc, &init, &buffer))) return nullptr;
  return buffer;
}

ComPtr<ID3D11Texture2D> CreateTextureFromBin(ID3D11Device* device, const BinTextureData& bin, UINT bind_flags,
                                             bool is_cube, ID3D11ShaderResourceView** out_srv,
                                             const char* debug_name = nullptr) {
  if (!bin.valid()) return nullptr;
  const DXGI_FORMAT fmt = (bin.dxgi_format != 0u) ? static_cast<DXGI_FORMAT>(bin.dxgi_format) : DXGI_FORMAT_R8G8B8A8_UNORM;
  const uint32_t bpp = DxgiBytesPerPixel(fmt);
  const UINT row_pitch = bin.w * bpp;
  const UINT slice_pitch = row_pitch * bin.h;
  if (bin.pixels.size() < static_cast<size_t>(slice_pitch) * bin.slices) {
    std::cerr << "CreateTextureFromBin(" << (debug_name ? debug_name : "?") << "): buffer too small ("
              << bin.pixels.size() << " < " << static_cast<size_t>(slice_pitch) * bin.slices << ") fmt="
              << static_cast<uint32_t>(fmt) << "\n";
    return nullptr;
  }

  D3D11_TEXTURE2D_DESC desc = {
      .Width = bin.w,
      .Height = bin.h,
      .MipLevels = 1u,
      .ArraySize = bin.slices,
      .Format = fmt,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = bind_flags,
      .MiscFlags = (is_cube && bin.slices == 6u) ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0u,
  };
  std::vector<D3D11_SUBRESOURCE_DATA> init(bin.slices);
  for (uint32_t s = 0u; s < bin.slices; ++s) {
    init[s] = {
        .pSysMem = bin.pixels.data() + static_cast<size_t>(s) * slice_pitch,
        .SysMemPitch = row_pitch,
        .SysMemSlicePitch = slice_pitch,
    };
  }
  ComPtr<ID3D11Texture2D> tex;
  const HRESULT tex_hr = device->CreateTexture2D(&desc, init.data(), &tex);
  if (FAILED(tex_hr)) {
    std::cerr << "CreateTexture2D failed for " << (debug_name ? debug_name : "?") << " (" << bin.w << "x" << bin.h
              << "x" << bin.slices << ", fmt=" << static_cast<uint32_t>(fmt) << "): 0x" << std::hex << tex_hr
              << std::dec << "\n";
    return nullptr;
  }
  if (out_srv != nullptr) {
    const DXGI_FORMAT srv_fmt = DxgiSrvFormat(fmt);
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {.Format = srv_fmt};
    if (is_cube && bin.slices == 6u) {
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
      srv_desc.TextureCube = {.MostDetailedMip = 0u, .MipLevels = 1u};
    } else if (bin.slices > 1u) {
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
      srv_desc.Texture2DArray = {.MostDetailedMip = 0u, .MipLevels = 1u, .FirstArraySlice = 0u, .ArraySize = bin.slices};
    } else {
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      srv_desc.Texture2D = {.MostDetailedMip = 0u, .MipLevels = 1u};
    }
    const HRESULT srv_hr = device->CreateShaderResourceView(tex.Get(), &srv_desc, out_srv);
    if (FAILED(srv_hr)) {
      std::cerr << "CreateShaderResourceView failed for " << (debug_name ? debug_name : "?")
                << " (tex_fmt=" << static_cast<uint32_t>(fmt) << ", srv_fmt=" << static_cast<uint32_t>(srv_fmt)
                << "): 0x" << std::hex << srv_hr << std::dec << "\n";
    }
  }
  return tex;
}

// Convert 4x4 column-major HLSL constant buffer rows into a row-major C++ Mat4.
Mat4 ReadCbMatrixColumnMajor(const std::vector<uint8_t>& cb, size_t reg_offset) {
  Mat4 out;
  const size_t byte_offset = reg_offset * 16u;
  if (cb.size() < byte_offset + 64u) return out;
  float cols[16] = {};
  std::memcpy(cols, cb.data() + byte_offset, 64u);
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      out.m[r][c] = cols[c * 4 + r];
    }
  }
  return out;
}

void WriteHlslColumnMajor(const Mat4& mat, float out[16]) {
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      out[c * 4 + r] = mat.m[r][c];
    }
  }
}

Mat4 MultiplyMat4(const Mat4& a, const Mat4& b) {
  Mat4 out;
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      out.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] + a.m[r][2] * b.m[2][c] + a.m[r][3] * b.m[3][c];
    }
  }
  return out;
}

std::array<float, 4> TransformRowVec4(const std::array<float, 4>& v, const Mat4& mat) {
  return {
      v[0] * mat.m[0][0] + v[1] * mat.m[1][0] + v[2] * mat.m[2][0] + v[3] * mat.m[3][0],
      v[0] * mat.m[0][1] + v[1] * mat.m[1][1] + v[2] * mat.m[2][1] + v[3] * mat.m[3][1],
      v[0] * mat.m[0][2] + v[1] * mat.m[1][2] + v[2] * mat.m[2][2] + v[3] * mat.m[3][2],
      v[0] * mat.m[0][3] + v[1] * mat.m[1][3] + v[2] * mat.m[2][3] + v[3] * mat.m[3][3],
  };
}

void ReadCbFloat4(const std::vector<uint8_t>& cb, size_t reg_offset, float out[4]) {
  const size_t byte_offset = reg_offset * 16u;
  if (cb.size() < byte_offset + 16u) return;
  std::memcpy(out, cb.data() + byte_offset, 16u);
}

bool ComputeMedianWaterPlaneY(const BinTextureData& water_depth, const BinTextureData& water_mrt0,
                              const Mat4& view_proj_inv, bool depth_inverted, float* out_y) {
  if (!water_depth.valid() || !water_mrt0.valid()) return false;
  const uint32_t w = water_depth.w;
  const uint32_t h = water_depth.h;
  const uint32_t depth_bpp = DxgiBytesPerPixel(static_cast<DXGI_FORMAT>(water_depth.dxgi_format));
  const uint32_t mrt_bpp = DxgiBytesPerPixel(static_cast<DXGI_FORMAT>(water_mrt0.dxgi_format));
  if (depth_bpp < 4u || mrt_bpp < 8u) return false;

  std::vector<float> ys;
  ys.reserve(1024u);
  const uint32_t step = std::max(1u, std::min(w, h) / 64u);
  for (uint32_t y = 0u; y < h; y += step) {
    for (uint32_t x = 0u; x < w; x += step) {
      const uint32_t mx = std::min(water_mrt0.w - 1u, static_cast<uint32_t>(
                                                          (static_cast<float>(x) + 0.5f) / w * water_mrt0.w));
      const uint32_t my = std::min(water_mrt0.h - 1u, static_cast<uint32_t>(
                                                          (static_cast<float>(y) + 0.5f) / h * water_mrt0.h));
      const size_t mrt_off = (static_cast<size_t>(my) * water_mrt0.w + mx) * mrt_bpp;
      uint32_t mrt_w = 0u;
      if (mrt_bpp == 8u) {
        uint16_t raw[4] = {};
        std::memcpy(raw, water_mrt0.pixels.data() + mrt_off, 8u);
        mrt_w = raw[3];
      } else if (mrt_bpp >= 16u) {
        std::memcpy(&mrt_w, water_mrt0.pixels.data() + mrt_off + 12u, 4u);
      }
      if ((mrt_w & 2u) == 0u) continue;
      const size_t depth_off = (static_cast<size_t>(y) * w + x) * depth_bpp;
      float d = 0.0f;
      std::memcpy(&d, water_depth.pixels.data() + depth_off, 4u);
      if (depth_inverted ? (d <= 0.0f) : (d >= 1.0f)) continue;
      const float ndc_x = (static_cast<float>(x) + 0.5f) / w * 2.0f - 1.0f;
      const float ndc_y = 1.0f - (static_cast<float>(y) + 0.5f) / h * 2.0f;
      const auto world_h = TransformRowVec4({ndc_x, ndc_y, d, 1.0f}, view_proj_inv);
      if (std::fabs(world_h[3]) > 1e-6f) {
        const float wy = world_h[1] / world_h[3];
        if (std::isfinite(wy)) ys.push_back(wy);
      }
    }
  }
  if (ys.empty()) return false;
  std::nth_element(ys.begin(), ys.begin() + ys.size() / 2u, ys.end());
  *out_y = ys[ys.size() / 2u];
  return true;
}

bool ParseArgs(int argc, char** argv, CliOptions* out) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--scene" && i + 1 < argc) {
      out->scene_dir = argv[++i];
    } else if (arg == "--out" && i + 1 < argc) {
      out->out_dir = argv[++i];
    } else if (arg == "--shaders" && i + 1 < argc) {
      out->shaders_dir = argv[++i];
    } else if (arg == "--use-dumped-probe") {
      out->use_dumped_probe = true;
    } else if (arg == "--use-env-cube") {
      out->use_env_cube = true;
    } else if (arg == "--skip-shadow") {
      out->skip_shadow = true;
    } else if (arg == "--skip-foliage") {
      out->skip_foliage = true;
    } else if (arg == "--skip-ps" && i + 1 < argc) {
      out->skip_ps_hashes.push_back(NormalizeHexHash(argv[++i]));
    } else if (arg == "--audit-rect" && i + 4 < argc) {
      out->has_audit_rect = true;
      out->audit_x0 = std::stoi(argv[++i]);
      out->audit_y0 = std::stoi(argv[++i]);
      out->audit_x1 = std::stoi(argv[++i]);
      out->audit_y1 = std::stoi(argv[++i]);
    } else if (arg == "--help" || arg == "-h") {
      std::cout << "Usage: wrv_sandbox --scene <dir> --out <dir> [--shaders <dir>] "
                   "[--use-dumped-probe] [--use-env-cube] [--skip-shadow] [--skip-foliage] "
                   "[--skip-ps <hex>] [--audit-rect x0 y0 x1 y1]\n";
      return false;
    } else {
      std::cerr << "Unknown or incomplete argument: " << arg << "\n";
      return false;
    }
  }
  if (out->scene_dir.empty() || out->out_dir.empty()) {
    std::cerr << "Error: --scene and --out are required.\n";
    return false;
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);

  CliOptions opts;
  if (!ParseArgs(argc, argv, &opts)) {
    CoUninitialize();
    return 1;
  }
  fs::create_directories(opts.out_dir);

  ManifestData manifest;
  if (!LoadManifest(opts.scene_dir / "manifest.txt", &manifest)) {
    std::cerr << "Failed to read manifest.txt from " << opts.scene_dir.string() << "\n";
    CoUninitialize();
    return 1;
  }

  std::vector<DrawRecord> draws;
  if (!LoadDrawsCsv(opts.scene_dir / "draws.csv", &draws)) {
    std::cerr << "Failed to read draws.csv\n";
    CoUninitialize();
    return 1;
  }

  std::vector<uint8_t> vertex_bytes;
  if (!ReadFileBytes(opts.scene_dir / "vertices.bin", &vertex_bytes)
      || vertex_bytes.size() % sizeof(WrvDumpVertex) != 0u) {
    std::cerr << "Failed to read vertices.bin (must be a multiple of 32 bytes)\n";
    CoUninitialize();
    return 1;
  }
  const uint32_t total_vertices = static_cast<uint32_t>(vertex_bytes.size() / sizeof(WrvDumpVertex));

  std::vector<uint8_t> cb_scene_bytes;
  std::vector<uint8_t> cb_probe_bytes;
  std::vector<uint8_t> cb_refl_bytes;
  std::vector<uint8_t> cb_clipmap_bytes;
  ReadFileBytes(opts.scene_dir / "cb_scene.bin", &cb_scene_bytes);
  ReadFileBytes(opts.scene_dir / "cb_probe.bin", &cb_probe_bytes);
  ReadFileBytes(opts.scene_dir / "cb_refl.bin", &cb_refl_bytes);
  ReadFileBytes(opts.scene_dir / "cb_clipmap.bin", &cb_clipmap_bytes);

  BinTextureData sky_bin;
  BinTextureData env_bin;
  BinTextureData water_depth_bin;
  BinTextureData water_mrt0_bin;
  BinTextureData scene_color_bin;
  BinTextureData probe_front_bin;
  BinTextureData probe_colour_bin;
  LoadBinTexture(opts.scene_dir / "sky_resolved.bin", &sky_bin);
  LoadBinTexture(opts.scene_dir / "env_cube.bin", &env_bin);
  LoadBinTexture(opts.scene_dir / "water_depth.bin", &water_depth_bin);
  LoadBinTexture(opts.scene_dir / "water_mrt0.bin", &water_mrt0_bin);
  LoadBinTexture(opts.scene_dir / "scene_color.bin", &scene_color_bin);
  if (opts.use_dumped_probe) {
    LoadBinTexture(opts.scene_dir / "probe_front.bin", &probe_front_bin);
    LoadBinTexture(opts.scene_dir / "probe_colour.bin", &probe_colour_bin);
  }

  // Create headless D3D11 hardware device.
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> ctx;
  D3D_FEATURE_LEVEL created_level = D3D_FEATURE_LEVEL_11_0;
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0u, levels, 2u, D3D11_SDK_VERSION,
                                 &device, &created_level, &ctx);
  if (FAILED(hr)) {
    std::cerr << "D3D11CreateDevice failed: 0x" << std::hex << hr << std::dec << "\n";
    CoUninitialize();
    return 1;
  }

  // Upload vertex buffer.
  D3D11_BUFFER_DESC vb_desc = {
      .ByteWidth = std::max<UINT>(static_cast<UINT>(vertex_bytes.size()), 32u),
      .Usage = D3D11_USAGE_IMMUTABLE,
      .BindFlags = D3D11_BIND_VERTEX_BUFFER,
  };
  const WrvDumpVertex dummy_vertex = {};
  D3D11_SUBRESOURCE_DATA vb_init = {.pSysMem = vertex_bytes.empty() ? static_cast<const void*>(&dummy_vertex)
                                                                    : static_cast<const void*>(vertex_bytes.data())};
  ComPtr<ID3D11Buffer> vb;
  if (FAILED(device->CreateBuffer(&vb_desc, &vb_init, &vb))) {
    std::cerr << "Failed to create vertex buffer\n";
    CoUninitialize();
    return 1;
  }

  // Load draw albedo textures.
  std::unordered_map<int32_t, ComPtr<ID3D11ShaderResourceView>> draw_textures;
  const fs::path tex_dir = opts.scene_dir / "textures";
  if (fs::exists(tex_dir)) {
    for (const auto& entry : fs::directory_iterator(tex_dir)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".bin") continue;
      const std::string stem = entry.path().stem().string();
      if (stem.rfind("tex_", 0u) != 0u) continue;
      const int32_t tex_id = std::stoi(stem.substr(4u));
      BinTextureData tex_bin;
      if (!LoadBinTexture(entry.path(), &tex_bin)) continue;
      if (tex_bin.dxgi_format == 0u) tex_bin.dxgi_format = DXGI_FORMAT_R8G8B8A8_UNORM;
      ComPtr<ID3D11ShaderResourceView> srv;
      if (CreateTextureFromBin(device.Get(), tex_bin, D3D11_BIND_SHADER_RESOURCE, false, &srv)) {
        draw_textures[tex_id] = std::move(srv);
      }
    }
  }

  // White 1x1 fallback SRV.
  const uint32_t white_px = 0xFFFFFFFFu;
  D3D11_TEXTURE2D_DESC white_desc = {
      .Width = 1u,
      .Height = 1u,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_IMMUTABLE,
      .BindFlags = D3D11_BIND_SHADER_RESOURCE,
  };
  D3D11_SUBRESOURCE_DATA white_init = {.pSysMem = &white_px, .SysMemPitch = 4u};
  ComPtr<ID3D11Texture2D> white_tex;
  ComPtr<ID3D11ShaderResourceView> white_srv;
  device->CreateTexture2D(&white_desc, &white_init, &white_tex);
  device->CreateShaderResourceView(white_tex.Get(), nullptr, &white_srv);

  // Samplers.
  D3D11_SAMPLER_DESC linear_wrap_desc = {
      .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
      .AddressU = D3D11_TEXTURE_ADDRESS_WRAP,
      .AddressV = D3D11_TEXTURE_ADDRESS_WRAP,
      .AddressW = D3D11_TEXTURE_ADDRESS_WRAP,
      .MaxLOD = D3D11_FLOAT32_MAX,
  };
  D3D11_SAMPLER_DESC linear_clamp_desc = linear_wrap_desc;
  linear_clamp_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  linear_clamp_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  linear_clamp_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  D3D11_SAMPLER_DESC point_clamp_desc = linear_clamp_desc;
  point_clamp_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;

  ComPtr<ID3D11SamplerState> samp_linear_wrap;
  ComPtr<ID3D11SamplerState> samp_linear_clamp;
  ComPtr<ID3D11SamplerState> samp_point_clamp;
  device->CreateSamplerState(&linear_wrap_desc, &samp_linear_wrap);
  device->CreateSamplerState(&linear_clamp_desc, &samp_linear_clamp);
  device->CreateSamplerState(&point_clamp_desc, &samp_point_clamp);

  // Upload optional GPU textures.
  ComPtr<ID3D11ShaderResourceView> sky_srv;
  ComPtr<ID3D11ShaderResourceView> env_srv;
  ComPtr<ID3D11ShaderResourceView> water_depth_srv;
  ComPtr<ID3D11ShaderResourceView> water_mrt0_srv;
  ComPtr<ID3D11ShaderResourceView> scene_color_srv;
  CreateTextureFromBin(device.Get(), sky_bin, D3D11_BIND_SHADER_RESOURCE, false, &sky_srv, "sky_resolved.bin");
  CreateTextureFromBin(device.Get(), env_bin, D3D11_BIND_SHADER_RESOURCE, true, &env_srv, "env_cube.bin");
  CreateTextureFromBin(device.Get(), water_depth_bin, D3D11_BIND_SHADER_RESOURCE, false, &water_depth_srv,
                       "water_depth.bin");
  CreateTextureFromBin(device.Get(), water_mrt0_bin, D3D11_BIND_SHADER_RESOURCE, false, &water_mrt0_srv,
                       "water_mrt0.bin");
  CreateTextureFromBin(device.Get(), scene_color_bin, D3D11_BIND_SHADER_RESOURCE, false, &scene_color_srv,
                       "scene_color.bin");
  std::cout << std::format("Loaded GPU textures: sky={} env={} water_depth={} (fmt={}) water_mrt0={} (fmt={}) scene_color={}\n",
                           sky_srv ? "ok" : "none", env_srv ? "ok" : "none", water_depth_srv ? "ok" : "none",
                           water_depth_bin.dxgi_format, water_mrt0_srv ? "ok" : "none", water_mrt0_bin.dxgi_format,
                           scene_color_srv ? "ok" : "none");

  // Build CBs matching WRV layouts (override with dumped bytes where present).
  WrvClipmapCb clipmap_cb;
  if (cb_clipmap_bytes.size() >= sizeof(WrvClipmapCb)) {
    std::memcpy(&clipmap_cb, cb_clipmap_bytes.data(), sizeof(WrvClipmapCb));
  } else {
    clipmap_cb.camera_pos[0] = manifest.camera_pos[0];
    clipmap_cb.camera_pos[1] = manifest.camera_pos[1];
    clipmap_cb.camera_pos[2] = manifest.camera_pos[2];
    clipmap_cb.internal_depth_w = manifest.internal_w;
    clipmap_cb.internal_depth_h = manifest.internal_h;
  }

  const uint32_t probe_res = std::max(16u, manifest.probe_res);
  const float probe_range = std::max(1.0f, manifest.probe_range);
  WrvProbeCb probe_cb;
  if (cb_probe_bytes.size() >= sizeof(WrvProbeCb)) {
    std::memcpy(&probe_cb, cb_probe_bytes.data(), sizeof(WrvProbeCb));
  }
  probe_cb.front_centre[0] = manifest.probe_centre[0];
  probe_cb.front_centre[1] = manifest.probe_centre[1];
  probe_cb.front_centre[2] = manifest.probe_centre[2];
  probe_cb.front_centre[3] = 1.0f;
  if (probe_cb.back_centre[3] <= 0.0f) probe_cb.back_centre[3] = 1.0f;
  probe_cb.params[0] = probe_range;
  probe_cb.params[1] = static_cast<float>(probe_res);
  probe_cb.params[2] = 0.0f;
  if (probe_cb.trace[0] < 1.0f) probe_cb.trace[0] = 64.0f;
  if (probe_cb.trace[1] <= 0.0f) probe_cb.trace[1] = 0.25f;
  if (probe_cb.trace[2] <= 0.0f) probe_cb.trace[2] = 2.0f / static_cast<float>(probe_res);
  probe_cb.trace[3] = 1.0f;

  // Ensure cb_scene buffer has at least 800 bytes (up to c49).
  if (cb_scene_bytes.size() < 800u) cb_scene_bytes.resize(800u, 0u);
  auto cb_scene = CreateConstantBuffer(device.Get(), cb_scene_bytes.data(), cb_scene_bytes.size());
  auto cb_probe = CreateConstantBuffer(device.Get(), &probe_cb, sizeof(probe_cb));
  auto cb_clipmap = CreateConstantBuffer(device.Get(), &clipmap_cb, sizeof(clipmap_cb));

  // Create probe GPU resources (6-face depth/normal, RGBA16F colour with mip chain, DSV, draw-ID).
  uint32_t probe_mips = 1u;
  for (uint32_t s = probe_res; s > 1u; s >>= 1u) ++probe_mips;

  D3D11_TEXTURE2D_DESC probe_u32_desc = {
      .Width = probe_res,
      .Height = probe_res,
      .MipLevels = 1u,
      .ArraySize = kProbeFaces,
      .Format = DXGI_FORMAT_R32_UINT,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
  };
  ComPtr<ID3D11Texture2D> probe_tex;
  ComPtr<ID3D11Texture2D> probe_draw_id_tex;
  ComPtr<ID3D11ShaderResourceView> probe_srv;
  ComPtr<ID3D11UnorderedAccessView> probe_uav;
  ComPtr<ID3D11ShaderResourceView> probe_draw_id_srv;
  ComPtr<ID3D11UnorderedAccessView> probe_draw_id_uav;
  device->CreateTexture2D(&probe_u32_desc, nullptr, &probe_tex);
  device->CreateTexture2D(&probe_u32_desc, nullptr, &probe_draw_id_tex);
  device->CreateShaderResourceView(probe_tex.Get(), nullptr, &probe_srv);
  device->CreateUnorderedAccessView(probe_tex.Get(), nullptr, &probe_uav);
  device->CreateShaderResourceView(probe_draw_id_tex.Get(), nullptr, &probe_draw_id_srv);
  device->CreateUnorderedAccessView(probe_draw_id_tex.Get(), nullptr, &probe_draw_id_uav);

  D3D11_TEXTURE2D_DESC probe_col_desc = {
      .Width = probe_res,
      .Height = probe_res,
      .MipLevels = probe_mips,
      .ArraySize = kProbeFaces,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
  };
  ComPtr<ID3D11Texture2D> probe_colour_tex;
  ComPtr<ID3D11RenderTargetView> probe_colour_rtv;
  ComPtr<ID3D11ShaderResourceView> probe_colour_srv;
  device->CreateTexture2D(&probe_col_desc, nullptr, &probe_colour_tex);
  D3D11_RENDER_TARGET_VIEW_DESC col_rtv_desc = {
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY,
      .Texture2DArray = {.MipSlice = 0u, .FirstArraySlice = 0u, .ArraySize = kProbeFaces},
  };
  device->CreateRenderTargetView(probe_colour_tex.Get(), &col_rtv_desc, &probe_colour_rtv);
  device->CreateShaderResourceView(probe_colour_tex.Get(), nullptr, &probe_colour_srv);

  D3D11_TEXTURE2D_DESC probe_dsv_desc = {
      .Width = probe_res,
      .Height = probe_res,
      .MipLevels = 1u,
      .ArraySize = kProbeFaces,
      .Format = DXGI_FORMAT_D24_UNORM_S8_UINT,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_DEPTH_STENCIL,
  };
  ComPtr<ID3D11Texture2D> probe_dsv_tex;
  ComPtr<ID3D11DepthStencilView> probe_dsv;
  device->CreateTexture2D(&probe_dsv_desc, nullptr, &probe_dsv_tex);
  device->CreateDepthStencilView(probe_dsv_tex.Get(), nullptr, &probe_dsv);

  // Clear probe resources.
  const UINT clear_empty[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
  const float clear_zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  ctx->ClearUnorderedAccessViewUint(probe_uav.Get(), clear_empty);
  ctx->ClearUnorderedAccessViewUint(probe_draw_id_uav.Get(), clear_empty);
  ctx->ClearRenderTargetView(probe_colour_rtv.Get(), clear_zero);
  ctx->ClearDepthStencilView(probe_dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0u);

  // Compile inline probe VS/GS/draw-ID PS and exact repo WRV shaders.
  auto probe_vs_blob = CompileHlslString(kProbeInlineSource, "probe_inline", "ProbeVS", "vs_5_0");
  auto probe_gs_blob = CompileHlslString(kProbeInlineSource, "probe_inline", "ProbeGS", "gs_5_0");
  auto probe_id_ps_blob = CompileHlslString(kProbeInlineSource, "probe_inline", "ProbeDrawIdPS", "ps_5_0");
  auto probe_ps_blob = CompileHlslFile(opts.shaders_dir / "wrv_probe_capture.ps_5_0.hlsl", "main", "ps_5_0");
  auto probe_mips_blob = CompileHlslFile(opts.shaders_dir / "wrv_probe_colour_mips.cs_5_0.hlsl", "main", "cs_5_0");
  auto water_cs_blob = CompileHlslFile(opts.shaders_dir / "wrv_water_trace.cs_5_0.hlsl", "main", "cs_5_0");
  auto probe_col_blob = CompileHlslFile(opts.shaders_dir / "wrv_probe_colour.cs_5_0.hlsl", "main", "cs_5_0");
  auto scene_vs_blob = CompileHlslString(kSceneRenderSource, "scene_render", "SceneVS", "vs_5_0");
  auto scene_ps_blob = CompileHlslString(kSceneRenderSource, "scene_render", "ScenePS", "ps_5_0");
  auto sky_vs_blob = CompileHlslString(kSceneRenderSource, "scene_render", "SkyVS", "vs_5_0");
  auto sky_ps_blob = CompileHlslString(kSceneRenderSource, "scene_render", "SkyPS", "ps_5_0");
  auto pano_cs_blob = CompileHlslString(kPanoramaSource, "panorama", "main", "cs_5_0");

  if (!probe_vs_blob || !probe_gs_blob || !probe_id_ps_blob || !probe_ps_blob || !probe_mips_blob || !water_cs_blob
      || !scene_vs_blob || !scene_ps_blob || !sky_vs_blob || !sky_ps_blob || !pano_cs_blob) {
    std::cerr << "One or more required shaders failed to compile.\n";
    CoUninitialize();
    return 1;
  }

  ComPtr<ID3D11VertexShader> probe_vs;
  ComPtr<ID3D11GeometryShader> probe_gs;
  ComPtr<ID3D11PixelShader> probe_ps;
  ComPtr<ID3D11PixelShader> probe_id_ps;
  ComPtr<ID3D11ComputeShader> probe_col_cs;
  ComPtr<ID3D11ComputeShader> probe_mips_cs;
  ComPtr<ID3D11ComputeShader> water_cs;
  ComPtr<ID3D11VertexShader> scene_vs;
  ComPtr<ID3D11PixelShader> scene_ps;
  ComPtr<ID3D11VertexShader> sky_vs;
  ComPtr<ID3D11PixelShader> sky_ps;
  ComPtr<ID3D11ComputeShader> pano_cs;
  device->CreateVertexShader(probe_vs_blob->GetBufferPointer(), probe_vs_blob->GetBufferSize(), nullptr, &probe_vs);
  device->CreateGeometryShader(probe_gs_blob->GetBufferPointer(), probe_gs_blob->GetBufferSize(), nullptr, &probe_gs);
  device->CreatePixelShader(probe_ps_blob->GetBufferPointer(), probe_ps_blob->GetBufferSize(), nullptr, &probe_ps);
  device->CreatePixelShader(probe_id_ps_blob->GetBufferPointer(), probe_id_ps_blob->GetBufferSize(), nullptr,
                            &probe_id_ps);
  if (probe_col_blob) {
    device->CreateComputeShader(probe_col_blob->GetBufferPointer(), probe_col_blob->GetBufferSize(), nullptr,
                                &probe_col_cs);
  }
  device->CreateComputeShader(probe_mips_blob->GetBufferPointer(), probe_mips_blob->GetBufferSize(), nullptr,
                              &probe_mips_cs);
  device->CreateComputeShader(water_cs_blob->GetBufferPointer(), water_cs_blob->GetBufferSize(), nullptr, &water_cs);
  device->CreateVertexShader(scene_vs_blob->GetBufferPointer(), scene_vs_blob->GetBufferSize(), nullptr, &scene_vs);
  device->CreatePixelShader(scene_ps_blob->GetBufferPointer(), scene_ps_blob->GetBufferSize(), nullptr, &scene_ps);
  device->CreateVertexShader(sky_vs_blob->GetBufferPointer(), sky_vs_blob->GetBufferSize(), nullptr, &sky_vs);
  device->CreatePixelShader(sky_ps_blob->GetBufferPointer(), sky_ps_blob->GetBufferSize(), nullptr, &sky_ps);
  device->CreateComputeShader(pano_cs_blob->GetBufferPointer(), pano_cs_blob->GetBufferSize(), nullptr, &pano_cs);

  // Shared input layout for WrvDumpVertex.
  const D3D11_INPUT_ELEMENT_DESC layout_desc[] = {
      {"POSITION", 0u, DXGI_FORMAT_R32G32B32_FLOAT, 0u, 0u, D3D11_INPUT_PER_VERTEX_DATA, 0u},
      {"NORMAL", 0u, DXGI_FORMAT_R32G32B32_FLOAT, 0u, 12u, D3D11_INPUT_PER_VERTEX_DATA, 0u},
      {"TEXCOORD", 0u, DXGI_FORMAT_R32G32_FLOAT, 0u, 24u, D3D11_INPUT_PER_VERTEX_DATA, 0u},
  };
  ComPtr<ID3D11InputLayout> input_layout;
  device->CreateInputLayout(layout_desc, 3u, probe_vs_blob->GetBufferPointer(), probe_vs_blob->GetBufferSize(),
                            &input_layout);

  // Rasterizer & depth states.
  D3D11_RASTERIZER_DESC rs_desc = {
      .FillMode = D3D11_FILL_SOLID,
      .CullMode = D3D11_CULL_NONE,
      .DepthClipEnable = TRUE,
  };
  ComPtr<ID3D11RasterizerState> rs_none;
  device->CreateRasterizerState(&rs_desc, &rs_none);

  D3D11_DEPTH_STENCIL_DESC ds_less_desc = {
      .DepthEnable = TRUE,
      .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL,
      .DepthFunc = D3D11_COMPARISON_LESS_EQUAL,
  };
  D3D11_DEPTH_STENCIL_DESC ds_eq_desc = {
      .DepthEnable = TRUE,
      .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO,
      .DepthFunc = D3D11_COMPARISON_EQUAL,
  };
  D3D11_DEPTH_STENCIL_DESC ds_greater_desc = ds_less_desc;
  ds_greater_desc.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
  D3D11_DEPTH_STENCIL_DESC ds_off_desc = {.DepthEnable = FALSE};
  ComPtr<ID3D11DepthStencilState> ds_less;
  ComPtr<ID3D11DepthStencilState> ds_eq;
  ComPtr<ID3D11DepthStencilState> ds_greater;
  ComPtr<ID3D11DepthStencilState> ds_off;
  device->CreateDepthStencilState(&ds_less_desc, &ds_less);
  device->CreateDepthStencilState(&ds_eq_desc, &ds_eq);
  device->CreateDepthStencilState(&ds_greater_desc, &ds_greater);
  device->CreateDepthStencilState(&ds_off_desc, &ds_off);

  uint64_t camera_draws = 0u;
  uint64_t shadow_draws = 0u;
  uint64_t total_triangles = 0u;
  for (const auto& d : draws) {
    if (d.shadow != 0u) ++shadow_draws;
    else ++camera_draws;
    total_triangles += d.vertex_count / 3u;
  }

  // Step 3: Populate probe (either from dumped bin or by re-rasterizing the 3D scene).
  const UINT stride = sizeof(WrvDumpVertex);
  const UINT offset = 0u;
  ctx->IASetInputLayout(input_layout.Get());
  ctx->IASetVertexBuffers(0u, 1u, vb.GetAddressOf(), &stride, &offset);
  ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx->RSSetState(rs_none.Get());

  if (opts.use_dumped_probe && probe_front_bin.valid()) {
    const uint32_t bpp = 4u;
    const uint32_t slice_pitch = probe_front_bin.w * probe_front_bin.h * bpp;
    for (uint32_t s = 0u; s < std::min(kProbeFaces, probe_front_bin.slices); ++s) {
      if (probe_front_bin.pixels.size() >= static_cast<size_t>(s + 1u) * slice_pitch) {
        ctx->UpdateSubresource(probe_tex.Get(), s, nullptr, probe_front_bin.pixels.data() + s * slice_pitch,
                               probe_front_bin.w * bpp, slice_pitch);
      }
    }
    if (probe_colour_bin.valid()) {
      const uint32_t cbpp = DxgiBytesPerPixel(static_cast<DXGI_FORMAT>(probe_colour_bin.dxgi_format));
      const uint32_t cslice = probe_colour_bin.w * probe_colour_bin.h * cbpp;
      for (uint32_t s = 0u; s < std::min(kProbeFaces, probe_colour_bin.slices); ++s) {
        if (probe_colour_bin.pixels.size() >= static_cast<size_t>(s + 1u) * cslice) {
          const UINT sub = D3D11CalcSubresource(0u, s, probe_mips);
          ctx->UpdateSubresource(probe_colour_tex.Get(), sub, nullptr, probe_colour_bin.pixels.data() + s * cslice,
                                 probe_colour_bin.w * cbpp, cslice);
        }
      }
    }
  } else {
    const D3D11_VIEWPORT probe_vp = {
        .Width = static_cast<float>(probe_res),
        .Height = static_cast<float>(probe_res),
        .MinDepth = 0.0f,
        .MaxDepth = 1.0f,
    };
    ctx->RSSetViewports(1u, &probe_vp);
    ctx->VSSetShader(probe_vs.Get(), nullptr, 0u);
    ctx->GSSetShader(probe_gs.Get(), nullptr, 0u);
    ctx->GSSetConstantBuffers(9u, 1u, cb_probe.GetAddressOf());
    ctx->PSSetConstantBuffers(0u, 1u, cb_scene.GetAddressOf());
    ctx->PSSetConstantBuffers(9u, 1u, cb_probe.GetAddressOf());
    ctx->PSSetConstantBuffers(11u, 1u, cb_clipmap.GetAddressOf());
    ctx->PSSetSamplers(0u, 1u, samp_linear_wrap.GetAddressOf());

    ID3D11RenderTargetView* rtvs[1] = {probe_colour_rtv.Get()};
    ID3D11UnorderedAccessView* probe_uavs[1] = {probe_uav.Get()};
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(1u, rtvs, probe_dsv.Get(), 1u, 1u, probe_uavs, nullptr);
    ctx->OMSetDepthStencilState(ds_less.Get(), 0u);
    ctx->PSSetShader(probe_ps.Get(), nullptr, 0u);

    auto draw_should_skip = [&](const DrawRecord& d) {
      if (d.vertex_count == 0u || d.vertex_offset + d.vertex_count > total_vertices) return true;
      if (opts.skip_shadow && d.shadow != 0u) return true;
      if (opts.skip_foliage && d.foliage != 0u) return true;
      if (ShouldSkipPs(opts, d.ps_hash)) return true;
      return false;
    };

    for (const auto& d : draws) {
      if (draw_should_skip(d)) continue;
      const DrawConstantsCb dc = {d.id, d.has_uv, d.shadow, d.foliage};
      auto cb_dc = CreateConstantBuffer(device.Get(), &dc, sizeof(dc));
      ctx->GSSetConstantBuffers(3u, 1u, cb_dc.GetAddressOf());
      auto it = draw_textures.find(d.tex_id);
      ID3D11ShaderResourceView* tex_srv = (it != draw_textures.end()) ? it->second.Get() : white_srv.Get();
      ctx->PSSetShaderResources(0u, 1u, &tex_srv);
      ctx->Draw(d.vertex_count, d.vertex_offset);
    }

    // Second pass: record winning draw.id into probe_draw_id at equal depth.
    ID3D11UnorderedAccessView* id_uavs[1] = {probe_draw_id_uav.Get()};
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(0u, nullptr, probe_dsv.Get(), 0u, 1u, id_uavs, nullptr);
    ctx->OMSetDepthStencilState(ds_eq.Get(), 0u);
    ctx->PSSetShader(probe_id_ps.Get(), nullptr, 0u);
    for (const auto& d : draws) {
      if (draw_should_skip(d)) continue;
      const DrawConstantsCb dc = {d.id, d.has_uv, d.shadow, d.foliage};
      auto cb_dc = CreateConstantBuffer(device.Get(), &dc, sizeof(dc));
      ctx->GSSetConstantBuffers(3u, 1u, cb_dc.GetAddressOf());
      ctx->PSSetConstantBuffers(3u, 1u, cb_dc.GetAddressOf());
      ctx->Draw(d.vertex_count, d.vertex_offset);
    }

    ctx->OMSetRenderTargetsAndUnorderedAccessViews(0u, nullptr, nullptr, 0u, 0u, nullptr, nullptr);
    ctx->GSSetShader(nullptr, nullptr, 0u);

    // Optional screen-lit refinement via exact wrv_probe_colour.cs_5_0.hlsl.
    if (probe_col_cs && scene_color_srv && water_depth_srv) {
      WrvPassCb pass_cb;
      pass_cb.flags[1] = manifest.depth_inverted;
      pass_cb.flags[2] = 2u;  // Sora2nd
      const float response = 1.0f;
      std::memcpy(&pass_cb.trace_state[2], &response, sizeof(float));
      pass_cb.trace_state[3] = water_mrt0_srv ? 1u : 0u;
      auto cb_pass = CreateConstantBuffer(device.Get(), &pass_cb, sizeof(pass_cb));

      D3D11_UNORDERED_ACCESS_VIEW_DESC col_uav0_desc = {
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY,
          .Texture2DArray = {.MipSlice = 0u, .FirstArraySlice = 0u, .ArraySize = kProbeFaces},
      };
      ComPtr<ID3D11UnorderedAccessView> col_uav0;
      if (SUCCEEDED(device->CreateUnorderedAccessView(probe_colour_tex.Get(), &col_uav0_desc, &col_uav0))) {
        ID3D11ShaderResourceView* srvs[4] = {scene_color_srv.Get(), water_depth_srv.Get(), water_mrt0_srv.Get(),
                                             probe_srv.Get()};
        ctx->CSSetShader(probe_col_cs.Get(), nullptr, 0u);
        ctx->CSSetConstantBuffers(0u, 1u, cb_scene.GetAddressOf());
        ctx->CSSetConstantBuffers(9u, 1u, cb_probe.GetAddressOf());
        ctx->CSSetConstantBuffers(12u, 1u, cb_pass.GetAddressOf());
        ctx->CSSetSamplers(0u, 1u, samp_linear_clamp.GetAddressOf());
        ctx->CSSetShaderResources(0u, 4u, srvs);
        ctx->CSSetUnorderedAccessViews(0u, 1u, col_uav0.GetAddressOf(), nullptr);
        const UINT groups = (probe_res + 7u) / 8u;
        ctx->Dispatch(groups, groups, kProbeFaces);
        ID3D11ShaderResourceView* null_srvs[4] = {};
        ID3D11UnorderedAccessView* null_uav = nullptr;
        ctx->CSSetShaderResources(0u, 4u, null_srvs);
        ctx->CSSetUnorderedAccessViews(0u, 1u, &null_uav, nullptr);
      }
    }
  }

  // Generate probe colour mip chain via exact wrv_probe_colour_mips.cs_5_0.hlsl.
  ctx->CSSetShader(probe_mips_cs.Get(), nullptr, 0u);
  for (uint32_t mip = 1u; mip < probe_mips; ++mip) {
    const uint32_t dst_dim = std::max(1u, probe_res >> mip);
    D3D11_SHADER_RESOURCE_VIEW_DESC src_desc = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY,
        .Texture2DArray = {.MostDetailedMip = mip - 1u, .MipLevels = 1u, .FirstArraySlice = 0u, .ArraySize = kProbeFaces},
    };
    D3D11_UNORDERED_ACCESS_VIEW_DESC dst_desc = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY,
        .Texture2DArray = {.MipSlice = mip, .FirstArraySlice = 0u, .ArraySize = kProbeFaces},
    };
    ComPtr<ID3D11ShaderResourceView> src_srv;
    ComPtr<ID3D11UnorderedAccessView> dst_uav;
    device->CreateShaderResourceView(probe_colour_tex.Get(), &src_desc, &src_srv);
    device->CreateUnorderedAccessView(probe_colour_tex.Get(), &dst_desc, &dst_uav);
    ctx->CSSetShaderResources(0u, 1u, src_srv.GetAddressOf());
    ctx->CSSetUnorderedAccessViews(0u, 1u, dst_uav.GetAddressOf(), nullptr);
    const UINT groups = (dst_dim + 7u) / 8u;
    ctx->Dispatch(groups, groups, kProbeFaces);
    ID3D11ShaderResourceView* null_srv = nullptr;
    ID3D11UnorderedAccessView* null_uav = nullptr;
    ctx->CSSetShaderResources(0u, 1u, &null_srv);
    ctx->CSSetUnorderedAccessViews(0u, 1u, &null_uav, nullptr);
  }

  // Step 4: Render main camera view (scene_lit.png) + planar mirror reflection (water_ref_planar.png).
  const uint32_t render_w = (manifest.internal_w > 0u) ? manifest.internal_w : 1280u;
  const uint32_t render_h = (manifest.internal_h > 0u) ? manifest.internal_h : 720u;
  const uint32_t water_w = (manifest.water_w > 0u) ? manifest.water_w : water_depth_bin.w;
  const uint32_t water_h = (manifest.water_h > 0u) ? manifest.water_h : water_depth_bin.h;
  const uint32_t ref_w = (water_w > 0u) ? water_w : render_w;
  const uint32_t ref_h = (water_h > 0u) ? water_h : render_h;
  const Mat4 view_proj = ReadCbMatrixColumnMajor(cb_scene_bytes, 16u);
  const Mat4 view_proj_inv = ReadCbMatrixColumnMajor(cb_scene_bytes, 20u);

  float water_y = manifest.camera_pos[1] - 1.5f;
  const bool found_water_y =
      ComputeMedianWaterPlaneY(water_depth_bin, water_mrt0_bin, view_proj_inv, manifest.depth_inverted != 0u, &water_y);

  const bool use_env_for_sky = opts.use_env_cube || !sky_srv;

  auto render_scene_view = [&](const Mat4& vp, const Mat4& vp_inv, const std::array<float, 3>& cam_pos,
                               uint32_t out_w, uint32_t out_h, bool is_reflect,
                               std::vector<uint8_t>* out_bgra) -> bool {
    D3D11_TEXTURE2D_DESC rt_desc = {
        .Width = out_w,
        .Height = out_h,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .SampleDesc = {.Count = 1u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
    };
    D3D11_TEXTURE2D_DESC ds_desc = rt_desc;
    ds_desc.Format = DXGI_FORMAT_D32_FLOAT;
    ds_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ComPtr<ID3D11Texture2D> rt_tex;
    ComPtr<ID3D11Texture2D> ds_tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    device->CreateTexture2D(&rt_desc, nullptr, &rt_tex);
    device->CreateTexture2D(&ds_desc, nullptr, &ds_tex);
    device->CreateRenderTargetView(rt_tex.Get(), nullptr, &rtv);
    device->CreateDepthStencilView(ds_tex.Get(), nullptr, &dsv);

    const float clear_col[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    ctx->ClearRenderTargetView(rtv.Get(), clear_col);
    ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, manifest.depth_inverted != 0u ? 0.0f : 1.0f, 0u);

    const D3D11_VIEWPORT vp_desc = {
        .Width = static_cast<float>(out_w),
        .Height = static_cast<float>(out_h),
        .MinDepth = 0.0f,
        .MaxDepth = 1.0f,
    };
    ctx->RSSetViewports(1u, &vp_desc);
    ctx->RSSetState(rs_none.Get());
    ctx->OMSetRenderTargets(1u, rtv.GetAddressOf(), dsv.Get());

    RenderViewCb rcb;
    WriteHlslColumnMajor(vp, rcb.view_proj);
    WriteHlslColumnMajor(vp_inv, rcb.view_proj_inv);
    rcb.camera_pos[0] = cam_pos[0];
    rcb.camera_pos[1] = cam_pos[1];
    rcb.camera_pos[2] = cam_pos[2];
    rcb.sun_dir[0] = clipmap_cb.sun_dir[0];
    rcb.sun_dir[1] = clipmap_cb.sun_dir[1];
    rcb.sun_dir[2] = clipmap_cb.sun_dir[2];
    rcb.sun_color[0] = clipmap_cb.sun_color[0];
    rcb.sun_color[1] = clipmap_cb.sun_color[1];
    rcb.sun_color[2] = clipmap_cb.sun_color[2];
    rcb.water_plane[0] = water_y;
    rcb.water_plane[1] = found_water_y ? 1.0f : 0.0f;
    rcb.water_plane[2] = sky_srv ? 1.0f : 0.0f;
    rcb.water_plane[3] = (use_env_for_sky && env_srv) ? 1.0f : 0.0f;
    float r29[4] = {};
    float r30[4] = {};
    float r32[4] = {};
    ReadCbFloat4(cb_scene_bytes, 29u, r29);
    ReadCbFloat4(cb_scene_bytes, 30u, r30);
    ReadCbFloat4(cb_scene_bytes, 32u, r32);
    rcb.fog_params[0] = r29[2];
    rcb.fog_params[1] = r29[3];
    rcb.fog_params[2] = r30[3];
    rcb.fog_params[3] = r32[0];
    rcb.fog_color[0] = r30[0];
    rcb.fog_color[1] = r30[1];
    rcb.fog_color[2] = r30[2];
    for (size_t i = 0u; i < 4u; ++i) ReadCbFloat4(cb_scene_bytes, 37u + i, rcb.light_probe[i]);
    ReadCbFloat4(cb_scene_bytes, 47u, rcb.map_tint);
    ReadCbFloat4(cb_scene_bytes, 27u, rcb.shadow_color);
    rcb.tex_flags[2] = is_reflect ? 1.0f : 0.0f;

    auto cb_rcb = CreateConstantBuffer(device.Get(), &rcb, sizeof(rcb));
    ctx->VSSetConstantBuffers(0u, 1u, cb_rcb.GetAddressOf());
    ctx->PSSetConstantBuffers(0u, 1u, cb_rcb.GetAddressOf());
    ctx->PSSetSamplers(0u, 1u, samp_linear_wrap.GetAddressOf());

    // Sky background pass.
    ID3D11ShaderResourceView* sky_srvs[2] = {sky_srv.Get(), use_env_for_sky ? env_srv.Get() : nullptr};
    ctx->OMSetDepthStencilState(ds_off.Get(), 0u);
    ctx->VSSetShader(sky_vs.Get(), nullptr, 0u);
    ctx->PSSetShader(sky_ps.Get(), nullptr, 0u);
    ctx->PSSetShaderResources(1u, 2u, sky_srvs);
    ctx->IASetInputLayout(nullptr);
    ctx->Draw(3u, 0u);

    // Geometry pass (camera draws only).
    ctx->OMSetDepthStencilState(manifest.depth_inverted != 0u ? ds_greater.Get() : ds_less.Get(), 0u);
    ctx->IASetInputLayout(input_layout.Get());
    ctx->IASetVertexBuffers(0u, 1u, vb.GetAddressOf(), &stride, &offset);
    ctx->VSSetShader(scene_vs.Get(), nullptr, 0u);
    ctx->PSSetShader(scene_ps.Get(), nullptr, 0u);
    for (const auto& d : draws) {
      if (d.shadow != 0u || d.vertex_count == 0u || d.vertex_offset + d.vertex_count > total_vertices) continue;
      if (ShouldSkipPs(opts, d.ps_hash)) continue;
      rcb.tex_flags[0] = (d.has_uv != 0u) ? 1.0f : 0.0f;
      rcb.tex_flags[1] = (d.foliage != 0u) ? 1.0f : 0.0f;
      rcb.tex_flags[2] = is_reflect ? 1.0f : 0.0f;
      auto cb_draw = CreateConstantBuffer(device.Get(), &rcb, sizeof(rcb));
      ctx->PSSetConstantBuffers(0u, 1u, cb_draw.GetAddressOf());
      auto it = draw_textures.find(d.tex_id);
      ID3D11ShaderResourceView* tex_srv = (it != draw_textures.end()) ? it->second.Get() : white_srv.Get();
      ctx->PSSetShaderResources(0u, 1u, &tex_srv);
      ctx->Draw(d.vertex_count, d.vertex_offset);
    }

    ctx->OMSetRenderTargets(0u, nullptr, nullptr);
    uint32_t read_w = 0u;
    uint32_t read_h = 0u;
    return ReadTextureBgra8(device.Get(), ctx.Get(), rt_tex.Get(), true, out_bgra, &read_w, &read_h);
  };

  std::vector<uint8_t> scene_lit_bgra;
  if (render_scene_view(view_proj, view_proj_inv, manifest.camera_pos, render_w, render_h, false, &scene_lit_bgra)) {
    const bool ok = SavePngRgba8(opts.out_dir / "scene_lit.png", render_w, render_h, scene_lit_bgra);
    std::cout << std::format("scene_lit.png: {} ({}x{})\n", ok ? "written" : "FAILED", render_w, render_h);
  }

  // Ground-truth planar mirror reflection across Y = water_y at (water_w, water_h).
  Mat4 reflect_y;
  reflect_y.m[0][0] = 1.0f;
  reflect_y.m[1][1] = -1.0f;
  reflect_y.m[2][2] = 1.0f;
  reflect_y.m[3][1] = 2.0f * water_y;
  reflect_y.m[3][3] = 1.0f;
  const Mat4 vp_refl = MultiplyMat4(reflect_y, view_proj);
  const Mat4 vp_refl_inv = MultiplyMat4(view_proj_inv, reflect_y);
  const std::array<float, 3> cam_refl = {manifest.camera_pos[0], 2.0f * water_y - manifest.camera_pos[1],
                                         manifest.camera_pos[2]};
  std::vector<uint8_t> ref_planar_bgra;
  const bool ref_planar_ok = render_scene_view(vp_refl, vp_refl_inv, cam_refl, ref_w, ref_h, true, &ref_planar_bgra);

  // Step 5: Replay exact repo wrv_water_trace.cs_5_0.hlsl (SSR off for pure probe evaluation).
  bool water_probe_written = false;
  if (water_w > 0u && water_h > 0u && water_depth_srv && water_mrt0_srv) {
    WrvReflectionCb refl_cb;
    if (cb_refl_bytes.size() >= sizeof(WrvReflectionCb)) {
      std::memcpy(&refl_cb, cb_refl_bytes.data(), sizeof(WrvReflectionCb));
    }
    refl_cb.dims[0] = water_w;
    refl_cb.dims[1] = water_h;
    refl_cb.dims[2] = water_w;
    refl_cb.dims[3] = water_h;
    refl_cb.flags[0] = 1u;  // Sora2nd
    refl_cb.flags[1] = manifest.depth_inverted;
    if (opts.use_env_cube) {
      refl_cb.miss[0] = 0.0f;  // Sky + Env cube
      refl_cb.miss[2] = static_cast<float>(env_bin.w);
      refl_cb.miss[3] = env_srv ? 1.0f : 0.0f;
    } else if (sky_srv) {
      // Respect cb_refl.bin sky-only miss mode (2) so Falcom env_cube never overrides sky.
      refl_cb.miss[0] = 2.0f;
      refl_cb.miss[2] = 0.0f;
      refl_cb.miss[3] = 0.0f;
    }
    if (refl_cb.miss[1] <= 0.0f) refl_cb.miss[1] = 1.0f;
    refl_cb.trace[2] = 1.0f;
    refl_cb.trace[3] = 0.0f;  // Mirror roughness
    refl_cb.apply[3] = 1.0f;
    refl_cb.ssr[0] = 0u;      // SSR off for pure probe evaluation
    refl_cb.cache[0] = 0.0f;  // World cache unbound
    auto cb_refl = CreateConstantBuffer(device.Get(), &refl_cb, sizeof(refl_cb));

    D3D11_TEXTURE2D_DESC wt_desc = {
        .Width = water_w,
        .Height = water_h,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .SampleDesc = {.Count = 1u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
    };
    ComPtr<ID3D11Texture2D> water_out_tex;
    ComPtr<ID3D11Texture2D> water_src_tex;
    ComPtr<ID3D11UnorderedAccessView> water_out_uav;
    ComPtr<ID3D11UnorderedAccessView> water_src_uav;
    device->CreateTexture2D(&wt_desc, nullptr, &water_out_tex);
    wt_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    device->CreateTexture2D(&wt_desc, nullptr, &water_src_tex);
    device->CreateUnorderedAccessView(water_out_tex.Get(), nullptr, &water_out_uav);
    device->CreateUnorderedAccessView(water_src_tex.Get(), nullptr, &water_src_uav);

    auto dispatch_water = [&](uint32_t debug_view) {
      WrvPassCb pass_cb;
      pass_cb.flags[0] = debug_view;
      pass_cb.flags[1] = manifest.depth_inverted;
      auto cb_pass = CreateConstantBuffer(device.Get(), &pass_cb, sizeof(pass_cb));

      ID3D11ShaderResourceView* srvs[19] = {};
      srvs[0] = water_depth_srv.Get();
      srvs[1] = water_mrt0_srv.Get();
      srvs[7] = sky_srv.Get();
      srvs[8] = use_env_for_sky ? env_srv.Get() : nullptr;
      srvs[17] = probe_srv.Get();
      srvs[18] = probe_colour_srv.Get();
      ID3D11UnorderedAccessView* uavs[2] = {water_out_uav.Get(), water_src_uav.Get()};
      ctx->CSSetShader(water_cs.Get(), nullptr, 0u);
      ctx->CSSetConstantBuffers(0u, 1u, cb_scene.GetAddressOf());
      ctx->CSSetConstantBuffers(9u, 1u, cb_probe.GetAddressOf());
      ctx->CSSetConstantBuffers(10u, 1u, cb_refl.GetAddressOf());
      ctx->CSSetConstantBuffers(11u, 1u, cb_clipmap.GetAddressOf());
      ctx->CSSetConstantBuffers(12u, 1u, cb_pass.GetAddressOf());
      ctx->CSSetSamplers(1u, 1u, samp_linear_clamp.GetAddressOf());
      ctx->CSSetSamplers(2u, 1u, samp_point_clamp.GetAddressOf());
      ctx->CSSetShaderResources(0u, 19u, srvs);
      ctx->CSSetUnorderedAccessViews(0u, 2u, uavs, nullptr);
      ctx->Dispatch((water_w + 7u) / 8u, (water_h + 7u) / 8u, 1u);

      ID3D11ShaderResourceView* null_srvs[19] = {};
      ID3D11UnorderedAccessView* null_uavs[2] = {};
      ctx->CSSetShaderResources(0u, 19u, null_srvs);
      ctx->CSSetUnorderedAccessViews(0u, 2u, null_uavs, nullptr);
    };

    // water_probe.png: mask non-water pixels to black in BOTH water_probe.png and water_ref_planar.png.
    dispatch_water(0u);
    std::vector<uint8_t> water_probe_bgra;
    std::vector<float> water_probe_alpha;
    uint32_t wp_w = 0u;
    uint32_t wp_h = 0u;
    if (ReadTextureBgra8(device.Get(), ctx.Get(), water_out_tex.Get(), true, &water_probe_bgra, &wp_w, &wp_h,
                         &water_probe_alpha)) {
      const uint32_t depth_bpp = DxgiBytesPerPixel(static_cast<DXGI_FORMAT>(water_depth_bin.dxgi_format));
      uint64_t water_pixels = 0u;
      for (uint32_t y = 0u; y < wp_h; ++y) {
        for (uint32_t x = 0u; x < wp_w; ++x) {
          const size_t idx = static_cast<size_t>(y) * wp_w + x;
          bool is_sky_depth = false;
          if (water_depth_bin.valid() && depth_bpp >= 4u && x < water_depth_bin.w && y < water_depth_bin.h) {
            float d = 0.0f;
            std::memcpy(&d, water_depth_bin.pixels.data() + (static_cast<size_t>(y) * water_depth_bin.w + x) * depth_bpp,
                        4u);
            is_sky_depth = (manifest.depth_inverted != 0u) ? (d <= 0.0f) : (d >= 1.0f);
          }
          const bool mask_out = is_sky_depth || (water_probe_alpha[idx] <= 0.0f);
          if (mask_out) {
            water_probe_bgra[idx * 4u + 0u] = 0u;
            water_probe_bgra[idx * 4u + 1u] = 0u;
            water_probe_bgra[idx * 4u + 2u] = 0u;
            water_probe_bgra[idx * 4u + 3u] = 255u;
            if (ref_planar_ok && ref_w == wp_w && ref_h == wp_h) {
              ref_planar_bgra[idx * 4u + 0u] = 0u;
              ref_planar_bgra[idx * 4u + 1u] = 0u;
              ref_planar_bgra[idx * 4u + 2u] = 0u;
              ref_planar_bgra[idx * 4u + 3u] = 255u;
            }
          } else {
            ++water_pixels;
          }
        }
      }
      water_probe_written = SavePngRgba8(opts.out_dir / "water_probe.png", wp_w, wp_h, water_probe_bgra);
      std::cout << std::format("water_probe.png: {} ({}x{}, water_pixels={}, miss_mode={})\n",
                               water_probe_written ? "written" : "FAILED", wp_w, wp_h, water_pixels,
                               static_cast<uint32_t>(refl_cb.miss[0]));
    } else {
      std::cout << "water_probe.png: FAILED (readback error)\n";
    }

    dispatch_water(kWrvViewWaterSource);
    const bool water_src_ok = SaveTexturePng(device.Get(), ctx.Get(), water_out_tex.Get(),
                                             opts.out_dir / "water_source.png", false);
    std::cout << std::format("water_source.png: {} ({}x{})\n", water_src_ok ? "written" : "FAILED", water_w, water_h);
  } else {
    std::cout << std::format(
        "water_probe.png: SKIPPED (water_w={} water_h={} water_depth_srv={} water_mrt0_srv={})\n", water_w, water_h,
        water_depth_srv ? "ok" : "null", water_mrt0_srv ? "ok" : "null");
    std::cout << "water_source.png: SKIPPED\n";
  }

  if (ref_planar_ok) {
    const bool ok = SavePngRgba8(opts.out_dir / "water_ref_planar.png", ref_w, ref_h, ref_planar_bgra);
    std::cout << std::format("water_ref_planar.png: {} ({}x{}, masked={})\n", ok ? "written" : "FAILED", ref_w, ref_h,
                             water_probe_written ? 1 : 0);
  }

  // Step 6: Clean 6-face equirectangular panoramas.
  D3D11_TEXTURE2D_DESC pano_desc = {
      .Width = kPanoWidth,
      .Height = kPanoHeight,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
  };
  ComPtr<ID3D11Texture2D> pano_tex;
  ComPtr<ID3D11UnorderedAccessView> pano_uav;
  device->CreateTexture2D(&pano_desc, nullptr, &pano_tex);
  device->CreateUnorderedAccessView(pano_tex.Get(), nullptr, &pano_uav);

  auto dispatch_pano = [&](uint32_t mode, const fs::path& out_path, bool tonemap) {
    const PanoCb pcb = {
        .width = kPanoWidth,
        .height = kPanoHeight,
        .probe_res = probe_res,
        .mode = mode,
        .probe_range = probe_range,
        .exposure = 1.0f,
    };
    auto cb_pcb = CreateConstantBuffer(device.Get(), &pcb, sizeof(pcb));
    ID3D11ShaderResourceView* srvs[2] = {probe_srv.Get(), probe_colour_srv.Get()};
    ctx->CSSetShader(pano_cs.Get(), nullptr, 0u);
    ctx->CSSetConstantBuffers(0u, 1u, cb_pcb.GetAddressOf());
    ctx->CSSetShaderResources(0u, 2u, srvs);
    ctx->CSSetUnorderedAccessViews(0u, 1u, pano_uav.GetAddressOf(), nullptr);
    ctx->Dispatch((kPanoWidth + 7u) / 8u, (kPanoHeight + 7u) / 8u, 1u);
    ID3D11ShaderResourceView* null_srvs[2] = {};
    ID3D11UnorderedAccessView* null_uav = nullptr;
    ctx->CSSetShaderResources(0u, 2u, null_srvs);
    ctx->CSSetUnorderedAccessViews(0u, 1u, &null_uav, nullptr);
    SaveTexturePng(device.Get(), ctx.Get(), pano_tex.Get(), out_path, tonemap);
  };
  dispatch_pano(0u, opts.out_dir / "probe_panorama_clean.png", false);
  dispatch_pano(1u, opts.out_dir / "probe_colour_clean.png", true);

  // Step 7: Probe fill % + optional --audit-rect ray->draw_id report.
  uint64_t filled_texels = 0u;
  const uint64_t total_texels = static_cast<uint64_t>(probe_res) * probe_res * kProbeFaces;
  {
    D3D11_TEXTURE2D_DESC st_desc = probe_u32_desc;
    st_desc.Usage = D3D11_USAGE_STAGING;
    st_desc.BindFlags = 0u;
    st_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (SUCCEEDED(device->CreateTexture2D(&st_desc, nullptr, &staging))) {
      ctx->CopyResource(staging.Get(), probe_tex.Get());
      for (uint32_t s = 0u; s < kProbeFaces; ++s) {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(ctx->Map(staging.Get(), s, D3D11_MAP_READ, 0u, &mapped))) continue;
        for (uint32_t y = 0u; y < probe_res; ++y) {
          const uint32_t* row =
              reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch);
          for (uint32_t x = 0u; x < probe_res; ++x) {
            if (row[x] != 0xFFFFFFFFu) ++filled_texels;
          }
        }
        ctx->Unmap(staging.Get(), s);
      }
    }
  }
  const double fill_pct = (total_texels > 0u) ? (100.0 * static_cast<double>(filled_texels) / total_texels) : 0.0;

  std::ofstream audit(opts.out_dir / "probe_audit.txt");
  audit << std::format("scene={}\n", opts.scene_dir.string());
  audit << std::format("game={}\n", manifest.game);
  audit << std::format("total_vertices={}\n", total_vertices);
  audit << std::format("total_triangles={}\n", total_triangles);
  audit << std::format("total_draws={}\n", draws.size());
  audit << std::format("camera_draws={}\n", camera_draws);
  audit << std::format("shadow_draws={}\n", shadow_draws);
  audit << std::format("probe_res={}\n", probe_res);
  audit << std::format("probe_range={:.3f}\n", probe_range);
  audit << std::format("probe_filled_texels={}/{}\n", filled_texels, total_texels);
  audit << std::format("probe_fill_pct={:.2f}%\n", fill_pct);
  audit << std::format("water_plane_y={:.4f} (detected={})\n", water_y, found_water_y ? 1 : 0);

  if (opts.has_audit_rect && water_w > 0u && water_h > 0u && water_depth_srv && water_mrt0_srv) {
    uint32_t max_draw_id = 1u;
    std::unordered_map<uint32_t, const DrawRecord*> draw_by_id;
    for (const auto& d : draws) {
      max_draw_id = std::max(max_draw_id, d.id + 1u);
      draw_by_id[d.id] = &d;
    }
    const fs::path audit_hlsl_path = opts.shaders_dir / "_wrv_sandbox_audit_tmp.hlsl";
    std::string audit_src = std::string("#include \"") + (opts.shaders_dir / "wrv_common.hlsli").string()
        + "\"\n";
    // Compile directly from string with include search anchored at shaders_dir by writing temp file there.
    (void)audit_src;
    ComPtr<ID3DBlob> audit_blob;
    {
      ComPtr<ID3DBlob> errors;
      // Use a small custom ID3DInclude pointing to shaders_dir.
      struct ShaderInclude final : ID3DInclude {
        fs::path base;
        std::vector<std::vector<uint8_t>> allocations;
        HRESULT STDMETHODCALLTYPE Open(D3D_INCLUDE_TYPE, LPCSTR filename, LPCVOID, LPCVOID* ppData,
                                       UINT* pBytes) override {
          const fs::path candidate = base / filename;
          std::vector<uint8_t> bytes;
          if (!ReadFileBytes(candidate, &bytes)) return E_FAIL;
          *pBytes = static_cast<UINT>(bytes.size());
          allocations.push_back(std::move(bytes));
          *ppData = allocations.back().data();
          return S_OK;
        }
        HRESULT STDMETHODCALLTYPE Close(LPCVOID) override { return S_OK; }
      } include_handler;
      include_handler.base = opts.shaders_dir;
      const HRESULT ahr = D3DCompile(kAuditSourcePrefix, std::strlen(kAuditSourcePrefix), "audit.hlsl", nullptr,
                                     &include_handler, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u,
                                     &audit_blob, &errors);
      if (FAILED(ahr) && errors) {
        std::cerr << "Audit CS compile failed: " << static_cast<const char*>(errors->GetBufferPointer()) << "\n";
      }
    }
    if (audit_blob) {
      ComPtr<ID3D11ComputeShader> audit_cs;
      device->CreateComputeShader(audit_blob->GetBufferPointer(), audit_blob->GetBufferSize(), nullptr, &audit_cs);

      const UINT buf_bytes = max_draw_id * 4u;
      D3D11_BUFFER_DESC cnt_desc = {
          .ByteWidth = buf_bytes,
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
          .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,
      };
      ComPtr<ID3D11Buffer> cnt_buf;
      ComPtr<ID3D11UnorderedAccessView> cnt_uav;
      device->CreateBuffer(&cnt_desc, nullptr, &cnt_buf);
      D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {
          .Format = DXGI_FORMAT_R32_TYPELESS,
          .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
          .Buffer = {.FirstElement = 0u, .NumElements = max_draw_id, .Flags = D3D11_BUFFER_UAV_FLAG_RAW},
      };
      device->CreateUnorderedAccessView(cnt_buf.Get(), &uav_desc, &cnt_uav);
      const UINT zero4[4] = {};
      ctx->ClearUnorderedAccessViewUint(cnt_uav.Get(), zero4);

      const AuditCb acb = {
          .water_w = water_w,
          .water_h = water_h,
          .x0 = opts.audit_x0,
          .y0 = opts.audit_y0,
          .x1 = opts.audit_x1,
          .y1 = opts.audit_y1,
          .max_draw_id = max_draw_id,
      };
      auto cb_acb = CreateConstantBuffer(device.Get(), &acb, sizeof(acb));
      ID3D11ShaderResourceView* srvs[4] = {water_depth_srv.Get(), water_mrt0_srv.Get(), probe_srv.Get(),
                                           probe_draw_id_srv.Get()};
      ctx->CSSetShader(audit_cs.Get(), nullptr, 0u);
      ctx->CSSetConstantBuffers(0u, 1u, cb_scene.GetAddressOf());
      ctx->CSSetConstantBuffers(1u, 1u, cb_acb.GetAddressOf());
      ctx->CSSetConstantBuffers(9u, 1u, cb_probe.GetAddressOf());
      ctx->CSSetShaderResources(0u, 4u, srvs);
      ctx->CSSetUnorderedAccessViews(0u, 1u, cnt_uav.GetAddressOf(), nullptr);
      ctx->Dispatch((water_w + 7u) / 8u, (water_h + 7u) / 8u, 1u);

      D3D11_BUFFER_DESC st_desc = {.ByteWidth = buf_bytes,
                                   .Usage = D3D11_USAGE_STAGING,
                                   .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
      ComPtr<ID3D11Buffer> st_buf;
      if (SUCCEEDED(device->CreateBuffer(&st_desc, nullptr, &st_buf))) {
        ctx->CopyResource(st_buf.Get(), cnt_buf.Get());
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (SUCCEEDED(ctx->Map(st_buf.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
          const uint32_t* counts = static_cast<const uint32_t*>(mapped.pData);
          std::vector<std::pair<uint32_t, uint32_t>> hits;
          for (uint32_t id = 0u; id < max_draw_id; ++id) {
            if (counts[id] > 0u) hits.push_back({counts[id], id});
          }
          std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
          audit << std::format("\naudit_rect=({},{},{},{})\n", opts.audit_x0, opts.audit_y0, opts.audit_x1,
                               opts.audit_y1);
          std::cout << std::format("Audit rect ({},{},{},{}) top draw hits:\n", opts.audit_x0, opts.audit_y0,
                                   opts.audit_x1, opts.audit_y1);
          const size_t limit = std::min<size_t>(hits.size(), 25u);
          for (size_t i = 0u; i < limit; ++i) {
            const auto [count, id] = hits[i];
            const auto it = draw_by_id.find(id);
            if (it == draw_by_id.end()) continue;
            const DrawRecord& d = *it->second;
            const std::string line = std::format(
                "  hits={} id={} shadow={} foliage={} vs_hash={} ps_hash={} tex_id={} vertex_count={}\n", count, d.id,
                d.shadow, d.foliage, d.vs_hash, d.ps_hash, d.tex_id, d.vertex_count);
            audit << line;
            std::cout << line;
          }
          ctx->Unmap(st_buf.Get(), 0u);
        }
      }
    }
    (void)audit_hlsl_path;
  }

  std::cout << std::format("Done. draws={} tris={} probe_fill={:.2f}% out={}\n", draws.size(), total_triangles,
                           fill_pct, opts.out_dir.string());
  CoUninitialize();
  return 0;
}
