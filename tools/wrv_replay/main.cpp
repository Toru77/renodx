// Standalone 1:1 D3D11 frame replayer for wrv_frame_format.hpp captures.
//
// Reconstructs all D3D11 shaders, input layouts, resources, views, state
// objects, constant buffers, and dynamic vertex/index data, executes every
// command in commands.bin in exact order, and writes PNG outputs via WIC.

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d11shader.h>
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
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "../../src/games/falcomengine-plus/customshaders/wrv/wrv_frame_format.hpp"
#include "wrv_live_harness.hpp"

bool IsColourOverlayFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_B5G6R5_UNORM:
    case DXGI_FORMAT_B5G5R5A1_UNORM:
    case DXGI_FORMAT_B4G4R4A4_UNORM:
      return true;
    default:
      return false;
  }
}

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

using namespace wrv_frame;

constexpr uint32_t kMaxCbBytes = 65536u;
constexpr uint32_t kLightingPsCrc = 0xCA3D8596u;
constexpr uint32_t kWaterSsrPsCrc = 0x17F931DEu;
constexpr uint32_t kBillboardPsCrc = 0x82E510D8u;
constexpr uint32_t kGlassPsCrc = 0xDAA57EA7u;
constexpr uint32_t kProbeRes = 512u;
constexpr uint32_t kProbeMips = 10u;
constexpr float kProbeRange = 1024.0f;
constexpr uint32_t kWrvLampCapacity = 256u;

struct WrvCachedLamp {
  float pos_radius[4];
  float color_attenuation[4];
  float spot_dir_angle[4];
  float params[4];
};
static_assert(sizeof(WrvCachedLamp) == 64u, "WrvCachedLamp must be 64 bytes");

struct LightParamCpu {
  float pos[3];
  float radius;
  float color[3];
  float radius_inv;
  float chara_color[3];
  float attenuation;
  float vec[3];
  float spot_angle_inv;
  float attenuation_angle;
  float specular_intensity;
  float specular_glossiness;
  float scatter_anisotropy;
  float scatter_color[3];
  float scatter_density;
  float translucency;
  int32_t shadowmap_index;
  float scatter_offset;
  float user_param;
};
static_assert(sizeof(LightParamCpu) == 112u, "LightParamCpu must be 112 bytes");

struct WrvProbeCb {
  float front_centre[4];
  float back_centre[4];
  float params[4];
  float trace[4];
  float extra_centres[4][4];
  uint32_t multi[4];
};

struct WrvClipmapCb {
  int32_t cascade_origin[8][4];
  float cascade_voxel_size[8][4];
  uint32_t grid_dim[4];
  uint32_t frame_index;
  uint32_t lamp_count;
  uint32_t voxel_octants_mask;
  float cascade_blend_width;
  float camera_pos[4];
  uint32_t internal_depth_w;
  uint32_t internal_depth_h;
  float sun_shadow[2];
  float sun_dir[4];
  float sun_color[4];
  float relight_scale[4];
};

struct WrvPassCb {
  uint32_t pass_state[4];
  int32_t clear_min[4];
  int32_t clear_extent[4];
  uint32_t pass_flags[4];
  uint32_t trace_state[4];
  float ao_params[4];
  float micro_params[4];
};

struct WrvReflectionCb {
  uint32_t dims[4];
  uint32_t flags[4];
  float miss[4];
  float denoise[4];
  float rough[4];
  float trace[4];
  float apply[4];
  float fallback[4];
  uint32_t ssr[4];
  float ssr_fade[4];
  float ssr_hit[4];
  uint32_t ssr_flags[4];
  float denoiser[4];
  float variance[4];
  float cache[4];
  uint32_t world_cache[4];
};

inline constexpr const char kWrvProbeCameraGsSource[] = R"hlsl(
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

struct WrvVoxelInput
{
  float4 position : SV_Position;
};

struct WrvProbeOutput
{
  float4 position : SV_Position;
  nointerpolation uint face : TEXCOORD0;
  float3 world : TEXCOORD1;
  float3 normal : TEXCOORD2;
  float4 uv : TEXCOORD3;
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

void EmitProbeFace(float3 world[3], float4 uv[3], bool has_uv, uint face, inout TriangleStream<WrvProbeOutput> stream)
{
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
  if (dot(normal, centre.xyz - (world[0] + world[1] + world[2]) * (1.0 / 3.0)) < 0.0)
  {
    normal = -normal;
  }

  const float near_plane = 0.05;
  const float far_plane = max(range, near_plane + 0.1);
  const float depth_scale = far_plane / (far_plane - near_plane);

  float4 clip[3];
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    const float3 offset = world[corner] - centre.xyz;
    const float depth = dot(offset, kWrvProbeFaceForward[face]);
    const float z = (depth - near_plane) * depth_scale + (has_uv ? 0.0 : 0.002 * max(depth, 0.0));
    clip[corner] = float4(dot(offset, kWrvProbeFaceU[face]), -dot(offset, kWrvProbeFaceV[face]), z, depth);
  }
  if (clip[0].w <= 0.0 && clip[1].w <= 0.0 && clip[2].w <= 0.0) return;
  if ((clip[0].x > clip[0].w && clip[1].x > clip[1].w && clip[2].x > clip[2].w)
      || (-clip[0].x > clip[0].w && -clip[1].x > clip[1].w && -clip[2].x > clip[2].w)
      || (clip[0].y > clip[0].w && clip[1].y > clip[1].w && clip[2].y > clip[2].w)
      || (-clip[0].y > clip[0].w && -clip[1].y > clip[1].w && -clip[2].y > clip[2].w))
  {
    return;
  }

  WrvProbeOutput output;
  output.face = face;
  output.normal = normal;
  output.has_uv = has_uv ? 1.0 : 0.0;
  output.rt_index = face;
  [unroll]
  for (uint emit_corner = 0u; emit_corner < 3u; ++emit_corner)
  {
    output.position = clip[emit_corner];
    output.world = world[emit_corner];
    output.uv = uv[emit_corner];
    stream.Append(output);
  }
  stream.RestartStrip();
}

[instance(6)]
[maxvertexcount(3)]
void WrvProbeCameraGS(triangle WrvVoxelInput input[3], uint instance : SV_GSInstanceID,
                      inout TriangleStream<WrvProbeOutput> stream)
{
  float4 clip[3] = {input[0].position, input[1].position, input[2].position};
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)};
  float4 uv[3] = {float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0)};
  if (!WrvCameraWorldTriangle(clip, world)) return;
  EmitProbeFace(world, uv, false, instance, stream);
}

struct WrvProbeUvReg1Input { float4 position : SV_Position; float4 uv : TEXCOORD0; };
struct WrvProbeUvReg2Input { float4 position : SV_Position; float4 p1 : PAD0; float4 uv : TEXCOORD0; };
struct WrvProbeUvReg3Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 uv : TEXCOORD0; };
struct WrvProbeUvReg4Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 p3 : PAD2; float4 uv : TEXCOORD0; };
struct WrvProbeUvReg5Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 p3 : PAD2; float4 p4 : PAD3; float4 uv : TEXCOORD0; };
struct WrvProbeUvReg6Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 p3 : PAD2; float4 p4 : PAD3; float4 p5 : PAD4; float4 uv : TEXCOORD0; };

#define WRV_PROBE_CAMERA_UV_GS(NAME, INPUT_TYPE, UV_EXPR) \
[instance(6)] \
[maxvertexcount(3)] \
void NAME(triangle INPUT_TYPE input[3], uint instance : SV_GSInstanceID, \
          inout TriangleStream<WrvProbeOutput> stream) \
{ \
  const float zero = step(1e30, wrv_probe_params.x); \
  float4 clip[3] = {input[0].position, input[1].position, input[2].position}; \
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)}; \
  float4 uv[3] = {UV_EXPR(0), UV_EXPR(1), UV_EXPR(2)}; \
  if (!WrvCameraWorldTriangle(clip, world)) return; \
  EmitProbeFace(world, uv, true, instance, stream); \
}

#define WRV_PROBE_UV1(c) (input[c].uv)
#define WRV_PROBE_UV2(c) (input[c].uv + input[c].p1 * zero)
#define WRV_PROBE_UV3(c) (input[c].uv + (input[c].p1 + input[c].p2) * zero)
#define WRV_PROBE_UV4(c) (input[c].uv + (input[c].p1 + input[c].p2 + input[c].p3) * zero)
#define WRV_PROBE_UV5(c) (input[c].uv + (input[c].p1 + input[c].p2 + input[c].p3 + input[c].p4) * zero)
#define WRV_PROBE_UV6(c) (input[c].uv + (input[c].p1 + input[c].p2 + input[c].p3 + input[c].p4 + input[c].p5) * zero)

WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg1GS, WrvProbeUvReg1Input, WRV_PROBE_UV1)
WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg2GS, WrvProbeUvReg2Input, WRV_PROBE_UV2)
WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg3GS, WrvProbeUvReg3Input, WRV_PROBE_UV3)
WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg4GS, WrvProbeUvReg4Input, WRV_PROBE_UV4)
WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg5GS, WrvProbeUvReg5Input, WRV_PROBE_UV5)
WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg6GS, WrvProbeUvReg6Input, WRV_PROBE_UV6)
)hlsl";

uint32_t ComputeCrc32(const uint8_t* data, size_t size) {
  static constexpr auto kTable = []() constexpr {
    std::array<uint32_t, 256> t = {};
    for (uint32_t i = 0u; i < 256u; ++i) {
      uint32_t c = i;
      for (uint32_t b = 0u; b < 8u; ++b) {
        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
      }
      t[i] = c;
    }
    return t;
  }();
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0u; i < size; ++i) {
    crc = kTable[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8u);
  }
  return crc ^ 0xFFFFFFFFu;
}

struct CliOptions {
  fs::path frame_dir;
  fs::path sequence_dir;
  uint32_t seq_frames_per_key = 6u;
  fs::path out_dir;
  fs::path wrv_shaders_dir;
  bool wrv_forward_glass = false;
  bool wrv_remote_probe = false;
  bool wrv_planar_ref = false;
  float wrv_planar_ref_y = 0.0f;
  uint32_t wrv_live_frames = 0u;
  bool wrv_live_move = false;
  float wrv_live_roughness = -1.0f;
  bool keep_billboard = false;
  bool list_passes = false;
  bool has_dump_draw = false;
  uint32_t dump_draw = 0u;
  bool has_max_cmd = false;
  uint32_t max_cmd = std::numeric_limits<uint32_t>::max();
  bool show_help = false;
};

struct Manifest {
  uint32_t version = 0u;
  std::string game;
  uint32_t swapchain_w = 0u;
  uint32_t swapchain_h = 0u;
  uint32_t swapchain_fmt = 0u;
  int32_t backbuffer_res_id = kInvalidId;
  uint32_t command_count = 0u;
};

struct ShaderEntry {
  uint32_t id = 0u;
  uint32_t crc32 = 0u;
  ShaderStage stage = ShaderStage::VS;
  bool has_forward_u7 = false;
  bool has_tex1 = false;
  int32_t texcoord0_reg = -1;
  int32_t scene_cb_slot = -1;
  std::vector<uint8_t> dxbc;
  ComPtr<ID3D11VertexShader> vs;
  ComPtr<ID3D11PixelShader> ps;
  ComPtr<ID3D11GeometryShader> gs;
  ComPtr<ID3D11ComputeShader> cs;
};

struct ResourceEntry {
  ResourceMeta meta = {};
  ComPtr<ID3D11Resource> resource;
  ComPtr<ID3D11Buffer> buffer;
  ComPtr<ID3D11Texture1D> tex1d;
  ComPtr<ID3D11Texture2D> tex2d;
  ComPtr<ID3D11Texture3D> tex3d;
};

struct ViewEntry {
  ViewRecord record = {};
  ComPtr<ID3D11ShaderResourceView> srv;
  ComPtr<ID3D11RenderTargetView> rtv;
  ComPtr<ID3D11DepthStencilView> dsv;
  ComPtr<ID3D11UnorderedAccessView> uav;
};

struct SubresourceChunk {
  SubresourceChunkHeader header = {};
  size_t data_offset = 0u;
};

struct PassSummary {
  uint32_t pass_index = 0u;
  uint32_t first_draw = 0u;
  uint32_t last_draw = 0u;
  uint32_t draw_count = 0u;
  int32_t rtv0_id = kInvalidId;
  int32_t dsv_id = kInvalidId;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t format = 0u;
};

struct PairHash {
  size_t operator()(const std::pair<int32_t, int32_t>& p) const noexcept {
    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(p.first)) << 32u) |
                         static_cast<uint32_t>(p.second);
    return std::hash<uint64_t>{}(key);
  }
};

struct DynamicBuffer {
  ComPtr<ID3D11Buffer> buffer;
  uint32_t capacity = 0u;
  UINT bind_flag = 0u;
};

std::string Trim(std::string_view sv) {
  size_t start = 0u;
  while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
    ++start;
  }
  size_t end = sv.size();
  while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1u]))) {
    --end;
  }
  return std::string(sv.substr(start, end - start));
}

std::string ToLower(std::string s) {
  for (char& ch : s) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return s;
}

bool ReadBinaryFile(const fs::path& path, std::vector<uint8_t>* out) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) return false;
  const std::streamsize size = file.tellg();
  if (size < 0) return false;
  file.seekg(0, std::ios::beg);
  out->resize(static_cast<size_t>(size));
  if (size > 0 && !file.read(reinterpret_cast<char*>(out->data()), size)) {
    out->clear();
    return false;
  }
  return true;
}

bool ParseUint32(std::string_view sv, uint32_t* out) {
  const std::string s = Trim(sv);
  if (s.empty()) return false;
  char* end = nullptr;
  const unsigned long val = std::strtoul(s.c_str(), &end, 0);
  if (end == s.c_str() || *end != '\0') return false;
  *out = static_cast<uint32_t>(val);
  return true;
}

bool ParseInt32(std::string_view sv, int32_t* out) {
  const std::string s = Trim(sv);
  if (s.empty()) return false;
  char* end = nullptr;
  const long val = std::strtol(s.c_str(), &end, 0);
  if (end == s.c_str() || *end != '\0') return false;
  *out = static_cast<int32_t>(val);
  return true;
}

void PrintUsage() {
  std::cout
      << "Usage: wrv_replay.exe (--frame <wrv_frame_dir> | --sequence <wrv_seq_dir>) --out <out_dir> [options]\n"
      << "Options:\n"
      << "  --frame <dir>        Input WRV frame capture directory\n"
      << "  --sequence <dir>     Replay multi-keyframe wrv_seq directory through one persistent WRV backend\n"
      << "  --seq-frames-per-key <N> Frames to run per keyframe in --sequence mode (default: 6)\n"
      << "  --out <dir>          Output directory for replayed PNGs\n"
      << "  --wrv-shaders <dir>  Run WRV probe capture, colour, mips, and water trace from <dir>\n"
      << "  --wrv-forward-glass  Replay WRV forward glass trace/filter (auto-enabled with --wrv-shaders)\n"
      << "  --wrv-remote-probe   Compute remote probe target, capture 2nd cube, and re-run multi-probe trace\n"
      << "  --wrv-planar-ref <y> Render true planar reflection ground truth across horizontal plane Y=<y>\n"
      << "  --wrv-live-frames <N> Run N frames through the real unmodified falcom_wrv::backend\n"
      << "  --wrv-live-move      Simulate camera translation during the middle third of --wrv-live-frames\n"
      << "  --wrv-live-roughness <val> Override g_refl_forward_glass_roughness (default: addon default)\n"
      << "  --keep-billboard     Include distant billboard PS (0x82E510D8) during WRV probe capture\n"
      << "  --list-passes        Print RenderDoc-style pass summary table\n"
      << "  --dump-draw <index>  Save bound RTV0 of draw <index> to draw_<index>_rtv0.png\n"
      << "  --max-cmd <index>    Stop command execution after command <index> (inclusive)\n"
      << "  --help               Show this help message\n";
}

bool ParseCli(int argc, char** argv, CliOptions* out) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      out->show_help = true;
      return true;
    } else if (arg == "--list-passes") {
      out->list_passes = true;
    } else if (arg == "--wrv-forward-glass") {
      out->wrv_forward_glass = true;
    } else if (arg == "--wrv-remote-probe") {
      out->wrv_remote_probe = true;
    } else if (arg == "--wrv-planar-ref" && i + 1 < argc) {
      const std::string s = Trim(argv[++i]);
      char* end = nullptr;
      const float val = std::strtof(s.c_str(), &end);
      if (end == s.c_str() || *end != '\0' || !std::isfinite(val)) {
        std::cerr << "Invalid --wrv-planar-ref value\n";
        return false;
      }
      out->wrv_planar_ref = true;
      out->wrv_planar_ref_y = val;
    } else if (arg == "--wrv-live-frames" && i + 1 < argc) {
      uint32_t val = 0u;
      if (!ParseUint32(argv[++i], &val)) {
        std::cerr << "Invalid --wrv-live-frames value\n";
        return false;
      }
      out->wrv_live_frames = val;
    } else if (arg == "--wrv-live-move") {
      out->wrv_live_move = true;
    } else if (arg == "--wrv-live-roughness" && i + 1 < argc) {
      const std::string s = Trim(argv[++i]);
      char* end = nullptr;
      const float val = std::strtof(s.c_str(), &end);
      if (end == s.c_str() || *end != '\0' || !std::isfinite(val)) {
        std::cerr << "Invalid --wrv-live-roughness value\n";
        return false;
      }
      out->wrv_live_roughness = val;
    } else if (arg == "--keep-billboard") {
      out->keep_billboard = true;
    } else if (arg == "--frame" && i + 1 < argc) {
      out->frame_dir = argv[++i];
    } else if (arg == "--sequence" && i + 1 < argc) {
      out->sequence_dir = argv[++i];
    } else if (arg == "--seq-frames-per-key" && i + 1 < argc) {
      uint32_t val = 0u;
      if (!ParseUint32(argv[++i], &val) || val == 0u) {
        std::cerr << "Invalid --seq-frames-per-key value\n";
        return false;
      }
      out->seq_frames_per_key = val;
    } else if (arg == "--out" && i + 1 < argc) {
      out->out_dir = argv[++i];
    } else if (arg == "--wrv-shaders" && i + 1 < argc) {
      out->wrv_shaders_dir = argv[++i];
    } else if (arg == "--dump-draw" && i + 1 < argc) {
      uint32_t val = 0u;
      if (!ParseUint32(argv[++i], &val)) {
        std::cerr << "Invalid --dump-draw value\n";
        return false;
      }
      out->has_dump_draw = true;
      out->dump_draw = val;
    } else if (arg == "--max-cmd" && i + 1 < argc) {
      uint32_t val = 0u;
      if (!ParseUint32(argv[++i], &val)) {
        std::cerr << "Invalid --max-cmd value\n";
        return false;
      }
      out->has_max_cmd = true;
      out->max_cmd = val;
    } else {
      std::cerr << "Unknown or incomplete argument: " << arg << "\n";
      return false;
    }
  }
  if (!out->show_help && ((out->frame_dir.empty() && out->sequence_dir.empty()) || out->out_dir.empty())) {
    std::cerr << "Error: (--frame or --sequence) and --out are required.\n";
    return false;
  }
  return true;
}

bool LoadManifest(const fs::path& path, Manifest* out) {
  std::ifstream file(path);
  if (!file) {
    std::cerr << "Failed to open manifest: " << path.string() << "\n";
    return false;
  }
  std::string line;
  while (std::getline(file, line)) {
    const std::string trimmed = Trim(line);
    if (trimmed.empty() || trimmed[0] == '#') continue;
    const size_t eq = trimmed.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = ToLower(Trim(trimmed.substr(0u, eq)));
    const std::string val = Trim(trimmed.substr(eq + 1u));
    if (key == "version") {
      ParseUint32(val, &out->version);
    } else if (key == "game") {
      out->game = val;
    } else if (key == "swapchain_w") {
      ParseUint32(val, &out->swapchain_w);
    } else if (key == "swapchain_h") {
      ParseUint32(val, &out->swapchain_h);
    } else if (key == "swapchain_fmt") {
      ParseUint32(val, &out->swapchain_fmt);
    } else if (key == "backbuffer_res_id") {
      ParseInt32(val, &out->backbuffer_res_id);
    } else if (key == "command_count") {
      ParseUint32(val, &out->command_count);
    }
  }
  return true;
}

const char* DxgiFormatName(uint32_t fmt) {
  switch (static_cast<DXGI_FORMAT>(fmt)) {
    case DXGI_FORMAT_UNKNOWN: return "UNKNOWN";
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return "R32G32B32A32_FLOAT";
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return "R16G16B16A16_FLOAT";
    case DXGI_FORMAT_R16G16B16A16_UNORM: return "R16G16B16A16_UNORM";
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return "R16G16B16A16_TYPELESS";
    case DXGI_FORMAT_R10G10B10A2_UNORM: return "R10G10B10A2_UNORM";
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return "R10G10B10A2_TYPELESS";
    case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10_FLOAT";
    case DXGI_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "R8G8B8A8_UNORM_SRGB";
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return "R8G8B8A8_TYPELESS";
    case DXGI_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "B8G8R8A8_UNORM_SRGB";
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return "B8G8R8A8_TYPELESS";
    case DXGI_FORMAT_R32_FLOAT: return "R32_FLOAT";
    case DXGI_FORMAT_R32_TYPELESS: return "R32_TYPELESS";
    case DXGI_FORMAT_D32_FLOAT: return "D32_FLOAT";
    case DXGI_FORMAT_D24_UNORM_S8_UINT: return "D24_UNORM_S8_UINT";
    case DXGI_FORMAT_R24G8_TYPELESS: return "R24G8_TYPELESS";
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return "D32_FLOAT_S8X24_UINT";
    case DXGI_FORMAT_R32G8X24_TYPELESS: return "R32G8X24_TYPELESS";
    case DXGI_FORMAT_R16_FLOAT: return "R16_FLOAT";
    case DXGI_FORMAT_R16_UNORM: return "R16_UNORM";
    case DXGI_FORMAT_D16_UNORM: return "D16_UNORM";
    case DXGI_FORMAT_R8_UNORM: return "R8_UNORM";
    case DXGI_FORMAT_R8G8_UNORM: return "R8G8_UNORM";
    case DXGI_FORMAT_R16G16_FLOAT: return "R16G16_FLOAT";
    case DXGI_FORMAT_BC1_UNORM: return "BC1_UNORM";
    case DXGI_FORMAT_BC1_UNORM_SRGB: return "BC1_UNORM_SRGB";
    case DXGI_FORMAT_BC3_UNORM: return "BC3_UNORM";
    case DXGI_FORMAT_BC3_UNORM_SRGB: return "BC3_UNORM_SRGB";
    case DXGI_FORMAT_BC4_UNORM: return "BC4_UNORM";
    case DXGI_FORMAT_BC5_UNORM: return "BC5_UNORM";
    case DXGI_FORMAT_BC7_UNORM: return "BC7_UNORM";
    case DXGI_FORMAT_BC7_UNORM_SRGB: return "BC7_UNORM_SRGB";
    default: return "FMT";
  }
}

uint32_t DxgiBytesPerPixel(DXGI_FORMAT fmt) {
  switch (fmt) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
      return 16u;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R32G32_FLOAT:
      return 8u;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R16G16_FLOAT:
      return 4u;
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R8G8_UNORM:
      return 2u;
    case DXGI_FORMAT_R8_UNORM:
      return 1u;
    default:
      return 0u;
  }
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
      uint32_t m = mant;
      int32_t e = -1;
      do {
        ++e;
        m <<= 1u;
      } while ((m & 0x0400u) == 0u);
      m &= 0x03FFu;
      f_bits = sign | (static_cast<uint32_t>(127 - 15 - e) << 23u) | (m << 13u);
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

uint16_t FloatToHalf(float f) {
  uint32_t f_bits = 0u;
  std::memcpy(&f_bits, &f, sizeof(f_bits));
  const uint32_t sign = (f_bits >> 16u) & 0x8000u;
  const int32_t exp = static_cast<int32_t>((f_bits >> 23u) & 0xFFu) - 127 + 15;
  uint32_t mant = f_bits & 0x007FFFFFu;
  if (exp <= 0) {
    if (exp < -10) return static_cast<uint16_t>(sign);
    mant = (mant | 0x00800000u) >> (1 - exp);
    return static_cast<uint16_t>(sign | ((mant + 0x00001000u) >> 13u));
  }
  if (exp >= 31) {
    return static_cast<uint16_t>(sign | 0x7C00u | (mant ? 0x0200u : 0u));
  }
  const uint32_t rounded = (mant + 0x00001000u) >> 13u;
  if (rounded >= 1024u) {
    return static_cast<uint16_t>(sign | ((static_cast<uint32_t>(exp + 1)) << 10u));
  }
  return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10u) | rounded);
}

float DecodeFloat11(uint32_t bits) {
  const uint32_t exp = (bits >> 6u) & 0x1Fu;
  const uint32_t mant = bits & 0x3Fu;
  if (exp == 0u) {
    return (mant == 0u) ? 0.0f : std::ldexp(static_cast<float>(mant), -20);
  }
  if (exp == 31u) {
    return std::numeric_limits<float>::infinity();
  }
  return std::ldexp(1.0f + static_cast<float>(mant) / 64.0f, static_cast<int>(exp) - 15);
}

float DecodeFloat10(uint32_t bits) {
  const uint32_t exp = (bits >> 5u) & 0x1Fu;
  const uint32_t mant = bits & 0x1Fu;
  if (exp == 0u) {
    return (mant == 0u) ? 0.0f : std::ldexp(static_cast<float>(mant), -19);
  }
  if (exp == 31u) {
    return std::numeric_limits<float>::infinity();
  }
  return std::ldexp(1.0f + static_cast<float>(mant) / 32.0f, static_cast<int>(exp) - 15);
}

uint8_t ClampUnorm8(float v) {
  if (!std::isfinite(v) || v <= 0.0f) return 0u;
  if (v >= 1.0f) return 255u;
  return static_cast<uint8_t>(std::lround(v * 255.0f));
}

uint8_t LinearToSrgb8Clamp(float v) {
  if (!std::isfinite(v) || v <= 0.0f) return 0u;
  const float c = std::min(v, 1.0f);
  return ClampUnorm8(std::pow(c, 1.0f / 2.2f));
}

bool SavePngBgra8(const fs::path& path, uint32_t width, uint32_t height, const std::vector<uint8_t>& bgra_pixels) {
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

bool ConvertPixelsToBgra8(const uint8_t* src, size_t src_row_pitch, uint32_t width, uint32_t height,
                          DXGI_FORMAT fmt, std::vector<uint8_t>* out_bgra) {
  const uint32_t bpp = DxgiBytesPerPixel(fmt);
  if (bpp == 0u || width == 0u || height == 0u) {
    std::cerr << "Unsupported format for PNG conversion: " << DxgiFormatName(static_cast<uint32_t>(fmt))
              << " (" << static_cast<uint32_t>(fmt) << ")\n";
    return false;
  }
  out_bgra->assign(static_cast<size_t>(width) * height * 4u, 0u);
  for (uint32_t y = 0u; y < height; ++y) {
    const uint8_t* srow = src + static_cast<size_t>(y) * src_row_pitch;
    uint8_t* drow = out_bgra->data() + static_cast<size_t>(y) * width * 4u;
    for (uint32_t x = 0u; x < width; ++x) {
      uint8_t r = 0u;
      uint8_t g = 0u;
      uint8_t b = 0u;
      uint8_t a = 255u;
      switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: {
          const uint8_t* px = srow + x * 4u;
          r = px[0];
          g = px[1];
          b = px[2];
          a = 255u;
          break;
        }
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: {
          const uint8_t* px = srow + x * 4u;
          b = px[0];
          g = px[1];
          r = px[2];
          a = 255u;
          break;
        }
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: {
          uint32_t v = 0u;
          std::memcpy(&v, srow + x * 4u, 4u);
          r = ClampUnorm8(static_cast<float>(v & 0x3FFu) / 1023.0f);
          g = ClampUnorm8(static_cast<float>((v >> 10u) & 0x3FFu) / 1023.0f);
          b = ClampUnorm8(static_cast<float>((v >> 20u) & 0x3FFu) / 1023.0f);
          a = 255u;
          break;
        }
        case DXGI_FORMAT_R11G11B10_FLOAT: {
          uint32_t v = 0u;
          std::memcpy(&v, srow + x * 4u, 4u);
          r = LinearToSrgb8Clamp(DecodeFloat11(v & 0x7FFu));
          g = LinearToSrgb8Clamp(DecodeFloat11((v >> 11u) & 0x7FFu));
          b = LinearToSrgb8Clamp(DecodeFloat10((v >> 22u) & 0x3FFu));
          a = 255u;
          break;
        }
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: {
          const uint16_t* px = reinterpret_cast<const uint16_t*>(srow) + x * 4u;
          r = LinearToSrgb8Clamp(HalfToFloat(px[0]));
          g = LinearToSrgb8Clamp(HalfToFloat(px[1]));
          b = LinearToSrgb8Clamp(HalfToFloat(px[2]));
          a = 255u;
          break;
        }
        case DXGI_FORMAT_R16G16B16A16_UNORM: {
          const uint16_t* px = reinterpret_cast<const uint16_t*>(srow) + x * 4u;
          r = ClampUnorm8(static_cast<float>(px[0]) / 65535.0f);
          g = ClampUnorm8(static_cast<float>(px[1]) / 65535.0f);
          b = ClampUnorm8(static_cast<float>(px[2]) / 65535.0f);
          a = 255u;
          break;
        }
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: {
          const float* px = reinterpret_cast<const float*>(srow) + x * 4u;
          r = LinearToSrgb8Clamp(px[0]);
          g = LinearToSrgb8Clamp(px[1]);
          b = LinearToSrgb8Clamp(px[2]);
          a = 255u;
          break;
        }
        case DXGI_FORMAT_R32_FLOAT: {
          const float* px = reinterpret_cast<const float*>(srow) + x;
          const uint8_t v = ClampUnorm8(px[0]);
          r = g = b = v;
          break;
        }
        case DXGI_FORMAT_R16_FLOAT: {
          const uint16_t* px = reinterpret_cast<const uint16_t*>(srow) + x;
          const uint8_t v = ClampUnorm8(HalfToFloat(px[0]));
          r = g = b = v;
          break;
        }
        case DXGI_FORMAT_R8_UNORM: {
          r = g = b = srow[x];
          break;
        }
        default:
          return false;
      }
      drow[x * 4u + 0u] = b;
      drow[x * 4u + 1u] = g;
      drow[x * 4u + 2u] = r;
      drow[x * 4u + 3u] = a;
    }
  }
  return true;
}

bool SaveTexture2DPng(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, UINT subresource,
                      const fs::path& path, DXGI_FORMAT view_fmt_override = DXGI_FORMAT_UNKNOWN) {
  if (!tex) return false;
  D3D11_TEXTURE2D_DESC desc = {};
  tex->GetDesc(&desc);
  DXGI_FORMAT fmt = (view_fmt_override != DXGI_FORMAT_UNKNOWN) ? view_fmt_override : desc.Format;
  if (fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS) fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
  if (fmt == DXGI_FORMAT_B8G8R8A8_TYPELESS) fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
  if (fmt == DXGI_FORMAT_R10G10B10A2_TYPELESS) fmt = DXGI_FORMAT_R10G10B10A2_UNORM;
  if (fmt == DXGI_FORMAT_R16G16B16A16_TYPELESS) fmt = DXGI_FORMAT_R16G16B16A16_FLOAT;

  ComPtr<ID3D11Texture2D> resolved;
  ID3D11Texture2D* src_tex = tex;
  UINT src_sub = subresource;
  if (desc.SampleDesc.Count > 1u) {
    D3D11_TEXTURE2D_DESC rdesc = desc;
    rdesc.SampleDesc.Count = 1u;
    rdesc.SampleDesc.Quality = 0u;
    rdesc.Usage = D3D11_USAGE_DEFAULT;
    rdesc.BindFlags = 0u;
    rdesc.CPUAccessFlags = 0u;
    rdesc.MiscFlags = 0u;
    rdesc.MipLevels = 1u;
    rdesc.ArraySize = 1u;
    rdesc.Format = fmt;
    if (FAILED(device->CreateTexture2D(&rdesc, nullptr, &resolved))) {
      std::cerr << "Failed to create MSAA resolve target for " << path.string() << "\n";
      return false;
    }
    ctx->ResolveSubresource(resolved.Get(), 0u, tex, subresource, fmt);
    src_tex = resolved.Get();
    src_sub = 0u;
    desc = rdesc;
  }

  D3D11_TEXTURE2D_DESC sdesc = desc;
  sdesc.Width = std::max(1u, desc.Width >> (src_sub % std::max(1u, desc.MipLevels)));
  sdesc.Height = std::max(1u, desc.Height >> (src_sub % std::max(1u, desc.MipLevels)));
  sdesc.MipLevels = 1u;
  sdesc.ArraySize = 1u;
  sdesc.SampleDesc.Count = 1u;
  sdesc.SampleDesc.Quality = 0u;
  sdesc.Usage = D3D11_USAGE_STAGING;
  sdesc.BindFlags = 0u;
  sdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  sdesc.MiscFlags = 0u;

  ComPtr<ID3D11Texture2D> staging;
  const HRESULT hr_create = device->CreateTexture2D(&sdesc, nullptr, &staging);
  if (FAILED(hr_create)) {
    std::cerr << std::format("Failed to create staging texture for {} (hr=0x{:08X})\n",
                             path.string(), static_cast<uint32_t>(hr_create));
    return false;
  }
  ctx->CopySubresourceRegion(staging.Get(), 0u, 0u, 0u, 0u, src_tex, src_sub, nullptr);

  D3D11_MAPPED_SUBRESOURCE mapped = {};
  const HRESULT hr_map = ctx->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped);
  if (FAILED(hr_map)) {
    std::cerr << std::format("Failed to map staging texture for {} (hr=0x{:08X})\n",
                             path.string(), static_cast<uint32_t>(hr_map));
    return false;
  }

  std::vector<uint8_t> bgra;
  const bool conv_ok = ConvertPixelsToBgra8(static_cast<const uint8_t*>(mapped.pData), mapped.RowPitch,
                                            sdesc.Width, sdesc.Height, fmt, &bgra);
  ctx->Unmap(staging.Get(), 0u);
  if (!conv_ok) return false;
  return SavePngBgra8(path, sdesc.Width, sdesc.Height, bgra);
}

bool ParseShaderStage(std::string_view sv, ShaderStage* out) {
  const std::string s = ToLower(Trim(sv));
  if (s == "0" || s == "vs") {
    *out = ShaderStage::VS;
    return true;
  }
  if (s == "1" || s == "ps") {
    *out = ShaderStage::PS;
    return true;
  }
  if (s == "2" || s == "gs") {
    *out = ShaderStage::GS;
    return true;
  }
  if (s == "3" || s == "cs") {
    *out = ShaderStage::CS;
    return true;
  }
  return false;
}

class FrameReplayer {
 public:
  bool InitDevice() {
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL chosen = D3D_FEATURE_LEVEL_11_0;
    const UINT flags = 0u;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                   static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                                   &device_, &chosen, &context_);
    if (FAILED(hr)) {
      hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels,
                             static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                             &device_, &chosen, &context_);
      if (FAILED(hr)) {
        std::cerr << std::format("D3D11CreateDevice failed: 0x{:08X}\n", static_cast<uint32_t>(hr));
        return false;
      }
      std::cerr << "Warning: using WARP software D3D11 device.\n";
    }
    context_.As(&context1_);
    cb_upload_scratch_.assign(kMaxCbBytes, 0u);
    {
      D3D11_TEXTURE3D_DESC td = {};
      td.Width = 1u;
      td.Height = 1u;
      td.Depth = 1u;
      td.MipLevels = 1u;
      td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      td.Usage = D3D11_USAGE_IMMUTABLE;
      td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      const uint16_t one_rgba[4] = {0x3C00u, 0x3C00u, 0x3C00u, 0x3C00u};
      D3D11_SUBRESOURCE_DATA init = {one_rgba, sizeof(one_rgba), sizeof(one_rgba)};
      if (SUCCEEDED(device_->CreateTexture3D(&td, &init, &default_t20_3d_tex_))) {
        device_->CreateShaderResourceView(default_t20_3d_tex_.Get(), nullptr, &default_t20_3d_srv_);
      }
      const uint16_t fog_rgba[4] = {0x0000u, 0x0000u, 0x0000u, 0x3C00u};
      D3D11_SUBRESOURCE_DATA init_fog = {fog_rgba, sizeof(fog_rgba), sizeof(fog_rgba)};
      if (SUCCEEDED(device_->CreateTexture3D(&td, &init_fog, &default_t26_3d_tex_))) {
        device_->CreateShaderResourceView(default_t26_3d_tex_.Get(), nullptr, &default_t26_3d_srv_);
      }
    }
    return true;
  }

  void ResetFrameData() {
    shaders_.clear();
    input_layout_descs_.clear();
    input_layout_cache_.clear();
    resources_.clear();
    views_.clear();
    samplers_.clear();
    blend_states_.clear();
    ds_states_.clear();
    rs_states_.clear();
    blob_map_.clear();
    cb_data_.clear();
    dynamic_data_.clear();
    commands_data_.clear();
    wrv_lighting_draw_index_ = 0u;
    wrv_lighting_cmd_ = {};
    wrv_lighting_lights_srv_id_ = kInvalidId;
    wrv_lamp_count_ = 0u;
    wrv_water_draw_index_ = 0u;
    wrv_glass_rtv0_res_id_ = kInvalidId;
    wrv_glass_draws_.clear();
    wrv_post_lighting_draws_.clear();
    wrv_view_proj_valid_ = false;
    wrv_lighting_depth_srv_ = nullptr;
    wrv_lighting_mrt0_srv_ = nullptr;
  }

  void LoadBlobMap() {
    blob_map_.clear();
    const fs::path map_path = frame_dir_ / "blob_map.txt";
    if (!fs::exists(map_path)) return;
    std::ifstream file(map_path);
    if (!file) return;
    std::string line;
    while (std::getline(file, line)) {
      std::stringstream ss(line);
      uint32_t res_id = 0u;
      std::string hex16;
      if (ss >> res_id >> hex16) {
        if (!hex16.empty()) {
          blob_map_[res_id] = hex16;
        }
      }
    }
    if (!blob_map_.empty()) {
      std::cout << std::format("Loaded {} deduplicated blob entries from {}\n",
                               blob_map_.size(), map_path.string());
    }
  }

  bool LoadFrame(const fs::path& frame_dir) {
    ResetFrameData();
    frame_dir_ = frame_dir;
    manifest_ = {};
    if (!LoadManifest(frame_dir / "manifest.txt", &manifest_)) return false;
    if (manifest_.version != kFormatVersion) {
      std::cerr << "Warning: manifest version " << manifest_.version << " != expected " << kFormatVersion << "\n";
    }

    LoadBlobMap();
    if (!LoadShaders()) return false;
    if (!LoadInputLayouts()) return false;
    if (!LoadResources()) return false;
    if (!LoadViews()) return false;
    if (!LoadSamplers()) return false;
    if (!LoadBlendStates()) return false;
    if (!LoadDepthStencilStates()) return false;
    if (!LoadRasterizerStates()) return false;
    LoadOptionalBinary(frame_dir / "cb_data.bin", &cb_data_);
    LoadOptionalBinary(frame_dir / "dynamic_data.bin", &dynamic_data_);
    if (!ReadBinaryFile(frame_dir / "commands.bin", &commands_data_)) {
      std::cerr << "Failed to load commands.bin\n";
      return false;
    }
    return true;
  }

  bool Execute(const CliOptions& opts) {
    fs::create_directories(opts.out_dir);
    if (opts.wrv_live_frames > 0u) {
      return ExecuteLive(opts);
    }
    if (!opts.wrv_shaders_dir.empty()) {
      wrv_forward_glass_enabled_ = true;
      wrv_remote_probe_enabled_ = opts.wrv_remote_probe;
      wrv_planar_ref_enabled_ = opts.wrv_planar_ref;
      wrv_planar_ref_y_ = opts.wrv_planar_ref_y;
      if (!InitWrv(opts.wrv_shaders_dir)) {
        return false;
      }
      PreScanWrvCommands();
      InitWrvLamps();
    } else if (opts.wrv_forward_glass) {
      wrv_forward_glass_enabled_ = true;
    }

    size_t offset = 0u;
    uint32_t cmd_index = 0u;
    uint32_t executed_cmds = 0u;
    uint32_t executed_draws = 0u;
    uint32_t executed_dispatches = 0u;
    std::vector<PassSummary> passes;

    while (offset + sizeof(CommandHeader) <= commands_data_.size()) {
      CommandHeader hdr = {};
      std::memcpy(&hdr, commands_data_.data() + offset, sizeof(hdr));
      offset += sizeof(hdr);
      if (offset + hdr.payload_bytes > commands_data_.size()) {
        std::cerr << "Truncated command payload at cmd " << cmd_index << "\n";
        break;
      }
      const uint8_t* payload = commands_data_.data() + offset;
      offset += hdr.payload_bytes;

      if (opts.has_max_cmd && cmd_index > opts.max_cmd) {
        break;
      }

      switch (static_cast<CommandKind>(hdr.kind)) {
        case CommandKind::ClearRtv:
          if (hdr.payload_bytes >= sizeof(CmdClearRtv)) {
            CmdClearRtv cmd = {};
            std::memcpy(&cmd, payload, sizeof(cmd));
            ExecClearRtv(cmd);
          }
          break;
        case CommandKind::ClearDsv:
          if (hdr.payload_bytes >= sizeof(CmdClearDsv)) {
            CmdClearDsv cmd = {};
            std::memcpy(&cmd, payload, sizeof(cmd));
            ExecClearDsv(cmd);
          }
          break;
        case CommandKind::CopyResource:
          if (hdr.payload_bytes >= sizeof(CmdCopyResource)) {
            CmdCopyResource cmd = {};
            std::memcpy(&cmd, payload, sizeof(cmd));
            ExecCopyResource(cmd);
          }
          break;
        case CommandKind::Draw:
          if (hdr.payload_bytes >= sizeof(CmdDraw)) {
            CmdDraw cmd = {};
            std::memcpy(&cmd, payload, sizeof(cmd));
            if (opts.list_passes) {
              RecordPass(cmd, &passes);
            }
            ExecDraw(cmd, opts);
            ++executed_draws;
          }
          break;
        case CommandKind::Dispatch:
          if (hdr.payload_bytes >= sizeof(CmdDispatch)) {
            CmdDispatch cmd = {};
            std::memcpy(&cmd, payload, sizeof(cmd));
            ExecDispatch(cmd);
            ++executed_dispatches;
          }
          break;
        default:
          std::cerr << "Unknown command kind " << hdr.kind << " at cmd " << cmd_index << "\n";
          break;
      }

      ++executed_cmds;
      ++cmd_index;
    }

    context_->Flush();

    std::cout << std::format("Executed {} commands ({} draws, {} dispatches).\n",
                             executed_cmds, executed_draws, executed_dispatches);
    if (wrv_enabled_) {
      std::cout << std::format("WRV probe: captured {} draws (skipped {} billboard draws).\n",
                               wrv_probe_draws_, wrv_skipped_billboards_);
      if (wrv_forward_glass_enabled_) {
        std::cout << std::format("WRV forward glass: recorded {} draws (flushed={}).\n",
                                 wrv_glass_draws_.size(), wrv_glass_done_ ? "yes" : "no");
      }
    }

    if (opts.list_passes) {
      PrintPasses(passes);
    }

    return WriteOutputs(opts);
  }

 private:
  bool SaveCubeAtlasPng(ID3D11Texture2D* tex, uint32_t first_slice, const fs::path& out_path) {
    if (!tex) return false;
    D3D11_TEXTURE2D_DESC desc = {};
    tex->GetDesc(&desc);
    if (first_slice + 6u > desc.ArraySize || desc.Width == 0u || desc.Height == 0u) return false;

    D3D11_TEXTURE2D_DESC staging_desc = desc;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.BindFlags = 0u;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_desc.MiscFlags = 0u;
    staging_desc.MipLevels = 1u;
    staging_desc.ArraySize = 1u;

    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device_->CreateTexture2D(&staging_desc, nullptr, &staging))) return false;

    const uint32_t fw = desc.Width;
    const uint32_t fh = desc.Height;
    const uint32_t aw = fw * 3u;
    const uint32_t ah = fh * 2u;
    std::vector<uint8_t> atlas_bgra(static_cast<size_t>(aw) * ah * 4u, 0u);

    for (uint32_t face = 0u; face < 6u; ++face) {
      const UINT src_sub = D3D11CalcSubresource(0u, first_slice + face, desc.MipLevels);
      context_->CopySubresourceRegion(staging.Get(), 0u, 0u, 0u, 0u, tex, src_sub, nullptr);
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (FAILED(context_->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) continue;
      std::vector<uint8_t> face_bgra;
      if (ConvertPixelsToBgra8(static_cast<const uint8_t*>(mapped.pData), mapped.RowPitch, fw, fh,
                               desc.Format, &face_bgra)) {
        const uint32_t ox = (face % 3u) * fw;
        const uint32_t oy = (face / 3u) * fh;
        for (uint32_t y = 0u; y < fh; ++y) {
          std::memcpy(atlas_bgra.data() + ((static_cast<size_t>(oy + y) * aw + ox) * 4u),
                      face_bgra.data() + (static_cast<size_t>(y) * fw * 4u),
                      static_cast<size_t>(fw) * 4u);
        }
      }
      context_->Unmap(staging.Get(), 0u);
    }

    if (SavePngBgra8(out_path, aw, ah, atlas_bgra)) {
      std::cout << "Saved " << out_path.string() << "\n";
      return true;
    }
    return false;
  }

  bool ExecuteLive(const CliOptions& opts) {
    wrv_live::InitLiveWrv(device_.Get(), context_.Get(), 4u);
    uint32_t patched_ps_count = 0u;
    for (auto& [id, sh] : shaders_) {
      void* native = (sh.stage == ShaderStage::VS) ? static_cast<void*>(sh.vs.Get())
                   : (sh.stage == ShaderStage::PS) ? static_cast<void*>(sh.ps.Get())
                                                   : nullptr;
      ID3D11PixelShader* patched_ps = nullptr;
      wrv_live::RegisterLiveShader(id, sh.stage == ShaderStage::VS, sh.stage == ShaderStage::PS,
                                   sh.dxbc, sh.crc32, native, sh.has_forward_u7, &patched_ps);
      if (patched_ps != nullptr) {
        sh.ps.Attach(patched_ps);
        sh.has_forward_u7 = true;
        ++patched_ps_count;
      }
    }

    PreScanWrvCommands();
    uint32_t count_clear_rtv = 0u, count_clear_dsv = 0u, count_copy = 0u, count_dispatch = 0u;
    uint32_t count_draw = 0u, count_draw_indexed = 0u, count_draw_inst = 0u, count_draw_idx_inst = 0u;
    uint32_t count_draw_other = 0u;
    {
      size_t scan_off = 0u;
      while (scan_off + sizeof(CommandHeader) <= commands_data_.size()) {
        CommandHeader hdr = {};
        std::memcpy(&hdr, commands_data_.data() + scan_off, sizeof(hdr));
        scan_off += sizeof(hdr);
        if (scan_off + hdr.payload_bytes > commands_data_.size()) break;
        const uint8_t* payload = commands_data_.data() + scan_off;
        scan_off += hdr.payload_bytes;
        switch (static_cast<CommandKind>(hdr.kind)) {
          case CommandKind::ClearRtv: ++count_clear_rtv; break;
          case CommandKind::ClearDsv: ++count_clear_dsv; break;
          case CommandKind::CopyResource: ++count_copy; break;
          case CommandKind::Dispatch: ++count_dispatch; break;
          case CommandKind::Draw:
            if (hdr.payload_bytes >= sizeof(CmdDraw)) {
              CmdDraw cmd = {};
              std::memcpy(&cmd, payload, sizeof(cmd));
              switch (static_cast<DrawKind>(cmd.draw_kind)) {
                case DrawKind::Draw: ++count_draw; break;
                case DrawKind::DrawIndexed: ++count_draw_indexed; break;
                case DrawKind::DrawInstanced: ++count_draw_inst; break;
                case DrawKind::DrawIndexedInstanced: ++count_draw_idx_inst; break;
                default: ++count_draw_other; break;
              }
            }
            break;
          default: break;
        }
      }
    }
    const uint32_t total_draws = count_draw + count_draw_indexed + count_draw_inst + count_draw_idx_inst + count_draw_other;
    std::cout << std::format(
        "Live WRV harness: {} frames (move={}), lighting_draw={} ({} shaders registered, {} forward_env patched).\n"
        "Capture command summary: draws={} (Draw={}, DrawIndexed={}, DrawInstanced={}, DrawIndexedInstanced={}, other={}), "
        "dispatches={}, clears=(rtv={}, dsv={}), copies={}, indirect_draws=0 (wrv_frame_format.hpp has no indirect draw command kind).\n",
        opts.wrv_live_frames, opts.wrv_live_move ? 1 : 0, wrv_lighting_draw_index_, shaders_.size(),
        patched_ps_count, total_draws, count_draw, count_draw_indexed, count_draw_inst, count_draw_idx_inst,
        count_draw_other, count_dispatch, count_clear_rtv, count_clear_dsv, count_copy);

    D3D11_QUERY_DESC qd = {};
    qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
    ComPtr<ID3D11Query> q_disjoint;
    device_->CreateQuery(&qd, &q_disjoint);
    qd.Query = D3D11_QUERY_TIMESTAMP;
    ComPtr<ID3D11Query> q_start, q_end;
    device_->CreateQuery(&qd, &q_start);
    device_->CreateQuery(&qd, &q_end);

    LARGE_INTEGER qpc_freq = {};
    QueryPerformanceFrequency(&qpc_freq);

    // Auto-load live WRV settings captured with the frame dump before applying explicit CLI overrides.
    {
      const std::filesystem::path settings_path = std::filesystem::path(opts.frame_dir) / "wrv_settings.txt";
      const uint32_t loaded_count = wrv_live::LoadWrvSettingsFile(settings_path);
      if (loaded_count > 0u) {
        std::cout << std::format("Auto-loaded {} settings from {}\n", loaded_count, settings_path.string());
      }
    }

    if (opts.wrv_live_roughness >= 0.0f) {
      falcom_wrv::g_refl_forward_glass_roughness = opts.wrv_live_roughness;
      std::cout << std::format("Override g_refl_forward_glass_roughness = {:.3f}\n", opts.wrv_live_roughness);
    }
    const uint32_t total_frames = opts.wrv_live_frames;
    double sum_cpu_ms = 0.0;
    double sum_gpu_ms = 0.0;
    uint32_t gpu_samples = 0u;
    ID3D11ShaderResourceView* last_depth_srv = nullptr;
    ID3D11ShaderResourceView* last_mrt0_srv = nullptr;
    int32_t last_pretaa_rtv_id = kInvalidId;
    int32_t last_pretaa_res_id = kInvalidId;
    bool saved_pretaa = false;
    bool logged_lighting_rtv0 = false;
    bool logged_glass_rtv0 = false;
    ComPtr<ID3D11Texture2D> pretaa_snapshot;
    ComPtr<ID3D11ShaderResourceView> pretaa_snapshot_srv;
    D3D11_TEXTURE2D_DESC pretaa_snapshot_desc = {};
    int32_t pretaa_snapshot_res_id = kInvalidId;

    // Helper: find an SRV referencing a given resource_id (for clean pre-tonemap HDR scene capture).
    auto find_srv_for_res = [&](int32_t target_res_id) -> ID3D11ShaderResourceView* {
      if (target_res_id == kInvalidId) return nullptr;
      for (const auto& [vid, ventry] : views_) {
        if (ventry.srv && ventry.record.resource_id == target_res_id) {
          return ventry.srv.Get();
        }
      }
      return nullptr;
    };

    for (uint32_t frame = 0u; frame < total_frames; ++frame) {
      float live_yaw_rad = 0.0f;
      if (opts.wrv_live_move && frame >= total_frames / 3u && frame < (total_frames * 2u) / 3u) {
        const uint32_t span = std::max(1u, (total_frames * 2u) / 3u - total_frames / 3u);
        const float t = static_cast<float>(frame - total_frames / 3u) / static_cast<float>(span);
        const float wave = (t < 0.5f) ? (t * 2.0f) : ((1.0f - t) * 2.0f);
        live_cam_move_active_ = true;
        live_cam_offset_[0] = wave * 4.0f;
        live_cam_offset_[1] = 0.0f;
        live_cam_offset_[2] = wave * 2.0f;
        live_yaw_rad = wave * 0.25f;
      } else {
        live_cam_move_active_ = false;
        live_cam_offset_[0] = live_cam_offset_[1] = live_cam_offset_[2] = 0.0f;
      }

      const float live_cam_pos[3] = {
          wrv_cam_pos_[0] + live_cam_offset_[0],
          wrv_cam_pos_[1] + live_cam_offset_[1],
          wrv_cam_pos_[2] + live_cam_offset_[2],
      };
      wrv_live::SetLiveFrameRenderState(wrv_lighting_w_, wrv_lighting_h_, wrv_depth_inverted_ != 0u,
                                        live_cam_pos, wrv_cam_back_, wrv_view_proj_, wrv_view_proj_valid_,
                                        wrv_sun_dir_, wrv_sun_color_, live_yaw_rad);

      if (q_disjoint) context_->Begin(q_disjoint.Get());
      if (q_start) context_->End(q_start.Get());

      LARGE_INTEGER t0 = {};
      QueryPerformanceCounter(&t0);

      size_t offset = 0u;
      uint32_t cmd_index = 0u;
      bool lighting_seen_this_frame = false;
      bool pretaa_snapshot_valid_this_frame = false;
      bool pretaa_post_flush_this_frame = false;
      bool glass_queued_this_frame = false;

      while (offset + sizeof(CommandHeader) <= commands_data_.size()) {
        CommandHeader hdr = {};
        std::memcpy(&hdr, commands_data_.data() + offset, sizeof(hdr));
        offset += sizeof(hdr);
        if (offset + hdr.payload_bytes > commands_data_.size()) break;
        const uint8_t* payload = commands_data_.data() + offset;
        offset += hdr.payload_bytes;
        if (opts.has_max_cmd && cmd_index > opts.max_cmd) break;

        switch (static_cast<CommandKind>(hdr.kind)) {
          case CommandKind::ClearRtv:
            if (hdr.payload_bytes >= sizeof(CmdClearRtv)) {
              CmdClearRtv cmd = {};
              std::memcpy(&cmd, payload, sizeof(cmd));
              ExecClearRtv(cmd);
            }
            break;
          case CommandKind::ClearDsv:
            if (hdr.payload_bytes >= sizeof(CmdClearDsv)) {
              CmdClearDsv cmd = {};
              std::memcpy(&cmd, payload, sizeof(cmd));
              ExecClearDsv(cmd);
            }
            break;
          case CommandKind::CopyResource:
            if (hdr.payload_bytes >= sizeof(CmdCopyResource)) {
              CmdCopyResource cmd = {};
              std::memcpy(&cmd, payload, sizeof(cmd));
              ExecCopyResource(cmd);
            }
            break;
          case CommandKind::Dispatch:
            if (hdr.payload_bytes >= sizeof(CmdDispatch)) {
              CmdDispatch cmd = {};
              std::memcpy(&cmd, payload, sizeof(cmd));
              ExecDispatch(cmd);
              wrv_live::LiveOnDispatch(cmd.gx, cmd.gy, cmd.gz);
            }
            break;
          case CommandKind::Draw:
            if (hdr.payload_bytes >= sizeof(CmdDraw)) {
              CmdDraw cmd = {};
              std::memcpy(&cmd, payload, sizeof(cmd));
              const uint32_t ps_crc = GetShaderCrc(cmd.ps_id);
              const bool is_lighting = (ps_crc == kLightingPsCrc);

              UnbindAllSrvs();
              UnbindComputeUavs();
              UnbindRenderTargets();

              const uint32_t rtv_count = std::min(cmd.rtv_count, kMaxRtvs);
              std::array<ID3D11RenderTargetView*, kMaxRtvs> rtvs = {};
              for (uint32_t i = 0u; i < rtv_count; ++i) rtvs[i] = GetRtv(cmd.rtvs[i]);
              context_->OMSetRenderTargets(rtv_count, rtvs.data(), GetDsv(cmd.dsv_id));

              context_->IASetPrimitiveTopology(static_cast<D3D11_PRIMITIVE_TOPOLOGY>(cmd.topology));
              context_->IASetInputLayout(GetOrCreateInputLayout(cmd.input_layout_id, cmd.vs_id));

              if (cmd.ib_dyn_size > 0u) {
                context_->IASetIndexBuffer(
                    UploadDynamicSlice(&dyn_ib_, D3D11_BIND_INDEX_BUFFER, cmd.ib_dyn_offset, cmd.ib_dyn_size),
                    static_cast<DXGI_FORMAT>(cmd.ib_format), 0u);
              } else if (cmd.ib_resource_id != kInvalidId) {
                context_->IASetIndexBuffer(GetBuffer(cmd.ib_resource_id),
                                           static_cast<DXGI_FORMAT>(cmd.ib_format), cmd.ib_offset);
              } else {
                context_->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0u);
              }

              const uint32_t vb_count = std::min(cmd.vb_count, kMaxVbs);
              std::array<ID3D11Buffer*, kMaxVbs> vbs = {};
              std::array<UINT, kMaxVbs> strides = {};
              std::array<UINT, kMaxVbs> offsets = {};
              for (uint32_t i = 0u; i < vb_count; ++i) {
                const VbBinding& vb = cmd.vbs[i];
                strides[i] = vb.stride;
                if (vb.dyn_size > 0u) {
                  vbs[i] = UploadDynamicSlice(&dyn_vbs_[i], D3D11_BIND_VERTEX_BUFFER, vb.dyn_offset, vb.dyn_size);
                  offsets[i] = 0u;
                } else {
                  vbs[i] = GetBuffer(vb.resource_id);
                  offsets[i] = vb.offset;
                }
              }
              context_->IASetVertexBuffers(0u, kMaxVbs, vbs.data(), strides.data(), offsets.data());

              auto bind_vs = shaders_.find(static_cast<uint32_t>(cmd.vs_id));
              ID3D11VertexShader* vs_ptr =
                  (cmd.vs_id != kInvalidId && bind_vs != shaders_.end()) ? bind_vs->second.vs.Get() : nullptr;
              auto bind_ps = shaders_.find(static_cast<uint32_t>(cmd.ps_id));
              ID3D11PixelShader* ps_ptr =
                  (cmd.ps_id != kInvalidId && bind_ps != shaders_.end()) ? bind_ps->second.ps.Get() : nullptr;
              auto bind_gs = shaders_.find(static_cast<uint32_t>(cmd.gs_id));
              ID3D11GeometryShader* gs_ptr =
                  (cmd.gs_id != kInvalidId && bind_gs != shaders_.end()) ? bind_gs->second.gs.Get() : nullptr;
              context_->VSSetShader(vs_ptr, nullptr, 0u);
              context_->PSSetShader(ps_ptr, nullptr, 0u);
              context_->GSSetShader(gs_ptr, nullptr, 0u);

              ID3D11BlendState* blend = nullptr;
              if (cmd.blend_state_id != kInvalidId) {
                if (auto it = blend_states_.find(static_cast<uint32_t>(cmd.blend_state_id)); it != blend_states_.end()) {
                  blend = it->second.Get();
                }
              }
              context_->OMSetBlendState(blend, cmd.blend_factor, cmd.sample_mask);

              ID3D11DepthStencilState* ds = nullptr;
              if (cmd.ds_state_id != kInvalidId) {
                if (auto it = ds_states_.find(static_cast<uint32_t>(cmd.ds_state_id)); it != ds_states_.end()) {
                  ds = it->second.Get();
                }
              }
              context_->OMSetDepthStencilState(ds, cmd.stencil_ref);

              ID3D11RasterizerState* rs = nullptr;
              if (cmd.rs_state_id != kInvalidId) {
                if (auto it = rs_states_.find(static_cast<uint32_t>(cmd.rs_state_id)); it != rs_states_.end()) {
                  rs = it->second.Get();
                }
              }
              context_->RSSetState(rs);

              const uint32_t vp_count = std::min(cmd.viewport_count, kMaxViewports);
              context_->RSSetViewports(vp_count, (vp_count > 0u) ? cmd.viewports : nullptr);
              const uint32_t sc_count = std::min(cmd.scissor_count, kMaxScissors);
              context_->RSSetScissorRects(sc_count, (sc_count > 0u) ? cmd.scissors : nullptr);

              BindConstantBuffers(ShaderStage::VS, cmd.vs_cbs);
              BindConstantBuffers(ShaderStage::PS, cmd.ps_cbs);
              BindConstantBuffers(ShaderStage::GS, cmd.gs_cbs);

              std::array<ID3D11ShaderResourceView*, kMaxSrvs> vs_srvs = {};
              std::array<ID3D11ShaderResourceView*, kMaxSrvs> ps_srvs = {};
              std::array<ID3D11SamplerState*, kMaxSamplers> vs_samps = {};
              std::array<ID3D11SamplerState*, kMaxSamplers> ps_samps = {};
              for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
                vs_srvs[i] = GetSrv(cmd.vs_srvs[i]);
                ps_srvs[i] = GetSrv(cmd.ps_srvs[i]);
              }
              for (uint32_t i = 0u; i < kMaxSamplers; ++i) {
                vs_samps[i] = GetSampler(cmd.vs_samplers[i]);
                ps_samps[i] = GetSampler(cmd.ps_samplers[i]);
              }
              context_->VSSetShaderResources(0u, kMaxSrvs, vs_srvs.data());
              context_->PSSetShaderResources(0u, kMaxSrvs, ps_srvs.data());
              if constexpr (kMaxSrvs <= 20u) {
                ID3D11ShaderResourceView* t20_srv = default_t20_3d_srv_.Get();
                context_->PSSetShaderResources(20u, 1u, &t20_srv);
              }
              if constexpr (kMaxSrvs <= 26u) {
                ID3D11ShaderResourceView* t26_srv = default_t26_3d_srv_.Get();
                context_->PSSetShaderResources(26u, 1u, &t26_srv);
              }
              context_->VSSetSamplers(0u, kMaxSamplers, vs_samps.data());
              context_->PSSetSamplers(0u, kMaxSamplers, ps_samps.data());

              wrv_live::SetLiveBoundShaders(vs_ptr, ps_ptr);
              if (is_lighting && !lighting_seen_this_frame) {
                lighting_seen_this_frame = true;
                last_depth_srv = ps_srvs[4];
                last_mrt0_srv = ps_srvs[1];
                if (cmd.rtv_count > 0u) {
                  last_pretaa_rtv_id = cmd.rtvs[0];
                  auto vit = views_.find(static_cast<uint32_t>(cmd.rtvs[0]));
                  if (vit != views_.end()) {
                    last_pretaa_res_id = vit->second.record.resource_id;
                    if (!logged_lighting_rtv0) {
                      logged_lighting_rtv0 = true;
                      if (auto rit = resources_.find(static_cast<uint32_t>(last_pretaa_res_id));
                          rit != resources_.end()) {
                        const uint32_t fmt = vit->second.record.desc.rtv.Format != DXGI_FORMAT_UNKNOWN
                                                 ? static_cast<uint32_t>(vit->second.record.desc.rtv.Format)
                                                 : rit->second.meta.dxgi_format;
                        std::cout << std::format(
                            "Lighting draw {} RTV0: res={} {}x{} fmt={} ({})\n",
                            cmd.draw_index, last_pretaa_res_id, rit->second.meta.width, rit->second.meta.height,
                            DxgiFormatName(fmt), fmt);
                      }
                    }
                  }
                }
                wrv_live::LiveOnLightingDraw();
              } else {
                if (lighting_seen_this_frame && wrv_glass_rtv0_res_id_ == kInvalidId &&
                    IsForwardGlassDraw(cmd) && cmd.rtv_count > 0u) {
                  auto vit = views_.find(static_cast<uint32_t>(cmd.rtvs[0]));
                  if (vit != views_.end()) {
                    wrv_glass_rtv0_res_id_ = vit->second.record.resource_id;
                    if (!logged_glass_rtv0) {
                      logged_glass_rtv0 = true;
                      if (auto rit = resources_.find(static_cast<uint32_t>(wrv_glass_rtv0_res_id_));
                          rit != resources_.end()) {
                        const uint32_t fmt = vit->second.record.desc.rtv.Format != DXGI_FORMAT_UNKNOWN
                                                 ? static_cast<uint32_t>(vit->second.record.desc.rtv.Format)
                                                 : rit->second.meta.dxgi_format;
                        std::cout << std::format(
                            "Forward glass draw {} RTV0: res={} {}x{} fmt={} ({})\n",
                            cmd.draw_index, wrv_glass_rtv0_res_id_, rit->second.meta.width, rit->second.meta.height,
                            DxgiFormatName(fmt), fmt);
                      }
                    }
                  }
                }
                const bool indexed = (cmd.draw_kind == static_cast<uint32_t>(DrawKind::DrawIndexed) ||
                                      cmd.draw_kind == static_cast<uint32_t>(DrawKind::DrawIndexedInstanced));
                const uint32_t inst = (cmd.draw_kind == static_cast<uint32_t>(DrawKind::DrawInstanced) ||
                                       cmd.draw_kind == static_cast<uint32_t>(DrawKind::DrawIndexedInstanced))
                                          ? cmd.instance_count
                                          : 1u;
                if (indexed) {
                  wrv_live::LiveOnDrawIndexed(cmd.count, inst, cmd.first, cmd.vertex_offset, cmd.first_instance);
                } else {
                  wrv_live::LiveOnDraw(cmd.count, inst, cmd.first, cmd.first_instance);
                }
                if (falcom_wrv::g_forward.glass_draw_count > 0u) {
                  glass_queued_this_frame = true;
                }
                if (frame + 1u == total_frames && !pretaa_post_flush_this_frame &&
                    glass_queued_this_frame &&
                    wrv_glass_rtv0_res_id_ != kInvalidId &&
                    falcom_wrv::g_forward.glass_traced > 0u &&
                    falcom_wrv::g_forward.glass_draw_count == 0u) {
                  if (auto rit = resources_.find(static_cast<uint32_t>(wrv_glass_rtv0_res_id_));
                      rit != resources_.end() && rit->second.tex2d) {
                    D3D11_TEXTURE2D_DESC sdesc = {};
                    rit->second.tex2d->GetDesc(&sdesc);
                    if (!pretaa_snapshot || pretaa_snapshot_desc.Width != sdesc.Width ||
                        pretaa_snapshot_desc.Height != sdesc.Height ||
                        pretaa_snapshot_desc.Format != sdesc.Format) {
                      pretaa_snapshot.Reset();
                      pretaa_snapshot_srv.Reset();
                      D3D11_TEXTURE2D_DESC copy_desc = sdesc;
                      copy_desc.Usage = D3D11_USAGE_DEFAULT;
                      copy_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                      copy_desc.CPUAccessFlags = 0u;
                      copy_desc.MiscFlags = 0u;
                      if (SUCCEEDED(device_->CreateTexture2D(&copy_desc, nullptr, &pretaa_snapshot))) {
                        pretaa_snapshot_desc = sdesc;
                      }
                    }
                    if (pretaa_snapshot) {
                      context_->CopyResource(pretaa_snapshot.Get(), rit->second.tex2d.Get());
                      pretaa_snapshot_res_id = wrv_glass_rtv0_res_id_;
                      pretaa_snapshot_valid_this_frame = true;
                      pretaa_post_flush_this_frame = true;
                    }
                  }
                }
              }

              switch (static_cast<DrawKind>(cmd.draw_kind)) {
                case DrawKind::Draw:
                  context_->Draw(cmd.count, cmd.first);
                  break;
                case DrawKind::DrawIndexed:
                  context_->DrawIndexed(cmd.count, cmd.first, cmd.vertex_offset);
                  break;
                case DrawKind::DrawInstanced:
                  context_->DrawInstanced(cmd.count, cmd.instance_count, cmd.first, cmd.first_instance);
                  break;
                case DrawKind::DrawIndexedInstanced:
                  context_->DrawIndexedInstanced(cmd.count, cmd.instance_count, cmd.first,
                                                 cmd.vertex_offset, cmd.first_instance);
                  break;
              }

              if (is_lighting && lighting_seen_this_frame) {
                wrv_live::LiveOnLightingDrawn();
              }
              if (lighting_seen_this_frame && cmd.rtv_count > 0u &&
                  (is_lighting || IsForwardGlassDraw(cmd))) {
                const int32_t target_res_id =
                    wrv_glass_rtv0_res_id_ != kInvalidId ? wrv_glass_rtv0_res_id_ : last_pretaa_res_id;
                auto vit = views_.find(static_cast<uint32_t>(cmd.rtvs[0]));
                if (target_res_id != kInvalidId && vit != views_.end() &&
                    vit->second.record.resource_id == target_res_id) {
                  if (auto rit = resources_.find(static_cast<uint32_t>(target_res_id));
                      rit != resources_.end() && rit->second.tex2d) {
                    D3D11_TEXTURE2D_DESC sdesc = {};
                    rit->second.tex2d->GetDesc(&sdesc);
                    const DXGI_FORMAT srv_fmt =
                        (vit->second.record.desc.rtv.Format != DXGI_FORMAT_UNKNOWN)
                            ? vit->second.record.desc.rtv.Format
                            : sdesc.Format;
                    if (!pretaa_snapshot || pretaa_snapshot_desc.Width != sdesc.Width ||
                        pretaa_snapshot_desc.Height != sdesc.Height ||
                        pretaa_snapshot_desc.Format != sdesc.Format) {
                      pretaa_snapshot.Reset();
                      pretaa_snapshot_srv.Reset();
                      D3D11_TEXTURE2D_DESC copy_desc = sdesc;
                      copy_desc.Usage = D3D11_USAGE_DEFAULT;
                      copy_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                      copy_desc.CPUAccessFlags = 0u;
                      copy_desc.MiscFlags = 0u;
                      if (SUCCEEDED(device_->CreateTexture2D(&copy_desc, nullptr, &pretaa_snapshot))) {
                        pretaa_snapshot_desc = sdesc;
                        D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
                        srv_desc.Format = srv_fmt;
                        srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                        srv_desc.Texture2D.MostDetailedMip = 0u;
                        srv_desc.Texture2D.MipLevels = 1u;
                        device_->CreateShaderResourceView(pretaa_snapshot.Get(), &srv_desc, &pretaa_snapshot_srv);
                      }
                    }
                    if (pretaa_snapshot) {
                      context_->CopyResource(pretaa_snapshot.Get(), rit->second.tex2d.Get());
                      pretaa_snapshot_res_id = target_res_id;
                      pretaa_snapshot_valid_this_frame = true;
                    }
                  }
                }
              }
            }
            break;
          default:
            break;
        }
        ++cmd_index;
      }

      if (last_depth_srv != nullptr) {
        // Bind the clean pre-tonemap HDR scene texture (lighting/glass RTV0, NOT the post-HUD backbuffer)
        // at PS t0 before LiveOnTonemapCapture so OnSceneColourCapture (which flushes forward glass) and
        // OnProbeColourCapture read the actual HDR scene instead of HUD overlays.
        const int32_t scene_res_id =
            pretaa_snapshot_valid_this_frame ? pretaa_snapshot_res_id
            : (wrv_glass_rtv0_res_id_ != kInvalidId ? wrv_glass_rtv0_res_id_ : last_pretaa_res_id);
        ID3D11ShaderResourceView* scene_srv =
            (pretaa_snapshot_valid_this_frame && pretaa_snapshot_srv)
                ? pretaa_snapshot_srv.Get()
                : find_srv_for_res(scene_res_id);
        ComPtr<ID3D11ShaderResourceView> temp_scene_srv;
        if (scene_srv == nullptr && scene_res_id != kInvalidId) {
          if (auto rit = resources_.find(static_cast<uint32_t>(scene_res_id));
              rit != resources_.end() && rit->second.tex2d) {
            device_->CreateShaderResourceView(rit->second.tex2d.Get(), nullptr, &temp_scene_srv);
            scene_srv = temp_scene_srv.Get();
          }
        }
        UnbindRenderTargets();
        if (scene_srv != nullptr) {
          context_->PSSetShaderResources(0u, 1u, &scene_srv);
        }
        wrv_live::LiveOnTonemapCapture(last_depth_srv, last_mrt0_srv);
        if (frame + 1u == total_frames && !pretaa_post_flush_this_frame &&
            glass_queued_this_frame &&
            wrv_glass_rtv0_res_id_ != kInvalidId &&
            falcom_wrv::g_forward.glass_traced > 0u &&
            falcom_wrv::g_forward.glass_draw_count == 0u) {
          if (auto rit = resources_.find(static_cast<uint32_t>(wrv_glass_rtv0_res_id_));
              rit != resources_.end() && rit->second.tex2d) {
            D3D11_TEXTURE2D_DESC sdesc = {};
            rit->second.tex2d->GetDesc(&sdesc);
            if (!pretaa_snapshot || pretaa_snapshot_desc.Width != sdesc.Width ||
                pretaa_snapshot_desc.Height != sdesc.Height ||
                pretaa_snapshot_desc.Format != sdesc.Format) {
              pretaa_snapshot.Reset();
              pretaa_snapshot_srv.Reset();
              D3D11_TEXTURE2D_DESC copy_desc = sdesc;
              copy_desc.Usage = D3D11_USAGE_DEFAULT;
              copy_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
              copy_desc.CPUAccessFlags = 0u;
              copy_desc.MiscFlags = 0u;
              if (SUCCEEDED(device_->CreateTexture2D(&copy_desc, nullptr, &pretaa_snapshot))) {
                pretaa_snapshot_desc = sdesc;
              }
            }
            if (pretaa_snapshot) {
              context_->CopyResource(pretaa_snapshot.Get(), rit->second.tex2d.Get());
              pretaa_snapshot_res_id = wrv_glass_rtv0_res_id_;
              pretaa_snapshot_valid_this_frame = true;
              pretaa_post_flush_this_frame = true;
            }
          }
        }
        if (frame + 1u == total_frames && scene_res_id != kInvalidId) {
          ID3D11Texture2D* save_tex = pretaa_snapshot_valid_this_frame ? pretaa_snapshot.Get() : nullptr;
          uint32_t save_w = pretaa_snapshot_desc.Width;
          uint32_t save_h = pretaa_snapshot_desc.Height;
          if (save_tex == nullptr) {
            if (auto rit = resources_.find(static_cast<uint32_t>(scene_res_id));
                rit != resources_.end() && rit->second.tex2d) {
              save_tex = rit->second.tex2d.Get();
              save_w = rit->second.meta.width;
              save_h = rit->second.meta.height;
            }
          }
          if (save_tex != nullptr) {
            UnbindRenderTargets();
            UnbindAllSrvs();
            context_->Flush();
            const fs::path out_png = opts.out_dir / "live_pretaa.png";
            if (SaveTexture2DPng(device_.Get(), context_.Get(), save_tex, 0u, out_png)) {
              saved_pretaa = true;
              std::cout << std::format(
                  "Saved {} (res={} {}x{}, snapshot={}, post_flush={}, glass_traced={})\n",
                  out_png.string(), scene_res_id, save_w, save_h,
                  pretaa_snapshot_valid_this_frame ? "yes" : "no",
                  pretaa_post_flush_this_frame ? "yes" : "no",
                  falcom_wrv::g_forward.glass_traced);
            }
          }
        }
      }

      wrv_live::LiveOnPresent(nullptr);

      LARGE_INTEGER t1 = {};
      QueryPerformanceCounter(&t1);
      const double cpu_ms =
          static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(qpc_freq.QuadPart);

      if (q_end) context_->End(q_end.Get());
      if (q_disjoint) context_->End(q_disjoint.Get());
      context_->Flush();

      double gpu_ms = 0.0;
      if (q_disjoint && q_start && q_end) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disj = {};
        while (context_->GetData(q_disjoint.Get(), &disj, sizeof(disj), 0u) == S_FALSE) {
          SwitchToThread();
        }
        UINT64 ts0 = 0u, ts1 = 0u;
        while (context_->GetData(q_start.Get(), &ts0, sizeof(ts0), 0u) == S_FALSE) {
          SwitchToThread();
        }
        while (context_->GetData(q_end.Get(), &ts1, sizeof(ts1), 0u) == S_FALSE) {
          SwitchToThread();
        }
        if (!disj.Disjoint && disj.Frequency > 0u && ts1 >= ts0) {
          gpu_ms = static_cast<double>(ts1 - ts0) * 1000.0 / static_cast<double>(disj.Frequency);
          sum_gpu_ms += gpu_ms;
          ++gpu_samples;
        }
      }

      sum_cpu_ms += cpu_ms;
      wrv_live::LogLiveFrameStats(frame, cpu_ms, gpu_ms);
    }

    live_cam_move_active_ = false;
    if (opts.sequence_dir.empty()) {
      std::cout << std::format("\nAverage CPU: {:.2f} ms | Average GPU: {:.2f} ms ({} frames)\n",
                               sum_cpu_ms / static_cast<double>(std::max(1u, total_frames)),
                               gpu_samples > 0u ? sum_gpu_ms / static_cast<double>(gpu_samples) : 0.0,
                               total_frames);
      wrv_live::PrintLiveFinalSummary();

      if (!saved_pretaa && wrv_glass_rtv0_res_id_ != kInvalidId) {
        if (auto rit = resources_.find(static_cast<uint32_t>(wrv_glass_rtv0_res_id_));
            rit != resources_.end() && rit->second.tex2d) {
          const fs::path out_png = opts.out_dir / "live_pretaa.png";
          saved_pretaa = SaveTexture2DPng(device_.Get(), context_.Get(), rit->second.tex2d.Get(), 0u, out_png);
          if (saved_pretaa) {
            std::cout << std::format("Saved {} (res={} {}x{})\n", out_png.string(), wrv_glass_rtv0_res_id_,
                                     rit->second.meta.width, rit->second.meta.height);
          }
        }
      }
      if (!saved_pretaa && last_pretaa_rtv_id != kInvalidId) {
        DumpRtvToPng(last_pretaa_rtv_id, opts.out_dir / "live_pretaa.png");
      }
      if (ID3D11Texture2D* pc = falcom_wrv::backend::g_backend.probe_colour_tex[0]; pc != nullptr) {
        SaveCubeAtlasPng(pc, 0u, opts.out_dir / "live_probe_front_colour.png");
        D3D11_TEXTURE2D_DESC pd = {};
        pc->GetDesc(&pd);
        if (pd.ArraySize >= 12u) {
          // Remote slot is the last reserved slot in the array (or slot 1 when extra_slots >= 1).
          const uint32_t remote_slot =
              falcom_wrv::backend::g_backend.probe_extra_slots >= 1u
                  ? falcom_wrv::backend::g_backend.probe_extra_slots
                  : 1u;
          if ((remote_slot + 1u) * 6u <= pd.ArraySize) {
            SaveCubeAtlasPng(pc, remote_slot * 6u, opts.out_dir / "live_probe_remote_colour.png");
          }
        }
      }
      if (ID3D11Texture2D* gtex = falcom_wrv::g_forward.frr_glass.texture; gtex != nullptr) {
        SaveTexture2DPng(device_.Get(), context_.Get(), gtex, 0u, opts.out_dir / "live_glass_frr.png");
      }
      if (manifest_.backbuffer_res_id != kInvalidId) {
        auto it = resources_.find(static_cast<uint32_t>(manifest_.backbuffer_res_id));
        if (it != resources_.end() && it->second.tex2d) {
          const fs::path out_png = opts.out_dir / "live_replayed_frame.png";
          const DXGI_FORMAT override_fmt = (manifest_.swapchain_fmt != 0u)
                                               ? static_cast<DXGI_FORMAT>(manifest_.swapchain_fmt)
                                               : DXGI_FORMAT_UNKNOWN;
          UnbindRenderTargets();
          UnbindAllSrvs();
          context_->Flush();
          if (SaveTexture2DPng(device_.Get(), context_.Get(), it->second.tex2d.Get(), 0u, out_png, override_fmt)) {
            std::cout << std::format("Saved {} (res={} {}x{} fmt={})\n", out_png.string(),
                                     manifest_.backbuffer_res_id, it->second.meta.width, it->second.meta.height,
                                     DxgiFormatName(static_cast<uint32_t>(override_fmt)));
          } else {
            std::cerr << "Failed to save live_replayed_frame.png\n";
          }
        } else {
          std::cerr << "Backbuffer resource " << manifest_.backbuffer_res_id << " not found or not a Texture2D\n";
        }
      } else {
        std::cerr << "Warning: manifest has no valid backbuffer_res_id.\n";
      }
    } else {
      last_seq_avg_gpu_ms_ = (gpu_samples > 0u) ? (sum_gpu_ms / static_cast<double>(gpu_samples)) : 0.0;
      last_seq_avg_cpu_ms_ = sum_cpu_ms / static_cast<double>(std::max(1u, total_frames));
    }
    return true;
  }

 public:
  bool ExecuteSequence(const CliOptions& opts) {
    fs::create_directories(opts.out_dir);
    std::vector<fs::path> keyframe_dirs;
    const fs::path seq_txt = opts.sequence_dir / "sequence.txt";
    if (fs::exists(seq_txt)) {
      std::ifstream file(seq_txt);
      std::string line;
      while (std::getline(file, line)) {
        const std::string trimmed = Trim(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;
        std::stringstream ss(trimmed);
        std::string name;
        if (ss >> name) {
          const fs::path dir = opts.sequence_dir / name;
          if (fs::is_directory(dir)) {
            keyframe_dirs.push_back(dir);
          }
        }
      }
    }
    if (keyframe_dirs.empty()) {
      std::error_code ec;
      for (const auto& entry : fs::directory_iterator(opts.sequence_dir, ec)) {
        if (!entry.is_directory()) continue;
        const std::string name = entry.path().filename().string();
        if (name.rfind("frame_", 0u) == 0u) {
          keyframe_dirs.push_back(entry.path());
        }
      }
      std::sort(keyframe_dirs.begin(), keyframe_dirs.end());
    }
    if (keyframe_dirs.empty()) {
      std::cerr << "Error: no keyframes found in " << opts.sequence_dir.string() << "\n";
      return false;
    }

    std::cout << std::format("=== SEQUENCE REPLAY: {} keyframes, {} frames/key ===\n",
                             keyframe_dirs.size(), opts.seq_frames_per_key);
    wrv_live::InitLiveWrv(device_.Get(), context_.Get(), 4u);

    for (size_t k = 0u; k < keyframe_dirs.size(); ++k) {
      const fs::path& key_dir = keyframe_dirs[k];
      std::cout << std::format("\n--- Keyframe {}: {} ---\n", k, key_dir.filename().string());
      if (!LoadFrame(key_dir)) {
        std::cerr << "Failed to load keyframe " << key_dir.string() << "\n";
        return false;
      }
      PreScanWrvCommands();

      CliOptions key_opts = opts;
      key_opts.frame_dir = key_dir;
      key_opts.wrv_live_frames = opts.seq_frames_per_key;
      key_opts.wrv_live_move = false;

      if (!ExecuteLive(key_opts)) {
        std::cerr << "Failed to execute keyframe " << k << "\n";
        return false;
      }

      const std::string prefix = std::format("seq_{}_", k);
      if (manifest_.backbuffer_res_id != kInvalidId) {
        if (auto it = resources_.find(static_cast<uint32_t>(manifest_.backbuffer_res_id));
            it != resources_.end() && it->second.tex2d) {
          const DXGI_FORMAT override_fmt = (manifest_.swapchain_fmt != 0u)
                                               ? static_cast<DXGI_FORMAT>(manifest_.swapchain_fmt)
                                               : DXGI_FORMAT_UNKNOWN;
          UnbindRenderTargets();
          UnbindAllSrvs();
          context_->Flush();
          SaveTexture2DPng(device_.Get(), context_.Get(), it->second.tex2d.Get(), 0u,
                           opts.out_dir / (prefix + "replayed.png"), override_fmt);
        }
      }
      if (ID3D11Texture2D* gtex = falcom_wrv::g_forward.frr_glass.texture; gtex != nullptr) {
        SaveTexture2DPng(device_.Get(), context_.Get(), gtex, 0u,
                         opts.out_dir / (prefix + "glass_frr.png"));
      }
      if (ID3D11Texture2D* pc = falcom_wrv::backend::g_backend.probe_colour_tex[0]; pc != nullptr) {
        SaveCubeAtlasPng(pc, 0u, opts.out_dir / (prefix + "probe_front.png"));
      }
      SaveInGameBackbufferPng(opts.out_dir / (prefix + "in_game.png"));

      const auto& st = falcom_wrv::backend::g_backend;
      std::string probe_state;
      {
        std::shared_lock lock(falcom_wrv::g_runtime_stats.mutex);
        probe_state = falcom_wrv::g_runtime_stats.refl_probe_state;
      }
      std::cout << std::format(
          "[SEQ {} SUMMARY] dir={} cam=({:.2f},{:.2f},{:.2f}) probe={} fill={} swaps={} cpu={:.2f}ms gpu={:.2f}ms\n",
          k, key_dir.filename().string(), wrv_cam_pos_[0], wrv_cam_pos_[1], wrv_cam_pos_[2],
          probe_state, st.probe_fill_active ? 1 : 0, st.probe_swaps,
          last_seq_avg_cpu_ms_, last_seq_avg_gpu_ms_);
    }

    wrv_live::PrintLiveFinalSummary();
    return true;
  }

 private:
  void LoadOptionalBinary(const fs::path& path, std::vector<uint8_t>* out) {
    if (!fs::exists(path)) {
      out->clear();
      return;
    }
    ReadBinaryFile(path, out);
  }

  bool LoadShaders() {
    const fs::path csv_path = frame_dir_ / "shaders.csv";
    if (!fs::exists(csv_path)) {
      std::cerr << "Missing shaders.csv\n";
      return false;
    }
    std::ifstream file(csv_path);
    if (!file) return false;

    std::string line;
    uint32_t loaded = 0u;
    uint32_t failed = 0u;
    while (std::getline(file, line)) {
      const std::string trimmed = Trim(line);
      if (trimmed.empty() || trimmed[0] == '#') continue;

      std::vector<std::string> cols;
      std::stringstream ss(trimmed);
      std::string cell;
      while (std::getline(ss, cell, ',')) {
        cols.push_back(Trim(cell));
      }
      if (cols.size() < 2u) continue;

      uint32_t id = 0u;
      if (!ParseUint32(cols[0], &id)) continue;  // Skip CSV header.

      ShaderStage stage = ShaderStage::VS;
      if (!ParseShaderStage(cols[1], &stage)) {
        std::cerr << "Unknown shader stage '" << cols[1] << "' for shader " << id << "\n";
        ++failed;
        continue;
      }

      const fs::path dxbc_path = frame_dir_ / "shaders" / std::format("sh_{}.dxbc", id);
      ShaderEntry entry;
      entry.id = id;
      entry.stage = stage;
      if (!ReadBinaryFile(dxbc_path, &entry.dxbc) || entry.dxbc.empty()) {
        std::cerr << "Missing DXBC for shader " << id << ": " << dxbc_path.string() << "\n";
        ++failed;
        continue;
      }
      entry.crc32 = ComputeCrc32(entry.dxbc.data(), entry.dxbc.size());

      HRESULT hr = E_FAIL;
      switch (stage) {
        case ShaderStage::VS:
          hr = device_->CreateVertexShader(entry.dxbc.data(), entry.dxbc.size(), nullptr, &entry.vs);
          break;
        case ShaderStage::PS:
          hr = device_->CreatePixelShader(entry.dxbc.data(), entry.dxbc.size(), nullptr, &entry.ps);
          break;
        case ShaderStage::GS:
          hr = device_->CreateGeometryShader(entry.dxbc.data(), entry.dxbc.size(), nullptr, &entry.gs);
          break;
        case ShaderStage::CS:
          hr = device_->CreateComputeShader(entry.dxbc.data(), entry.dxbc.size(), nullptr, &entry.cs);
          break;
      }
      if (FAILED(hr)) {
        std::cerr << std::format("Failed to create shader {} stage {} (hr=0x{:08X})\n",
                                 id, static_cast<uint32_t>(stage), static_cast<uint32_t>(hr));
        ++failed;
        continue;
      }
      if (stage == ShaderStage::VS || stage == ShaderStage::PS) {
        ComPtr<ID3D11ShaderReflection> refl;
        if (SUCCEEDED(D3DReflect(entry.dxbc.data(), entry.dxbc.size(), IID_PPV_ARGS(&refl))) && refl) {
          D3D11_SHADER_DESC sdesc = {};
          if (SUCCEEDED(refl->GetDesc(&sdesc))) {
            for (UINT bi = 0u; bi < sdesc.BoundResources; ++bi) {
              D3D11_SHADER_INPUT_BIND_DESC bdesc = {};
              if (FAILED(refl->GetResourceBindingDesc(bi, &bdesc))) continue;
              if (bdesc.Type == D3D_SIT_CBUFFER && bdesc.Name != nullptr &&
                  std::string_view(bdesc.Name) == "cb_scene") {
                entry.scene_cb_slot = static_cast<int32_t>(bdesc.BindPoint);
              } else if (stage == ShaderStage::PS && bdesc.Type == D3D_SIT_TEXTURE &&
                         bdesc.Dimension == D3D_SRV_DIMENSION_TEXTURE2D && bdesc.BindPoint == 1u) {
                entry.has_tex1 = true;
              }
            }
            if (stage == ShaderStage::VS) {
              bool pos_at_o0 = false;
              int32_t texcoord0_reg = -1;
              for (UINT oi = 0u; oi < sdesc.OutputParameters; ++oi) {
                D3D11_SIGNATURE_PARAMETER_DESC pdesc = {};
                if (FAILED(refl->GetOutputParameterDesc(oi, &pdesc))) continue;
                if (pdesc.SystemValueType == D3D_NAME_POSITION && pdesc.Register == 0u) {
                  pos_at_o0 = true;
                } else if (pdesc.SemanticName != nullptr &&
                           std::string_view(pdesc.SemanticName) == "TEXCOORD" &&
                           pdesc.SemanticIndex == 1u &&
                           (pdesc.Mask & 0x3u) == 0x3u &&
                           pdesc.Register >= 1u && pdesc.Register <= 6u) {
                  texcoord0_reg = static_cast<int32_t>(pdesc.Register);
                }
              }
              if (!pos_at_o0) texcoord0_reg = -1;
              entry.texcoord0_reg = texcoord0_reg;
            }
          }
        }
      }
      if (stage == ShaderStage::PS) {
        if (entry.crc32 == kGlassPsCrc ||
            (DxbcContains(entry.dxbc, "texEnvMap_g") && DisasmContains(entry.dxbc, "u7"))) {
          entry.has_forward_u7 = true;
        }
      }
      shaders_[id] = std::move(entry);
      ++loaded;
    }

    std::cout << std::format("Loaded {} shaders ({} failed).\n", loaded, failed);
    for (const auto& [id, sh] : shaders_) {
      if (sh.stage == ShaderStage::PS &&
          (sh.crc32 == kLightingPsCrc || sh.crc32 == kWaterSsrPsCrc || sh.crc32 == kBillboardPsCrc)) {
        const char* tag = (sh.crc32 == kLightingPsCrc) ? "lighting"
                          : (sh.crc32 == kWaterSsrPsCrc) ? "ssr2_water"
                          : "billboard_ps";
        std::cout << std::format("  PS id={} crc32=0x{:08X} ({})\n", id, sh.crc32, tag);
      } else if (sh.stage == ShaderStage::PS && sh.has_forward_u7) {
        std::cout << std::format("  PS id={} crc32=0x{:08X} (forward_u7)\n", id, sh.crc32);
      }
    }
    return true;
  }

  bool LoadInputLayouts() {
    const fs::path path = frame_dir_ / "input_layouts.bin";
    if (!fs::exists(path)) return true;
    std::vector<uint8_t> data;
    if (!ReadBinaryFile(path, &data) || data.size() < sizeof(uint32_t)) return true;

    size_t offset = 0u;
    uint32_t count = 0u;
    std::memcpy(&count, data.data() + offset, sizeof(count));
    offset += sizeof(count);

    for (uint32_t i = 0u; i < count; ++i) {
      if (offset + sizeof(uint32_t) > data.size()) break;
      uint32_t elem_count = 0u;
      std::memcpy(&elem_count, data.data() + offset, sizeof(elem_count));
      offset += sizeof(elem_count);

      const size_t bytes = static_cast<size_t>(elem_count) * sizeof(InputElementRecord);
      if (offset + bytes > data.size()) break;

      std::vector<InputElementRecord> elems(elem_count);
      if (elem_count > 0u) {
        std::memcpy(elems.data(), data.data() + offset, bytes);
      }
      offset += bytes;
      input_layout_descs_[i] = std::move(elems);
    }

    std::cout << std::format("Loaded {} input layout descriptors.\n", input_layout_descs_.size());
    return true;
  }

  static UINT SanitizeMiscFlags(UINT flags) {
    constexpr UINT kStripMask = D3D11_RESOURCE_MISC_SHARED |
                                D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX |
                                D3D11_RESOURCE_MISC_GDI_COMPATIBLE |
                                D3D11_RESOURCE_MISC_SHARED_NTHANDLE |
                                D3D11_RESOURCE_MISC_RESTRICTED_CONTENT |
                                D3D11_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE |
                                D3D11_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER |
                                D3D11_RESOURCE_MISC_GUARDED;
    return flags & ~kStripMask;
  }

  static bool ParseSubresourceChunks(const std::vector<uint8_t>& blob, std::vector<SubresourceChunk>* out) {
    out->clear();
    size_t offset = 0u;
    while (offset + sizeof(SubresourceChunkHeader) <= blob.size()) {
      SubresourceChunk chunk;
      std::memcpy(&chunk.header, blob.data() + offset, sizeof(chunk.header));
      offset += sizeof(chunk.header);
      if (offset + chunk.header.byte_size > blob.size()) {
        return false;
      }
      chunk.data_offset = offset;
      offset += chunk.header.byte_size;
      out->push_back(chunk);
    }
    return !out->empty();
  }

  bool LoadResources() {
    const fs::path path = frame_dir_ / "resources.bin";
    if (!fs::exists(path)) {
      std::cerr << "Missing resources.bin\n";
      return false;
    }
    std::vector<uint8_t> data;
    if (!ReadBinaryFile(path, &data)) return false;

    std::vector<ResourceMeta> metas;
    if (data.size() >= sizeof(uint32_t)) {
      uint32_t count = 0u;
      std::memcpy(&count, data.data(), sizeof(count));
      if (sizeof(uint32_t) + static_cast<size_t>(count) * sizeof(ResourceMeta) == data.size()) {
        metas.resize(count);
        if (count > 0u) {
          std::memcpy(metas.data(), data.data() + sizeof(uint32_t),
                      static_cast<size_t>(count) * sizeof(ResourceMeta));
        }
      } else if (data.size() % sizeof(ResourceMeta) == 0u) {
        const size_t n = data.size() / sizeof(ResourceMeta);
        metas.resize(n);
        std::memcpy(metas.data(), data.data(), data.size());
      } else {
        std::cerr << "Invalid resources.bin size: " << data.size() << "\n";
        return false;
      }
    }

    uint32_t created = 0u;
    uint32_t failed = 0u;
    for (const ResourceMeta& meta : metas) {
      std::vector<uint8_t> init_blob;
      if (meta.has_initial_data != 0u) {
        bool loaded_shared = false;
        if (const auto bit = blob_map_.find(meta.id); bit != blob_map_.end()) {
          const fs::path shared_path = frame_dir_.parent_path() / "shared" / std::format("blob_{}.bin", bit->second);
          loaded_shared = ReadBinaryFile(shared_path, &init_blob);
        }
        if (!loaded_shared) {
          const fs::path res_path = frame_dir_ / "resources" / std::format("res_{}.bin", meta.id);
          ReadBinaryFile(res_path, &init_blob);
        }
      }

      ResourceEntry entry;
      entry.meta = meta;
      const UINT misc_flags = SanitizeMiscFlags(meta.misc_flags);
      HRESULT hr = E_FAIL;

      switch (static_cast<ResourceKind>(meta.kind)) {
        case ResourceKind::Buffer: {
          D3D11_BUFFER_DESC desc = {};
          desc.ByteWidth = std::max(1u, meta.width);
          desc.Usage = D3D11_USAGE_DEFAULT;
          desc.BindFlags = meta.bind_flags;
          desc.CPUAccessFlags = 0u;
          desc.MiscFlags = misc_flags;
          desc.StructureByteStride = (misc_flags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) ? meta.byte_stride : 0u;

          if (!init_blob.empty() && init_blob.size() >= desc.ByteWidth) {
            D3D11_SUBRESOURCE_DATA init = {};
            init.pSysMem = init_blob.data();
            hr = device_->CreateBuffer(&desc, &init, &entry.buffer);
          } else {
            hr = device_->CreateBuffer(&desc, nullptr, &entry.buffer);
            if (SUCCEEDED(hr) && !init_blob.empty()) {
              std::vector<uint8_t> padded(desc.ByteWidth, 0u);
              std::memcpy(padded.data(), init_blob.data(), std::min(padded.size(), init_blob.size()));
              context_->UpdateSubresource(entry.buffer.Get(), 0u, nullptr, padded.data(), 0u, 0u);
            }
          }
          if (SUCCEEDED(hr)) entry.resource = entry.buffer;
          break;
        }
        case ResourceKind::Texture1D: {
          const uint32_t mips = std::max(1u, meta.mip_levels);
          const uint32_t arr = std::max(1u, meta.depth_or_array);
          D3D11_TEXTURE1D_DESC desc = {};
          desc.Width = std::max(1u, meta.width);
          desc.MipLevels = mips;
          desc.ArraySize = arr;
          desc.Format = static_cast<DXGI_FORMAT>(meta.dxgi_format);
          desc.Usage = D3D11_USAGE_DEFAULT;
          desc.BindFlags = meta.bind_flags;
          desc.CPUAccessFlags = 0u;
          desc.MiscFlags = misc_flags;

          std::vector<SubresourceChunk> chunks;
          const bool has_chunks = !init_blob.empty() && ParseSubresourceChunks(init_blob, &chunks);
          const uint32_t expected_subs = mips * arr;
          if (has_chunks && chunks.size() == expected_subs) {
            std::vector<D3D11_SUBRESOURCE_DATA> subs(expected_subs);
            bool mapping_ok = true;
            for (const SubresourceChunk& ch : chunks) {
              if (ch.header.subresource_index >= expected_subs) {
                mapping_ok = false;
                break;
              }
              D3D11_SUBRESOURCE_DATA& sd = subs[ch.header.subresource_index];
              sd.pSysMem = init_blob.data() + ch.data_offset;
              sd.SysMemPitch = ch.header.row_pitch;
              sd.SysMemSlicePitch = ch.header.slice_pitch;
            }
            hr = device_->CreateTexture1D(&desc, mapping_ok ? subs.data() : nullptr, &entry.tex1d);
          } else {
            hr = device_->CreateTexture1D(&desc, nullptr, &entry.tex1d);
            if (SUCCEEDED(hr) && has_chunks) {
              for (const SubresourceChunk& ch : chunks) {
                context_->UpdateSubresource(entry.tex1d.Get(), ch.header.subresource_index, nullptr,
                                            init_blob.data() + ch.data_offset,
                                            ch.header.row_pitch, ch.header.slice_pitch);
              }
            }
          }
          if (SUCCEEDED(hr)) entry.resource = entry.tex1d;
          break;
        }
        case ResourceKind::Texture2D: {
          const uint32_t mips = std::max(1u, meta.mip_levels);
          const uint32_t arr = std::max(1u, meta.depth_or_array);
          D3D11_TEXTURE2D_DESC desc = {};
          desc.Width = std::max(1u, meta.width);
          desc.Height = std::max(1u, meta.height);
          desc.MipLevels = mips;
          desc.ArraySize = arr;
          desc.Format = static_cast<DXGI_FORMAT>(meta.dxgi_format);
          desc.SampleDesc.Count = std::max(1u, meta.sample_count);
          desc.SampleDesc.Quality = meta.sample_quality;
          desc.Usage = D3D11_USAGE_DEFAULT;
          desc.BindFlags = meta.bind_flags;
          desc.CPUAccessFlags = 0u;
          desc.MiscFlags = misc_flags;

          std::vector<SubresourceChunk> chunks;
          const bool has_chunks = !init_blob.empty() && ParseSubresourceChunks(init_blob, &chunks);
          const uint32_t expected_subs = mips * arr;
          if (has_chunks && chunks.size() == expected_subs && desc.SampleDesc.Count == 1u) {
            std::vector<D3D11_SUBRESOURCE_DATA> subs(expected_subs);
            bool mapping_ok = true;
            for (const SubresourceChunk& ch : chunks) {
              if (ch.header.subresource_index >= expected_subs) {
                mapping_ok = false;
                break;
              }
              D3D11_SUBRESOURCE_DATA& sd = subs[ch.header.subresource_index];
              sd.pSysMem = init_blob.data() + ch.data_offset;
              sd.SysMemPitch = ch.header.row_pitch;
              sd.SysMemSlicePitch = ch.header.slice_pitch;
            }
            hr = device_->CreateTexture2D(&desc, mapping_ok ? subs.data() : nullptr, &entry.tex2d);
          } else {
            hr = device_->CreateTexture2D(&desc, nullptr, &entry.tex2d);
            if (SUCCEEDED(hr) && has_chunks && desc.SampleDesc.Count == 1u) {
              for (const SubresourceChunk& ch : chunks) {
                context_->UpdateSubresource(entry.tex2d.Get(), ch.header.subresource_index, nullptr,
                                            init_blob.data() + ch.data_offset,
                                            ch.header.row_pitch, ch.header.slice_pitch);
              }
            }
          }
          if (SUCCEEDED(hr)) entry.resource = entry.tex2d;
          break;
        }
        case ResourceKind::Texture3D: {
          const uint32_t mips = std::max(1u, meta.mip_levels);
          D3D11_TEXTURE3D_DESC desc = {};
          desc.Width = std::max(1u, meta.width);
          desc.Height = std::max(1u, meta.height);
          desc.Depth = std::max(1u, meta.depth_or_array);
          desc.MipLevels = mips;
          desc.Format = static_cast<DXGI_FORMAT>(meta.dxgi_format);
          desc.Usage = D3D11_USAGE_DEFAULT;
          desc.BindFlags = meta.bind_flags;
          desc.CPUAccessFlags = 0u;
          desc.MiscFlags = misc_flags;

          std::vector<SubresourceChunk> chunks;
          const bool has_chunks = !init_blob.empty() && ParseSubresourceChunks(init_blob, &chunks);
          if (has_chunks && chunks.size() == mips) {
            std::vector<D3D11_SUBRESOURCE_DATA> subs(mips);
            bool mapping_ok = true;
            for (const SubresourceChunk& ch : chunks) {
              if (ch.header.subresource_index >= mips) {
                mapping_ok = false;
                break;
              }
              D3D11_SUBRESOURCE_DATA& sd = subs[ch.header.subresource_index];
              sd.pSysMem = init_blob.data() + ch.data_offset;
              sd.SysMemPitch = ch.header.row_pitch;
              sd.SysMemSlicePitch = ch.header.slice_pitch;
            }
            hr = device_->CreateTexture3D(&desc, mapping_ok ? subs.data() : nullptr, &entry.tex3d);
          } else {
            hr = device_->CreateTexture3D(&desc, nullptr, &entry.tex3d);
            if (SUCCEEDED(hr) && has_chunks) {
              for (const SubresourceChunk& ch : chunks) {
                context_->UpdateSubresource(entry.tex3d.Get(), ch.header.subresource_index, nullptr,
                                            init_blob.data() + ch.data_offset,
                                            ch.header.row_pitch, ch.header.slice_pitch);
              }
            }
          }
          if (SUCCEEDED(hr)) entry.resource = entry.tex3d;
          break;
        }
        default:
          break;
      }

      if (FAILED(hr)) {
        std::cerr << std::format(
            "Failed to create resource {} (kind={} {}x{}x{} mips={} fmt={} bind=0x{:X} hr=0x{:08X})\n",
            meta.id, meta.kind, meta.width, meta.height, meta.depth_or_array, meta.mip_levels,
            meta.dxgi_format, meta.bind_flags, static_cast<uint32_t>(hr));
        ++failed;
        continue;
      }
      resources_[meta.id] = std::move(entry);
      ++created;
    }

    std::cout << std::format("Created {} resources ({} failed).\n", created, failed);
    return true;
  }

  bool LoadViews() {
    const fs::path path = frame_dir_ / "views.bin";
    if (!fs::exists(path)) return true;
    std::vector<uint8_t> data;
    if (!ReadBinaryFile(path, &data)) return false;

    std::vector<ViewRecord> records;
    if (data.size() >= sizeof(uint32_t)) {
      uint32_t count = 0u;
      std::memcpy(&count, data.data(), sizeof(count));
      if (sizeof(uint32_t) + static_cast<size_t>(count) * sizeof(ViewRecord) == data.size()) {
        records.resize(count);
        if (count > 0u) {
          std::memcpy(records.data(), data.data() + sizeof(uint32_t),
                      static_cast<size_t>(count) * sizeof(ViewRecord));
        }
      } else if (data.size() % sizeof(ViewRecord) == 0u) {
        const size_t n = data.size() / sizeof(ViewRecord);
        records.resize(n);
        std::memcpy(records.data(), data.data(), data.size());
      } else {
        std::cerr << "Invalid views.bin size: " << data.size() << "\n";
        return false;
      }
    }

    uint32_t created = 0u;
    uint32_t failed = 0u;
    for (const ViewRecord& rec : records) {
      if (rec.resource_id == kInvalidId) {
        std::cerr << std::format("View {} kind {} has invalid resource_id\n", rec.id, rec.kind);
        ++failed;
        continue;
      }
      auto it = resources_.find(static_cast<uint32_t>(rec.resource_id));
      if (it == resources_.end() || !it->second.resource) {
        std::cerr << std::format("View {} kind {} references missing resource {}\n",
                                 rec.id, rec.kind, rec.resource_id);
        ++failed;
        continue;
      }

      ViewEntry entry;
      entry.record = rec;
      HRESULT hr = E_FAIL;
      switch (static_cast<ViewKind>(rec.kind)) {
        case ViewKind::SRV:
          hr = device_->CreateShaderResourceView(it->second.resource.Get(), &rec.desc.srv, &entry.srv);
          break;
        case ViewKind::RTV:
          hr = device_->CreateRenderTargetView(it->second.resource.Get(), &rec.desc.rtv, &entry.rtv);
          break;
        case ViewKind::DSV:
          hr = device_->CreateDepthStencilView(it->second.resource.Get(), &rec.desc.dsv, &entry.dsv);
          break;
        case ViewKind::UAV:
          hr = device_->CreateUnorderedAccessView(it->second.resource.Get(), &rec.desc.uav, &entry.uav);
          break;
      }

      if (FAILED(hr)) {
        std::cerr << std::format("Failed to create view id={} kind={} res_id={} hr=0x{:08X}\n",
                                 rec.id, rec.kind, rec.resource_id, static_cast<uint32_t>(hr));
        ++failed;
        continue;
      }
      views_[rec.id] = std::move(entry);
      ++created;
    }

    std::cout << std::format("Created {} views ({} failed).\n", created, failed);
    return true;
  }

  template <typename DescT, typename CreateFn>
  bool LoadStateTable(const fs::path& path, const char* label, CreateFn&& create_fn) {
    if (!fs::exists(path)) return true;
    std::vector<uint8_t> data;
    if (!ReadBinaryFile(path, &data) || data.empty()) return true;

    struct IdDesc {
      uint32_t id;
      DescT desc;
    };

    uint32_t created = 0u;
    uint32_t failed = 0u;
    const size_t pair_stride = sizeof(uint32_t) + sizeof(DescT);

    auto handle_entry = [&](uint32_t id, const DescT& desc) {
      if (SUCCEEDED(create_fn(id, desc))) {
        ++created;
      } else {
        ++failed;
      }
    };

    if (data.size() >= sizeof(uint32_t)) {
      uint32_t count = 0u;
      std::memcpy(&count, data.data(), sizeof(count));
      if (sizeof(uint32_t) + static_cast<size_t>(count) * pair_stride == data.size()) {
        size_t offset = sizeof(uint32_t);
        for (uint32_t i = 0u; i < count; ++i) {
          uint32_t id = 0u;
          DescT desc = {};
          std::memcpy(&id, data.data() + offset, sizeof(id));
          offset += sizeof(id);
          std::memcpy(&desc, data.data() + offset, sizeof(desc));
          offset += sizeof(desc);
          handle_entry(id, desc);
        }
      } else if (sizeof(uint32_t) + static_cast<size_t>(count) * sizeof(DescT) == data.size()) {
        size_t offset = sizeof(uint32_t);
        for (uint32_t i = 0u; i < count; ++i) {
          DescT desc = {};
          std::memcpy(&desc, data.data() + offset, sizeof(desc));
          offset += sizeof(desc);
          handle_entry(i, desc);
        }
      } else if (data.size() % sizeof(IdDesc) == 0u) {
        const size_t n = data.size() / sizeof(IdDesc);
        for (size_t i = 0u; i < n; ++i) {
          IdDesc item = {};
          std::memcpy(&item, data.data() + i * sizeof(IdDesc), sizeof(IdDesc));
          handle_entry(item.id, item.desc);
        }
      } else if (data.size() % sizeof(DescT) == 0u) {
        const size_t n = data.size() / sizeof(DescT);
        for (size_t i = 0u; i < n; ++i) {
          DescT desc = {};
          std::memcpy(&desc, data.data() + i * sizeof(DescT), sizeof(DescT));
          handle_entry(static_cast<uint32_t>(i), desc);
        }
      } else {
        std::cerr << std::format("Unexpected {} size: {}\n", label, data.size());
      }
    }

    std::cout << std::format("Created {} {} ({} failed).\n", created, label, failed);
    return true;
  }

  bool LoadSamplers() {
    return LoadStateTable<D3D11_SAMPLER_DESC>(
        frame_dir_ / "samplers.bin", "samplers",
        [this](uint32_t id, const D3D11_SAMPLER_DESC& desc) {
          ComPtr<ID3D11SamplerState> state;
          const HRESULT hr = device_->CreateSamplerState(&desc, &state);
          if (SUCCEEDED(hr)) {
            samplers_[id] = std::move(state);
          } else {
            std::cerr << std::format("CreateSamplerState {} failed (hr=0x{:08X})\n",
                                     id, static_cast<uint32_t>(hr));
          }
          return hr;
        });
  }

  bool LoadBlendStates() {
    return LoadStateTable<D3D11_BLEND_DESC>(
        frame_dir_ / "blend_states.bin", "blend states",
        [this](uint32_t id, const D3D11_BLEND_DESC& desc) {
          ComPtr<ID3D11BlendState> state;
          const HRESULT hr = device_->CreateBlendState(&desc, &state);
          if (SUCCEEDED(hr)) {
            blend_states_[id] = std::move(state);
          } else {
            std::cerr << std::format("CreateBlendState {} failed (hr=0x{:08X})\n",
                                     id, static_cast<uint32_t>(hr));
          }
          return hr;
        });
  }

  bool LoadDepthStencilStates() {
    return LoadStateTable<D3D11_DEPTH_STENCIL_DESC>(
        frame_dir_ / "ds_states.bin", "depth-stencil states",
        [this](uint32_t id, const D3D11_DEPTH_STENCIL_DESC& desc) {
          ComPtr<ID3D11DepthStencilState> state;
          const HRESULT hr = device_->CreateDepthStencilState(&desc, &state);
          if (SUCCEEDED(hr)) {
            ds_states_[id] = std::move(state);
          } else {
            std::cerr << std::format("CreateDepthStencilState {} failed (hr=0x{:08X})\n",
                                     id, static_cast<uint32_t>(hr));
          }
          return hr;
        });
  }

  bool LoadRasterizerStates() {
    return LoadStateTable<D3D11_RASTERIZER_DESC>(
        frame_dir_ / "rs_states.bin", "rasterizer states",
        [this](uint32_t id, const D3D11_RASTERIZER_DESC& desc) {
          ComPtr<ID3D11RasterizerState> state;
          const HRESULT hr = device_->CreateRasterizerState(&desc, &state);
          if (SUCCEEDED(hr)) {
            rs_states_[id] = std::move(state);
          } else {
            std::cerr << std::format("CreateRasterizerState {} failed (hr=0x{:08X})\n",
                                     id, static_cast<uint32_t>(hr));
          }
          return hr;
        });
  }

  ID3D11InputLayout* GetOrCreateInputLayout(int32_t layout_id, int32_t vs_id) {
    if (layout_id == kInvalidId || vs_id == kInvalidId) return nullptr;
    const auto key = std::make_pair(layout_id, vs_id);
    if (auto it = input_layout_cache_.find(key); it != input_layout_cache_.end()) {
      return it->second.Get();
    }
    auto desc_it = input_layout_descs_.find(static_cast<uint32_t>(layout_id));
    auto vs_it = shaders_.find(static_cast<uint32_t>(vs_id));
    if (desc_it == input_layout_descs_.end() || vs_it == shaders_.end() || vs_it->second.dxbc.empty()) {
      return nullptr;
    }

    std::vector<D3D11_INPUT_ELEMENT_DESC> elems;
    elems.reserve(desc_it->second.size());
    for (const InputElementRecord& r : desc_it->second) {
      D3D11_INPUT_ELEMENT_DESC d = {};
      d.SemanticName = r.semantic;
      d.SemanticIndex = r.semantic_index;
      d.Format = static_cast<DXGI_FORMAT>(r.dxgi_format);
      d.InputSlot = r.input_slot;
      d.AlignedByteOffset = r.aligned_byte_offset;
      d.InputSlotClass = static_cast<D3D11_INPUT_CLASSIFICATION>(r.input_slot_class);
      d.InstanceDataStepRate = r.instance_data_step_rate;
      elems.push_back(d);
    }

    ComPtr<ID3D11InputLayout> layout;
    const HRESULT hr = device_->CreateInputLayout(
        elems.data(), static_cast<UINT>(elems.size()),
        vs_it->second.dxbc.data(), vs_it->second.dxbc.size(), &layout);
    if (FAILED(hr)) {
      std::cerr << std::format("CreateInputLayout(layout={}, vs={}) failed (hr=0x{:08X})\n",
                               layout_id, vs_id, static_cast<uint32_t>(hr));
      input_layout_cache_[key] = nullptr;
      return nullptr;
    }
    ID3D11InputLayout* raw = layout.Get();
    input_layout_cache_[key] = std::move(layout);
    return raw;
  }

  ID3D11Buffer* UploadDynamicSlice(DynamicBuffer* slot, UINT bind_flag, uint64_t dyn_offset, uint32_t dyn_size) {
    if (dyn_size == 0u || dyn_offset + dyn_size > dynamic_data_.size()) return nullptr;
    const uint32_t needed = std::max(16u, (dyn_size + 15u) & ~15u);
    if (!slot->buffer || slot->capacity < needed || slot->bind_flag != bind_flag) {
      const uint32_t alloc = std::max(needed, slot->capacity * 2u);
      D3D11_BUFFER_DESC desc = {};
      desc.ByteWidth = alloc;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = bind_flag;
      desc.CPUAccessFlags = 0u;
      slot->buffer.Reset();
      if (FAILED(device_->CreateBuffer(&desc, nullptr, &slot->buffer))) {
        return nullptr;
      }
      slot->capacity = alloc;
      slot->bind_flag = bind_flag;
    }
    D3D11_BOX box = {0u, 0u, 0u, dyn_size, 1u, 1u};
    context_->UpdateSubresource(slot->buffer.Get(), 0u, &box, dynamic_data_.data() + dyn_offset, 0u, 0u);
    return slot->buffer.Get();
  }

  ID3D11Buffer* GetOrCreateCbBuffer(uint32_t stage_idx, uint32_t slot_idx, uint32_t aligned_bytes) {
    auto& buf = cb_pool_[stage_idx][slot_idx];
    if (!buf.buffer || buf.capacity < aligned_bytes) {
      const uint32_t alloc = std::min(kMaxCbBytes, std::max(aligned_bytes, std::max(256u, buf.capacity)));
      D3D11_BUFFER_DESC desc = {};
      desc.ByteWidth = alloc;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      desc.CPUAccessFlags = 0u;
      buf.buffer.Reset();
      if (FAILED(device_->CreateBuffer(&desc, nullptr, &buf.buffer))) {
        return nullptr;
      }
      buf.capacity = alloc;
      buf.bind_flag = D3D11_BIND_CONSTANT_BUFFER;
    }
    return buf.buffer.Get();
  }

  void BindConstantBuffers(ShaderStage stage, const CbBinding (&cbs)[kMaxCbs]) {
    const uint32_t stage_idx = static_cast<uint32_t>(stage);
    std::array<ID3D11Buffer*, kMaxCbs> buffers = {};
    std::array<UINT, kMaxCbs> first_constants = {};
    std::array<UINT, kMaxCbs> num_constants = {};
    bool any_slice = false;

    for (uint32_t slot = 0u; slot < kMaxCbs; ++slot) {
      const CbBinding& cb = cbs[slot];
      if (!cb.valid || cb.data_size == 0u || cb.data_offset + cb.data_size > cb_data_.size()) {
        continue;
      }
      const uint32_t clamped_size = std::min(cb.data_size, kMaxCbBytes);
      const uint32_t aligned = (clamped_size + 15u) & ~15u;
      ID3D11Buffer* gpu_cb = GetOrCreateCbBuffer(stage_idx, slot, aligned);
      if (!gpu_cb) continue;

      const uint32_t cap = cb_pool_[stage_idx][slot].capacity;
      std::memset(cb_upload_scratch_.data(), 0, cap);
      std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + cb.data_offset,
                  std::min(clamped_size, cap));
      if (live_cam_move_active_ && clamped_size >= 112u &&
          ((stage == ShaderStage::PS && slot == 0u) || (stage == ShaderStage::VS && slot == 2u))) {
        float* f = reinterpret_cast<float*>(cb_upload_scratch_.data());
        const float dx = live_cam_offset_[0];
        const float dy = live_cam_offset_[1];
        const float dz = live_cam_offset_[2];
        // view_g (row-major 3x4 at f[0..11]): shift translation column by -R * delta_cam.
        f[3]  -= f[0] * dx + f[1] * dy + f[2] * dz;
        f[7]  -= f[4] * dx + f[5] * dy + f[6] * dz;
        f[11] -= f[8] * dx + f[9] * dy + f[10] * dz;
        // viewInv_g (row-major 3x4 at f[16..27]): shift camera position column by +delta_cam.
        f[19] += dx;
        f[23] += dy;
        f[27] += dz;
      }
      context_->UpdateSubresource(gpu_cb, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);

      buffers[slot] = gpu_cb;
      const bool can_slice = context1_ != nullptr && cb.num_constants > 0u &&
                             (static_cast<uint64_t>(cb.first_constant) + cb.num_constants) * 16u <= cap;
      if (can_slice) {
        first_constants[slot] = cb.first_constant;
        num_constants[slot] = cb.num_constants;
        any_slice = true;
      } else {
        first_constants[slot] = 0u;
        num_constants[slot] = cap / 16u;
      }
    }

    if (any_slice && context1_) {
      switch (stage) {
        case ShaderStage::VS:
          context1_->VSSetConstantBuffers1(0u, kMaxCbs, buffers.data(), first_constants.data(), num_constants.data());
          break;
        case ShaderStage::PS:
          context1_->PSSetConstantBuffers1(0u, kMaxCbs, buffers.data(), first_constants.data(), num_constants.data());
          break;
        case ShaderStage::GS:
          context1_->GSSetConstantBuffers1(0u, kMaxCbs, buffers.data(), first_constants.data(), num_constants.data());
          break;
        case ShaderStage::CS:
          context1_->CSSetConstantBuffers1(0u, kMaxCbs, buffers.data(), first_constants.data(), num_constants.data());
          break;
      }
    } else {
      switch (stage) {
        case ShaderStage::VS:
          context_->VSSetConstantBuffers(0u, kMaxCbs, buffers.data());
          break;
        case ShaderStage::PS:
          context_->PSSetConstantBuffers(0u, kMaxCbs, buffers.data());
          break;
        case ShaderStage::GS:
          context_->GSSetConstantBuffers(0u, kMaxCbs, buffers.data());
          break;
        case ShaderStage::CS:
          context_->CSSetConstantBuffers(0u, kMaxCbs, buffers.data());
          break;
      }
    }
  }

  ID3D11ShaderResourceView* GetSrv(int32_t id) const {
    if (id == kInvalidId) return nullptr;
    auto it = views_.find(static_cast<uint32_t>(id));
    return (it != views_.end()) ? it->second.srv.Get() : nullptr;
  }

  ID3D11RenderTargetView* GetRtv(int32_t id) const {
    if (id == kInvalidId) return nullptr;
    auto it = views_.find(static_cast<uint32_t>(id));
    return (it != views_.end()) ? it->second.rtv.Get() : nullptr;
  }

  ID3D11DepthStencilView* GetDsv(int32_t id) const {
    if (id == kInvalidId) return nullptr;
    auto it = views_.find(static_cast<uint32_t>(id));
    return (it != views_.end()) ? it->second.dsv.Get() : nullptr;
  }

  ID3D11UnorderedAccessView* GetUav(int32_t id) const {
    if (id == kInvalidId) return nullptr;
    auto it = views_.find(static_cast<uint32_t>(id));
    return (it != views_.end()) ? it->second.uav.Get() : nullptr;
  }

  ID3D11Resource* GetResource(int32_t id) const {
    if (id == kInvalidId) return nullptr;
    auto it = resources_.find(static_cast<uint32_t>(id));
    return (it != resources_.end()) ? it->second.resource.Get() : nullptr;
  }

  ID3D11Buffer* GetBuffer(int32_t id) const {
    if (id == kInvalidId) return nullptr;
    auto it = resources_.find(static_cast<uint32_t>(id));
    return (it != resources_.end()) ? it->second.buffer.Get() : nullptr;
  }

  ID3D11SamplerState* GetSampler(int32_t id) const {
    if (id == kInvalidId) return nullptr;
    auto it = samplers_.find(static_cast<uint32_t>(id));
    return (it != samplers_.end()) ? it->second.Get() : nullptr;
  }

  void UnbindAllSrvs() {
    std::array<ID3D11ShaderResourceView*, kMaxSrvs> null_srvs = {};
    context_->VSSetShaderResources(0u, kMaxSrvs, null_srvs.data());
    context_->PSSetShaderResources(0u, kMaxSrvs, null_srvs.data());
    context_->CSSetShaderResources(0u, kMaxSrvs, null_srvs.data());
  }

  void UnbindRenderTargets() {
    std::array<ID3D11RenderTargetView*, kMaxRtvs> null_rtvs = {};
    context_->OMSetRenderTargets(kMaxRtvs, null_rtvs.data(), nullptr);
  }

  void UnbindComputeUavs() {
    std::array<ID3D11UnorderedAccessView*, kMaxUavs> null_uavs = {};
    std::array<UINT, kMaxUavs> init_counts = {};
    context_->CSSetUnorderedAccessViews(0u, kMaxUavs, null_uavs.data(), init_counts.data());
  }

  void ExecClearRtv(const CmdClearRtv& cmd) {
    if (ID3D11RenderTargetView* rtv = GetRtv(cmd.rtv_id)) {
      context_->ClearRenderTargetView(rtv, cmd.color);
    }
  }

  void ExecClearDsv(const CmdClearDsv& cmd) {
    if (ID3D11DepthStencilView* dsv = GetDsv(cmd.dsv_id)) {
      context_->ClearDepthStencilView(dsv, cmd.clear_flags, cmd.depth, static_cast<UINT8>(cmd.stencil));
    }
  }

  void ExecCopyResource(const CmdCopyResource& cmd) {
    ID3D11Resource* src = GetResource(cmd.src_resource_id);
    ID3D11Resource* dst = GetResource(cmd.dst_resource_id);
    if (src && dst) {
      context_->CopyResource(dst, src);
    }
  }

  void ExecDraw(const CmdDraw& cmd, const CliOptions& opts) {
    const uint32_t ps_crc = GetShaderCrc(cmd.ps_id);

    // Quick inspection for glass_angle wrv_frame vs live game:
    if (cmd.draw_index <= 442u) {
      bool is_u7_or_118 = (cmd.ps_id == 118);
      if (auto sit = shaders_.find(static_cast<uint32_t>(cmd.ps_id)); sit != shaders_.end() && sit->second.has_forward_u7) {
        is_u7_or_118 = true;
      }
      if (is_u7_or_118) {
        int32_t rtv0_res = kInvalidId;
        uint32_t rtv0_w = 0u, rtv0_h = 0u, rtv0_fmt = 0u;
        if (cmd.rtv_count > 0u && cmd.rtvs[0] != kInvalidId) {
          if (auto vit = views_.find(static_cast<uint32_t>(cmd.rtvs[0])); vit != views_.end()) {
            rtv0_res = vit->second.record.resource_id;
            if (auto rit = resources_.find(static_cast<uint32_t>(rtv0_res)); rit != resources_.end()) {
              rtv0_w = rit->second.meta.width;
              rtv0_h = rit->second.meta.height;
              rtv0_fmt = rit->second.meta.dxgi_format;
            }
          }
        }
        int32_t dsv_res = kInvalidId;
        if (cmd.dsv_id != kInvalidId) {
          if (auto vit = views_.find(static_cast<uint32_t>(cmd.dsv_id)); vit != views_.end()) {
            dsv_res = vit->second.record.resource_id;
          }
        }
        int blend_en = -1, src_b = -1, dst_b = -1, rt1_mask = -1, depth_w = -1;
        if (auto bs_it = blend_states_.find(static_cast<uint32_t>(cmd.blend_state_id)); bs_it != blend_states_.end()) {
          D3D11_BLEND_DESC bd = {};
          bs_it->second->GetDesc(&bd);
          blend_en = bd.RenderTarget[0].BlendEnable ? 1 : 0;
          src_b = static_cast<int>(bd.RenderTarget[0].SrcBlend);
          dst_b = static_cast<int>(bd.RenderTarget[0].DestBlend);
          rt1_mask = static_cast<int>(bd.IndependentBlendEnable ? bd.RenderTarget[1].RenderTargetWriteMask : bd.RenderTarget[0].RenderTargetWriteMask);
        }
        if (auto ds_it = ds_states_.find(static_cast<uint32_t>(cmd.ds_state_id)); ds_it != ds_states_.end()) {
          D3D11_DEPTH_STENCIL_DESC dd = {};
          ds_it->second->GetDesc(&dd);
          depth_w = static_cast<int>(dd.DepthWriteMask);
        }
        std::cout << std::format(
            "[INSPECT1] draw={} ps_id={} ps_hash=0x{:08X} rtv0=(res={} {}x{} fmt={}[{}]) dsv=(res={}) "
            "blend_en={} src_blend={} dst_blend={} depth_write={} rt1_mask=0x{:X} index_count={}\n",
            cmd.draw_index, cmd.ps_id, ps_crc, rtv0_res, rtv0_w, rtv0_h, rtv0_fmt, DxgiFormatName(rtv0_fmt),
            dsv_res, blend_en, src_b, dst_b, depth_w, rt1_mask, cmd.count);
      }

      if (cmd.draw_index == 348u || cmd.draw_index == 351u) {
        auto print_res = [&](const char* label, int32_t res_id, uint32_t dyn_size, uint64_t dyn_off) {
          if (res_id == kInvalidId && dyn_size == 0u) return;
          if (auto rit = resources_.find(static_cast<uint32_t>(res_id)); rit != resources_.end()) {
            const auto& m = rit->second.meta;
            std::cout << std::format(
                "  [INSPECT2] draw={} {} res={} kind={} Usage={} ByteWidth={} ({}x{}x{}) BindFlags=0x{:X} MiscFlags=0x{:X} CpuAccess=0x{:X} fmt={} dyn_size={} dyn_off={}\n",
                cmd.draw_index, label, res_id, m.kind, m.usage,
                (m.kind == static_cast<uint32_t>(ResourceKind::Buffer)) ? m.width : m.data_bytes,
                m.width, m.height, m.depth_or_array, m.bind_flags, m.misc_flags, m.cpu_access_flags,
                DxgiFormatName(m.dxgi_format), dyn_size, dyn_off);
          } else {
            std::cout << std::format(
                "  [INSPECT2] draw={} {} res={} (not in resources_) dyn_size={} dyn_off={}\n",
                cmd.draw_index, label, res_id, dyn_size, dyn_off);
          }
        };
        std::cout << std::format("[INSPECT2] === DRAW {} (ps_id={} ps_hash=0x{:08X} kind={} count={} first={} voff={}) ===\n",
                                 cmd.draw_index, cmd.ps_id, ps_crc, cmd.draw_kind, cmd.count, cmd.first, cmd.vertex_offset);
        for (uint32_t i = 0u; i < kMaxVbs; ++i) {
          const auto& vb = cmd.vbs[i];
          if (vb.resource_id != kInvalidId || vb.dyn_size > 0u) {
            const std::string lbl = std::format("VB[{}](stride={},off={})", i, vb.stride, vb.offset);
            print_res(lbl.c_str(), vb.resource_id, vb.dyn_size, vb.dyn_offset);
          }
        }
        print_res(std::format("IB(fmt={},off={})", cmd.ib_format, cmd.ib_offset).c_str(),
                  cmd.ib_resource_id, cmd.ib_dyn_size, cmd.ib_dyn_offset);
        for (uint32_t i = 0u; i < kMaxCbs; ++i) {
          if (cmd.vs_cbs[i].valid) {
            std::cout << std::format("  [INSPECT2] draw={} VS_CB[{}] valid=1 ByteWidth={} first_const={} num_const={} (>65536={})\n",
                                     cmd.draw_index, i, cmd.vs_cbs[i].data_size, cmd.vs_cbs[i].first_constant,
                                     cmd.vs_cbs[i].num_constants, cmd.vs_cbs[i].data_size > 65536u ? 1 : 0);
          }
        }
        for (uint32_t i = 0u; i < kMaxCbs; ++i) {
          if (cmd.ps_cbs[i].valid) {
            std::cout << std::format("  [INSPECT2] draw={} PS_CB[{}] valid=1 ByteWidth={} first_const={} num_const={} (>65536={})\n",
                                     cmd.draw_index, i, cmd.ps_cbs[i].data_size, cmd.ps_cbs[i].first_constant,
                                     cmd.ps_cbs[i].num_constants, cmd.ps_cbs[i].data_size > 65536u ? 1 : 0);
          }
        }
        for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
          if (cmd.vs_srvs[i] != kInvalidId) {
            if (auto vit = views_.find(static_cast<uint32_t>(cmd.vs_srvs[i])); vit != views_.end()) {
              print_res(std::format("VS_SRV[{}](srv={})", i, cmd.vs_srvs[i]).c_str(), vit->second.record.resource_id, 0u, 0u);
            }
          }
        }
        for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
          if (cmd.ps_srvs[i] != kInvalidId) {
            if (auto vit = views_.find(static_cast<uint32_t>(cmd.ps_srvs[i])); vit != views_.end()) {
              print_res(std::format("PS_SRV[{}](srv={})", i, cmd.ps_srvs[i]).c_str(), vit->second.record.resource_id, 0u, 0u);
            }
          }
        }
      }

      if (cmd.draw_index >= 348u && cmd.draw_index <= 375u) {
        int32_t rtv0_res = kInvalidId;
        uint32_t rtv0_w = 0u, rtv0_h = 0u;
        if (cmd.rtv_count > 0u && cmd.rtvs[0] != kInvalidId) {
          if (auto vit = views_.find(static_cast<uint32_t>(cmd.rtvs[0])); vit != views_.end()) {
            rtv0_res = vit->second.record.resource_id;
            if (auto rit = resources_.find(static_cast<uint32_t>(rtv0_res)); rit != resources_.end()) {
              rtv0_w = rit->second.meta.width;
              rtv0_h = rit->second.meta.height;
            }
          }
        }
        for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
          if (cmd.ps_srvs[i] != kInvalidId) {
            if (auto vit = views_.find(static_cast<uint32_t>(cmd.ps_srvs[i])); vit != views_.end()) {
              if (vit->second.record.resource_id == 225) {
                std::cout << std::format(
                    "[INSPECT3] draw={} ps_id={} ps_hash=0x{:08X} slot=t{} (srv={}) rtv0=(res={} {}x{})\n",
                    cmd.draw_index, cmd.ps_id, ps_crc, i, cmd.ps_srvs[i], rtv0_res, rtv0_w, rtv0_h);
              }
            }
          }
        }
      }
    }
    if (wrv_enabled_ && wrv_has_lighting_ && cmd.draw_index == wrv_water_draw_index_ && !wrv_water_done_) {
      RunWaterTrace(cmd, opts.out_dir);
      wrv_water_done_ = true;
    }
    if (wrv_enabled_ && wrv_forward_glass_enabled_ && !wrv_glass_done_ && !wrv_glass_draws_.empty()) {
      const int32_t g_dsv_id = wrv_glass_draws_[0].dsv_id;
      const int32_t g_rtv_id = wrv_glass_draws_[0].rtvs[0];
      int32_t g_dsv_res = kInvalidId;
      if (auto dit = views_.find(static_cast<uint32_t>(g_dsv_id)); dit != views_.end()) {
        g_dsv_res = dit->second.record.resource_id;
      }
      int32_t c_dsv_res = kInvalidId;
      if (cmd.dsv_id != kInvalidId) {
        if (auto dit = views_.find(static_cast<uint32_t>(cmd.dsv_id)); dit != views_.end()) {
          c_dsv_res = dit->second.record.resource_id;
        }
      }
      int32_t c_rtv_res = kInvalidId;
      if (cmd.rtv_count > 0u && cmd.rtvs[0] != kInvalidId) {
        if (auto rit = views_.find(static_cast<uint32_t>(cmd.rtvs[0])); rit != views_.end()) {
          c_rtv_res = rit->second.record.resource_id;
        }
      }
      bool depth_write = false;
      bool blend_en = false;
      if (auto ds_it = ds_states_.find(static_cast<uint32_t>(cmd.ds_state_id)); ds_it != ds_states_.end()) {
        D3D11_DEPTH_STENCIL_DESC dd = {};
        ds_it->second->GetDesc(&dd);
        depth_write = dd.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO;
      }
      if (auto bs_it = blend_states_.find(static_cast<uint32_t>(cmd.blend_state_id)); bs_it != blend_states_.end()) {
        D3D11_BLEND_DESC bd = {};
        bs_it->second->GetDesc(&bd);
        blend_en = bd.RenderTarget[0].BlendEnable != FALSE;
      }
      if (cmd.draw_index > wrv_glass_draws_.back().draw_index &&
          (c_dsv_res == g_dsv_res || c_rtv_res == wrv_glass_rtv0_res_id_ ||
           cmd.dsv_id == g_dsv_id || (cmd.rtv_count > 0u && cmd.rtvs[0] == g_rtv_id))) {
        std::cout << std::format(
            "INTERVENING draw {} ps_id={} ps_crc=0x{:08X} rtv0={} (res={}) dsv={} (res={}) depth_write={} blend={}\n",
            cmd.draw_index, cmd.ps_id, ps_crc,
            cmd.rtv_count > 0u ? cmd.rtvs[0] : kInvalidId, c_rtv_res,
            cmd.dsv_id, c_dsv_res, depth_write ? 1 : 0, blend_en ? 1 : 0);
      }
    }
    if (wrv_enabled_ && wrv_forward_glass_enabled_ && !wrv_glass_done_ && !wrv_glass_draws_.empty() &&
        cmd.ps_srvs[0] != kInvalidId) {
      auto vit = views_.find(static_cast<uint32_t>(cmd.ps_srvs[0]));
      if (vit != views_.end() && vit->second.record.resource_id == wrv_glass_rtv0_res_id_) {
        std::cout << std::format("Flushing {} pending forward glass draws before draw {} (PS t0 reads res={}).\n",
                                 wrv_glass_draws_.size(), cmd.draw_index, wrv_glass_rtv0_res_id_);
        RunForwardGlassTrace(opts.out_dir);
        wrv_glass_done_ = true;
      }
    }

    // Clear hazards before binding OM targets and SRVs.
    UnbindAllSrvs();
    UnbindComputeUavs();
    UnbindRenderTargets();

    // Bind OM targets first.
    const uint32_t rtv_count = std::min(cmd.rtv_count, kMaxRtvs);
    std::array<ID3D11RenderTargetView*, kMaxRtvs> rtvs = {};
    for (uint32_t i = 0u; i < rtv_count; ++i) {
      rtvs[i] = GetRtv(cmd.rtvs[i]);
    }
    ID3D11DepthStencilView* dsv = GetDsv(cmd.dsv_id);
    context_->OMSetRenderTargets(rtv_count, rtvs.data(), dsv);

    // Input assembler.
    context_->IASetPrimitiveTopology(static_cast<D3D11_PRIMITIVE_TOPOLOGY>(cmd.topology));
    context_->IASetInputLayout(GetOrCreateInputLayout(cmd.input_layout_id, cmd.vs_id));

    if (cmd.ib_dyn_size > 0u) {
      ID3D11Buffer* ib = UploadDynamicSlice(&dyn_ib_, D3D11_BIND_INDEX_BUFFER, cmd.ib_dyn_offset, cmd.ib_dyn_size);
      context_->IASetIndexBuffer(ib, static_cast<DXGI_FORMAT>(cmd.ib_format), 0u);
    } else if (cmd.ib_resource_id != kInvalidId) {
      ID3D11Buffer* ib = GetBuffer(cmd.ib_resource_id);
      context_->IASetIndexBuffer(ib, static_cast<DXGI_FORMAT>(cmd.ib_format), cmd.ib_offset);
    } else {
      context_->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0u);
    }

    const uint32_t vb_count = std::min(cmd.vb_count, kMaxVbs);
    std::array<ID3D11Buffer*, kMaxVbs> vbs = {};
    std::array<UINT, kMaxVbs> strides = {};
    std::array<UINT, kMaxVbs> offsets = {};
    for (uint32_t i = 0u; i < vb_count; ++i) {
      const VbBinding& vb = cmd.vbs[i];
      strides[i] = vb.stride;
      if (vb.dyn_size > 0u) {
        vbs[i] = UploadDynamicSlice(&dyn_vbs_[i], D3D11_BIND_VERTEX_BUFFER, vb.dyn_offset, vb.dyn_size);
        offsets[i] = 0u;
      } else {
        vbs[i] = GetBuffer(vb.resource_id);
        offsets[i] = vb.offset;
      }
    }
    context_->IASetVertexBuffers(0u, kMaxVbs, vbs.data(), strides.data(), offsets.data());

    // Shaders.
    auto bind_vs = shaders_.find(static_cast<uint32_t>(cmd.vs_id));
    context_->VSSetShader((cmd.vs_id != kInvalidId && bind_vs != shaders_.end()) ? bind_vs->second.vs.Get() : nullptr,
                          nullptr, 0u);
    auto bind_ps = shaders_.find(static_cast<uint32_t>(cmd.ps_id));
    context_->PSSetShader((cmd.ps_id != kInvalidId && bind_ps != shaders_.end()) ? bind_ps->second.ps.Get() : nullptr,
                          nullptr, 0u);
    auto bind_gs = shaders_.find(static_cast<uint32_t>(cmd.gs_id));
    context_->GSSetShader((cmd.gs_id != kInvalidId && bind_gs != shaders_.end()) ? bind_gs->second.gs.Get() : nullptr,
                          nullptr, 0u);

    // Pipeline states.
    ID3D11BlendState* blend = nullptr;
    if (cmd.blend_state_id != kInvalidId) {
      if (auto it = blend_states_.find(static_cast<uint32_t>(cmd.blend_state_id)); it != blend_states_.end()) {
        blend = it->second.Get();
      }
    }
    context_->OMSetBlendState(blend, cmd.blend_factor, cmd.sample_mask);

    ID3D11DepthStencilState* ds = nullptr;
    if (cmd.ds_state_id != kInvalidId) {
      if (auto it = ds_states_.find(static_cast<uint32_t>(cmd.ds_state_id)); it != ds_states_.end()) {
        ds = it->second.Get();
      }
    }
    context_->OMSetDepthStencilState(ds, cmd.stencil_ref);

    ID3D11RasterizerState* rs = nullptr;
    if (cmd.rs_state_id != kInvalidId) {
      if (auto it = rs_states_.find(static_cast<uint32_t>(cmd.rs_state_id)); it != rs_states_.end()) {
        rs = it->second.Get();
      }
    }
    context_->RSSetState(rs);

    // Viewports & scissors.
    const uint32_t vp_count = std::min(cmd.viewport_count, kMaxViewports);
    context_->RSSetViewports(vp_count, (vp_count > 0u) ? cmd.viewports : nullptr);
    const uint32_t sc_count = std::min(cmd.scissor_count, kMaxScissors);
    context_->RSSetScissorRects(sc_count, (sc_count > 0u) ? cmd.scissors : nullptr);

    // Constant buffers.
    BindConstantBuffers(ShaderStage::VS, cmd.vs_cbs);
    BindConstantBuffers(ShaderStage::PS, cmd.ps_cbs);
    BindConstantBuffers(ShaderStage::GS, cmd.gs_cbs);

    // SRVs & samplers.
    std::array<ID3D11ShaderResourceView*, kMaxSrvs> vs_srvs = {};
    std::array<ID3D11ShaderResourceView*, kMaxSrvs> ps_srvs = {};
    std::array<ID3D11SamplerState*, kMaxSamplers> vs_samps = {};
    std::array<ID3D11SamplerState*, kMaxSamplers> ps_samps = {};
    for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
      vs_srvs[i] = GetSrv(cmd.vs_srvs[i]);
      ps_srvs[i] = GetSrv(cmd.ps_srvs[i]);
    }
    for (uint32_t i = 0u; i < kMaxSamplers; ++i) {
      vs_samps[i] = GetSampler(cmd.vs_samplers[i]);
      ps_samps[i] = GetSampler(cmd.ps_samplers[i]);
    }
    context_->VSSetShaderResources(0u, kMaxSrvs, vs_srvs.data());
    context_->PSSetShaderResources(0u, kMaxSrvs, ps_srvs.data());
    if constexpr (kMaxSrvs <= 20u) {
      ID3D11ShaderResourceView* t20_srv = default_t20_3d_srv_.Get();
      context_->PSSetShaderResources(20u, 1u, &t20_srv);
    }
    if constexpr (kMaxSrvs <= 26u) {
      ID3D11ShaderResourceView* t26_srv = default_t26_3d_srv_.Get();
      context_->PSSetShaderResources(26u, 1u, &t26_srv);
    }
    context_->VSSetSamplers(0u, kMaxSamplers, vs_samps.data());
    context_->PSSetSamplers(0u, kMaxSamplers, ps_samps.data());

    // Execute draw call.
    switch (static_cast<DrawKind>(cmd.draw_kind)) {
      case DrawKind::Draw:
        context_->Draw(cmd.count, cmd.first);
        break;
      case DrawKind::DrawIndexed:
        context_->DrawIndexed(cmd.count, cmd.first, cmd.vertex_offset);
        break;
      case DrawKind::DrawInstanced:
        context_->DrawInstanced(cmd.count, cmd.instance_count, cmd.first, cmd.first_instance);
        break;
      case DrawKind::DrawIndexedInstanced:
        context_->DrawIndexedInstanced(cmd.count, cmd.instance_count, cmd.first,
                                       cmd.vertex_offset, cmd.first_instance);
        break;
    }

    if (wrv_enabled_ && wrv_has_lighting_ && cmd.draw_index < wrv_lighting_draw_index_ &&
        IsMainGbufferDraw(cmd)) {
      if (!opts.keep_billboard && ps_crc == kBillboardPsCrc) {
        ++wrv_skipped_billboards_;
      } else {
        CaptureDrawIntoProbe(cmd);
      }
    }

    // Re-run only for DumpRtvToPng after Flush; notice in ExecDraw draw 916 may clear/blend earlier.
    // Check raw half-float stats inside SaveTexture2DPng too.
    if (wrv_enabled_ && wrv_has_lighting_ && cmd.draw_index == wrv_lighting_draw_index_ && !wrv_colour_done_) {
      wrv_lighting_cmd_ = cmd;
      if (opts.has_dump_draw && cmd.draw_index == opts.dump_draw && cmd.rtv_count > 0u) {
        DumpRtvToPng(cmd.rtvs[0], opts.out_dir / std::format("draw_{}_rtv0.png", cmd.draw_index));
      }
      RunProbeColourAndMips(cmd, opts.out_dir);
      wrv_colour_done_ = true;
    } else if (opts.has_dump_draw && cmd.draw_index == opts.dump_draw && cmd.rtv_count > 0u) {
      DumpRtvToPng(cmd.rtvs[0], opts.out_dir / std::format("draw_{}_rtv0.png", cmd.draw_index));
    }

    if (wrv_enabled_ && wrv_planar_ref_enabled_ && !wrv_glass_done_ && wrv_has_lighting_ &&
        cmd.draw_index > wrv_lighting_draw_index_ && !IsForwardGlassDraw(cmd) &&
        cmd.rtv_count > 0u && cmd.dsv_id != kInvalidId && cmd.vs_id != kInvalidId && cmd.ps_id != kInvalidId) {
      wrv_post_lighting_draws_.push_back(cmd);
    }

    if (wrv_enabled_ && wrv_forward_glass_enabled_ && !wrv_glass_done_ && wrv_has_lighting_ &&
        cmd.draw_index > wrv_lighting_draw_index_ && IsForwardGlassDraw(cmd)) {
      auto vit = views_.find(static_cast<uint32_t>(cmd.rtvs[0]));
      if (vit != views_.end()) {
        if (wrv_glass_draws_.empty()) {
          wrv_glass_rtv0_res_id_ = vit->second.record.resource_id;
        }
        if (vit->second.record.resource_id == wrv_glass_rtv0_res_id_) {
          wrv_glass_draws_.push_back(cmd);
        }
      }
    }
  }

  void ExecDispatch(const CmdDispatch& cmd) {
    UnbindRenderTargets();
    UnbindAllSrvs();
    UnbindComputeUavs();

    auto cs_it = shaders_.find(static_cast<uint32_t>(cmd.cs_id));
    if (cmd.cs_id == kInvalidId || cs_it == shaders_.end() || !cs_it->second.cs) return;
    context_->CSSetShader(cs_it->second.cs.Get(), nullptr, 0u);

    BindConstantBuffers(ShaderStage::CS, cmd.cs_cbs);

    std::array<ID3D11ShaderResourceView*, kMaxSrvs> srvs = {};
    for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
      srvs[i] = GetSrv(cmd.cs_srvs[i]);
    }
    context_->CSSetShaderResources(0u, kMaxSrvs, srvs.data());

    std::array<ID3D11UnorderedAccessView*, kMaxUavs> uavs = {};
    std::array<UINT, kMaxUavs> init_counts = {};
    for (uint32_t i = 0u; i < kMaxUavs; ++i) {
      uavs[i] = GetUav(cmd.cs_uavs[i]);
      init_counts[i] = cmd.cs_uav_counts[i];
    }
    context_->CSSetUnorderedAccessViews(0u, kMaxUavs, uavs.data(), init_counts.data());

    std::array<ID3D11SamplerState*, kMaxSamplers> samps = {};
    for (uint32_t i = 0u; i < kMaxSamplers; ++i) {
      samps[i] = GetSampler(cmd.cs_samplers[i]);
    }
    context_->CSSetSamplers(0u, kMaxSamplers, samps.data());

    context_->Dispatch(cmd.gx, cmd.gy, cmd.gz);

    UnbindComputeUavs();
    UnbindAllSrvs();
  }

  void RecordPass(const CmdDraw& cmd, std::vector<PassSummary>* passes) const {
    const int32_t rtv0 = (cmd.rtv_count > 0u) ? cmd.rtvs[0] : kInvalidId;
    const int32_t dsv = cmd.dsv_id;
    if (!passes->empty() && passes->back().rtv0_id == rtv0 && passes->back().dsv_id == dsv) {
      passes->back().last_draw = cmd.draw_index;
      passes->back().draw_count += 1u;
      return;
    }

    PassSummary p;
    p.pass_index = static_cast<uint32_t>(passes->size());
    p.first_draw = cmd.draw_index;
    p.last_draw = cmd.draw_index;
    p.draw_count = 1u;
    p.rtv0_id = rtv0;
    p.dsv_id = dsv;

    const int32_t ref_view = (rtv0 != kInvalidId) ? rtv0 : dsv;
    if (ref_view != kInvalidId) {
      auto vit = views_.find(static_cast<uint32_t>(ref_view));
      if (vit != views_.end()) {
        p.format = (rtv0 != kInvalidId) ? static_cast<uint32_t>(vit->second.record.desc.rtv.Format)
                                        : static_cast<uint32_t>(vit->second.record.desc.dsv.Format);
        auto rit = resources_.find(static_cast<uint32_t>(vit->second.record.resource_id));
        if (rit != resources_.end()) {
          p.width = rit->second.meta.width;
          p.height = rit->second.meta.height;
          if (p.format == 0u) p.format = rit->second.meta.dxgi_format;
        }
      }
    }
    passes->push_back(p);
  }

  static void PrintPasses(const std::vector<PassSummary>& passes) {
    std::cout << "\nPass   Draws           Count   RTV0   DSV    Resolution   Format\n";
    std::cout << "----------------------------------------------------------------------------\n";
    for (const PassSummary& p : passes) {
      const std::string range = std::format("{}..{}", p.first_draw, p.last_draw);
      const std::string res = (p.width > 0u && p.height > 0u)
                                  ? std::format("{}x{}", p.width, p.height)
                                  : "-";
      std::cout << std::format("{:<6} {:<15} {:<7} {:<6} {:<6} {:<12} {} ({})\n",
                               p.pass_index, range, p.draw_count, p.rtv0_id, p.dsv_id,
                               res, DxgiFormatName(p.format), p.format);
    }
    std::cout << "\n";
  }

  bool DumpRtvToPng(int32_t rtv_id, const fs::path& out_path) {
    if (rtv_id == kInvalidId) return false;
    auto vit = views_.find(static_cast<uint32_t>(rtv_id));
    if (vit == views_.end()) return false;
    auto rit = resources_.find(static_cast<uint32_t>(vit->second.record.resource_id));
    if (rit == resources_.end() || !rit->second.tex2d) return false;
    DXGI_FORMAT fmt = static_cast<DXGI_FORMAT>(vit->second.record.desc.rtv.Format);
    if (fmt == DXGI_FORMAT_UNKNOWN) {
      fmt = static_cast<DXGI_FORMAT>(rit->second.meta.dxgi_format);
    }
    std::cout << std::format("DumpRtvToPng: rtv={} res={} {}x{} fmt={} ({})\n",
                             rtv_id, vit->second.record.resource_id,
                             rit->second.meta.width, rit->second.meta.height,
                             DxgiFormatName(static_cast<uint32_t>(fmt)), static_cast<uint32_t>(fmt));
    UINT subresource = 0u;
    const auto& rtv_desc = vit->second.record.desc.rtv;
    if (rtv_desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) {
      subresource = rtv_desc.Texture2D.MipSlice;
    } else if (rtv_desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY) {
      subresource = D3D11CalcSubresource(rtv_desc.Texture2DArray.MipSlice,
                                         rtv_desc.Texture2DArray.FirstArraySlice,
                                         std::max(1u, rit->second.meta.mip_levels));
    }
    UnbindRenderTargets();
    UnbindAllSrvs();
    context_->Flush();
    const bool ok = SaveTexture2DPng(device_.Get(), context_.Get(), rit->second.tex2d.Get(), subresource, out_path, fmt);
    if (ok) {
      std::cout << "Saved " << out_path.string() << "\n";
    }
    return ok;
  }

  bool WriteOutputs(const CliOptions& opts) {
    fs::create_directories(opts.out_dir);
    bool ok = true;

    // Save replayed backbuffer.
    if (manifest_.backbuffer_res_id != kInvalidId) {
      auto it = resources_.find(static_cast<uint32_t>(manifest_.backbuffer_res_id));
      if (it != resources_.end() && it->second.tex2d) {
        const fs::path out_png = opts.out_dir / (opts.wrv_remote_probe ? "remote_replayed_frame.png" : "replayed_frame.png");
        const DXGI_FORMAT override_fmt = (manifest_.swapchain_fmt != 0u)
                                             ? static_cast<DXGI_FORMAT>(manifest_.swapchain_fmt)
                                             : DXGI_FORMAT_UNKNOWN;
        if (SaveTexture2DPng(device_.Get(), context_.Get(), it->second.tex2d.Get(), 0u, out_png, override_fmt)) {
          std::cout << "Saved " << out_png.string() << "\n";
        } else {
          std::cerr << "Failed to save replayed_frame.png\n";
          ok = false;
        }
      } else {
        std::cerr << "Backbuffer resource " << manifest_.backbuffer_res_id << " not found or not a Texture2D\n";
        ok = false;
      }
    } else {
      std::cerr << "Warning: manifest has no valid backbuffer_res_id.\n";
    }

    SaveInGameBackbufferPng(opts.out_dir / "in_game_backbuffer.png");
    return ok;
  }

  bool SaveInGameBackbufferPng(const fs::path& out_png) {
    // Convert optional in_game_backbuffer.bin -> PNG.
    // Format from wrv_frame_capture.hpp: 16-byte header {width, height, slices, dxgi_format} + tightly packed rows.
    const fs::path ingame_bin = frame_dir_ / "in_game_backbuffer.bin";
    if (!fs::exists(ingame_bin)) return false;
    std::vector<uint8_t> raw;
    if (!ReadBinaryFile(ingame_bin, &raw) || raw.size() < 16u) return false;
    uint32_t hdr[4] = {};
    std::memcpy(hdr, raw.data(), sizeof(hdr));
    const uint32_t img_w = hdr[0] > 0u ? hdr[0] : manifest_.swapchain_w;
    const uint32_t img_h = hdr[1] > 0u ? hdr[1] : manifest_.swapchain_h;
    const DXGI_FORMAT fmt = static_cast<DXGI_FORMAT>(hdr[3] > 0u ? hdr[3] : manifest_.swapchain_fmt);
    const uint32_t bpp = DxgiBytesPerPixel(fmt);
    const size_t tight_pitch = static_cast<size_t>(img_w) * bpp;
    const size_t tight_size = tight_pitch * img_h;
    const uint8_t* px_ptr = raw.data() + 16u;
    if (bpp > 0u && img_w > 0u && img_h > 0u && raw.size() >= 16u + tight_size) {
      std::vector<uint8_t> bgra;
      if (ConvertPixelsToBgra8(px_ptr, tight_pitch, img_w, img_h, fmt, &bgra) &&
          SavePngBgra8(out_png, img_w, img_h, bgra)) {
        std::cout << "Saved " << out_png.string() << "\n";
        return true;
      }
    } else if (bpp > 0u && manifest_.swapchain_w > 0u && manifest_.swapchain_h > 0u &&
               raw.size() >= static_cast<size_t>(manifest_.swapchain_w) * manifest_.swapchain_h * bpp) {
      const size_t fallback_pitch = static_cast<size_t>(manifest_.swapchain_w) * bpp;
      std::vector<uint8_t> bgra;
      if (ConvertPixelsToBgra8(raw.data(), fallback_pitch, manifest_.swapchain_w, manifest_.swapchain_h,
                               static_cast<DXGI_FORMAT>(manifest_.swapchain_fmt), &bgra) &&
          SavePngBgra8(out_png, manifest_.swapchain_w, manifest_.swapchain_h, bgra)) {
        std::cout << "Saved " << out_png.string() << "\n";
        return true;
      }
    }
    return false;
  }

  static bool DxbcContains(const std::vector<uint8_t>& dxbc, std::string_view needle) {
    if (dxbc.size() < needle.size() || needle.empty()) return false;
    const auto it = std::search(dxbc.begin(), dxbc.end(), needle.begin(), needle.end());
    return it != dxbc.end();
  }

  static bool DisasmContains(const std::vector<uint8_t>& dxbc, std::string_view needle) {
    if (dxbc.empty() || needle.empty()) return false;
    ComPtr<ID3DBlob> disasm;
    if (FAILED(D3DDisassemble(dxbc.data(), dxbc.size(), 0u, nullptr, &disasm)) || !disasm) return false;
    const std::string_view text(static_cast<const char*>(disasm->GetBufferPointer()),
                                disasm->GetBufferSize());
    return text.find(needle) != std::string_view::npos;
  }

  uint32_t GetShaderCrc(int32_t shader_id) const {
    if (shader_id == kInvalidId) return 0u;
    auto it = shaders_.find(static_cast<uint32_t>(shader_id));
    return (it != shaders_.end()) ? it->second.crc32 : 0u;
  }

  bool ReadCbFloats(const CbBinding& cb, uint32_t start_float, uint32_t count, float* out) const {
    if (!cb.valid || cb.data_offset + cb.data_size > cb_data_.size()) return false;
    const uint32_t first_float = cb.first_constant * 4u;
    if (start_float < first_float) return false;
    const uint32_t rel_float = start_float - first_float;
    const uint32_t avail_floats = cb.data_size / 4u;
    if (rel_float + count > avail_floats) return false;
    std::memcpy(out, cb_data_.data() + cb.data_offset + static_cast<size_t>(rel_float) * 4u,
                static_cast<size_t>(count) * 4u);
    return true;
  }

  bool CompileHlslFile(const fs::path& path, const char* entry, const char* target,
                       ComPtr<ID3DBlob>* out_blob) const {
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                          entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u,
                                          out_blob->GetAddressOf(), &errors);
    if (FAILED(hr)) {
      std::cerr << std::format("D3DCompileFromFile failed for {} ({}): hr=0x{:08X}\n",
                               path.string(), entry, static_cast<uint32_t>(hr));
      if (errors && errors->GetBufferPointer()) {
        std::cerr << std::string_view(static_cast<const char*>(errors->GetBufferPointer()),
                                      errors->GetBufferSize()) << "\n";
      }
      return false;
    }
    return true;
  }

  bool InitWrv(const fs::path& shader_dir) {
    ComPtr<ID3DBlob> ps_blob, col_blob, mips_blob, water_blob, gs_blob, gs_err;
    if (!CompileHlslFile(shader_dir / "wrv_probe_capture.ps_5_0.hlsl", "main", "ps_5_0", &ps_blob) ||
        !CompileHlslFile(shader_dir / "wrv_probe_colour.cs_5_0.hlsl", "main", "cs_5_0", &col_blob) ||
        !CompileHlslFile(shader_dir / "wrv_probe_colour_mips.cs_5_0.hlsl", "main", "cs_5_0", &mips_blob) ||
        !CompileHlslFile(shader_dir / "wrv_water_trace.cs_5_0.hlsl", "main", "cs_5_0", &water_blob)) {
      return false;
    }
    const HRESULT hr_gs = D3DCompile(kWrvProbeCameraGsSource, sizeof(kWrvProbeCameraGsSource) - 1u,
                                     "WrvProbeCameraGS.hlsl", nullptr, nullptr,
                                     "WrvProbeCameraGS", "gs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u,
                                     &gs_blob, &gs_err);
    if (FAILED(hr_gs)) {
      std::cerr << std::format("D3DCompile failed for WrvProbeCameraGS: hr=0x{:08X}\n",
                               static_cast<uint32_t>(hr_gs));
      if (gs_err && gs_err->GetBufferPointer()) {
        std::cerr << std::string_view(static_cast<const char*>(gs_err->GetBufferPointer()),
                                      gs_err->GetBufferSize()) << "\n";
      }
      return false;
    }

    if (FAILED(device_->CreateGeometryShader(gs_blob->GetBufferPointer(), gs_blob->GetBufferSize(), nullptr, &wrv_gs_)) ||
        FAILED(device_->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &wrv_probe_ps_)) ||
        FAILED(device_->CreateComputeShader(col_blob->GetBufferPointer(), col_blob->GetBufferSize(), nullptr, &wrv_probe_col_cs_)) ||
        FAILED(device_->CreateComputeShader(mips_blob->GetBufferPointer(), mips_blob->GetBufferSize(), nullptr, &wrv_probe_mips_cs_)) ||
        FAILED(device_->CreateComputeShader(water_blob->GetBufferPointer(), water_blob->GetBufferSize(), nullptr, &wrv_water_cs_))) {
      std::cerr << "Failed to create one or more WRV shaders.\n";
      return false;
    }

    // Compile WrvProbeCameraUvReg1GS..6GS matching wrv_voxelize_gs.hpp.
    for (uint32_t reg = 1u; reg <= 6u; ++reg) {
      const std::string entry_name = std::format("WrvProbeCameraUvReg{}GS", reg);
      ComPtr<ID3DBlob> uv_blob, uv_err;
      const HRESULT hr_uv = D3DCompile(kWrvProbeCameraGsSource, sizeof(kWrvProbeCameraGsSource) - 1u,
                                       "WrvProbeCameraGS.hlsl", nullptr, nullptr,
                                       entry_name.c_str(), "gs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u,
                                       &uv_blob, &uv_err);
      if (FAILED(hr_uv)) {
        std::cerr << std::format("D3DCompile failed for {}: hr=0x{:08X}\n",
                                 entry_name, static_cast<uint32_t>(hr_uv));
        if (uv_err && uv_err->GetBufferPointer()) {
          std::cerr << std::string_view(static_cast<const char*>(uv_err->GetBufferPointer()),
                                        uv_err->GetBufferSize()) << "\n";
        }
        return false;
      }
      if (FAILED(device_->CreateGeometryShader(uv_blob->GetBufferPointer(), uv_blob->GetBufferSize(),
                                               nullptr, &wrv_uv_gs_[reg - 1u]))) {
        std::cerr << "Failed to create " << entry_name << "\n";
        return false;
      }
    }

    // StructuredBuffer<WrvCachedLamp> for PS t3 in wrv_probe_capture.ps_5_0.hlsl.
    {
      D3D11_BUFFER_DESC ldesc = {};
      ldesc.ByteWidth = kWrvLampCapacity * static_cast<UINT>(sizeof(WrvCachedLamp));
      ldesc.Usage = D3D11_USAGE_DEFAULT;
      ldesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      ldesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      ldesc.StructureByteStride = static_cast<UINT>(sizeof(WrvCachedLamp));
      std::vector<WrvCachedLamp> empty_lamps(kWrvLampCapacity);
      D3D11_SUBRESOURCE_DATA init = {empty_lamps.data(), 0u, 0u};
      if (FAILED(device_->CreateBuffer(&ldesc, &init, &lamp_buffer_))) {
        std::cerr << "Failed to create WRV lamp buffer.\n";
        return false;
      }
      D3D11_SHADER_RESOURCE_VIEW_DESC lsrv = {};
      lsrv.Format = DXGI_FORMAT_UNKNOWN;
      lsrv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
      lsrv.Buffer.FirstElement = 0u;
      lsrv.Buffer.NumElements = kWrvLampCapacity;
      if (FAILED(device_->CreateShaderResourceView(lamp_buffer_.Get(), &lsrv, &lamp_srv_))) {
        std::cerr << "Failed to create WRV lamp SRV.\n";
        return false;
      }
    }

    // 6-face R32_UINT probe depth/normal texture.
    D3D11_TEXTURE2D_DESC depth_u32_desc = {};
    depth_u32_desc.Width = kProbeRes;
    depth_u32_desc.Height = kProbeRes;
    depth_u32_desc.MipLevels = 1u;
    depth_u32_desc.ArraySize = 6u;
    depth_u32_desc.Format = DXGI_FORMAT_R32_UINT;
    depth_u32_desc.SampleDesc.Count = 1u;
    depth_u32_desc.Usage = D3D11_USAGE_DEFAULT;
    depth_u32_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(device_->CreateTexture2D(&depth_u32_desc, nullptr, &probe_depth_u32_))) return false;
    if (FAILED(device_->CreateShaderResourceView(probe_depth_u32_.Get(), nullptr, &probe_depth_u32_srv_))) return false;
    if (FAILED(device_->CreateUnorderedAccessView(probe_depth_u32_.Get(), nullptr, &probe_depth_u32_uav_))) return false;

    // 6-face RGBA16F probe colour texture with full mip chain (512 -> 1).
    D3D11_TEXTURE2D_DESC col_desc = {};
    col_desc.Width = kProbeRes;
    col_desc.Height = kProbeRes;
    col_desc.MipLevels = kProbeMips;
    col_desc.ArraySize = 6u;
    col_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    col_desc.SampleDesc.Count = 1u;
    col_desc.Usage = D3D11_USAGE_DEFAULT;
    col_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(device_->CreateTexture2D(&col_desc, nullptr, &probe_colour_))) return false;
    if (FAILED(device_->CreateShaderResourceView(probe_colour_.Get(), nullptr, &probe_colour_srv_))) return false;

    D3D11_RENDER_TARGET_VIEW_DESC col_rtv_desc = {};
    col_rtv_desc.Format = col_desc.Format;
    col_rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
    col_rtv_desc.Texture2DArray.MipSlice = 0u;
    col_rtv_desc.Texture2DArray.FirstArraySlice = 0u;
    col_rtv_desc.Texture2DArray.ArraySize = 6u;
    if (FAILED(device_->CreateRenderTargetView(probe_colour_.Get(), &col_rtv_desc, &probe_colour_rtv_))) return false;

    probe_colour_mip_srvs_.resize(kProbeMips);
    probe_colour_mip_uavs_.resize(kProbeMips);
    for (uint32_t mip = 0u; mip < kProbeMips; ++mip) {
      D3D11_SHADER_RESOURCE_VIEW_DESC msrv = {};
      msrv.Format = col_desc.Format;
      msrv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
      msrv.Texture2DArray.MostDetailedMip = mip;
      msrv.Texture2DArray.MipLevels = 1u;
      msrv.Texture2DArray.FirstArraySlice = 0u;
      msrv.Texture2DArray.ArraySize = 6u;
      if (FAILED(device_->CreateShaderResourceView(probe_colour_.Get(), &msrv, &probe_colour_mip_srvs_[mip]))) {
        return false;
      }
      D3D11_UNORDERED_ACCESS_VIEW_DESC muav = {};
      muav.Format = col_desc.Format;
      muav.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
      muav.Texture2DArray.MipSlice = mip;
      muav.Texture2DArray.FirstArraySlice = 0u;
      muav.Texture2DArray.ArraySize = 6u;
      if (FAILED(device_->CreateUnorderedAccessView(probe_colour_.Get(), &muav, &probe_colour_mip_uavs_[mip]))) {
        return false;
      }
    }

    // 6-face D24_UNORM_S8_UINT probe depth buffer.
    D3D11_TEXTURE2D_DESC dsv_tex_desc = {};
    dsv_tex_desc.Width = kProbeRes;
    dsv_tex_desc.Height = kProbeRes;
    dsv_tex_desc.MipLevels = 1u;
    dsv_tex_desc.ArraySize = 6u;
    dsv_tex_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsv_tex_desc.SampleDesc.Count = 1u;
    dsv_tex_desc.Usage = D3D11_USAGE_DEFAULT;
    dsv_tex_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(device_->CreateTexture2D(&dsv_tex_desc, nullptr, &probe_dsv_tex_))) return false;
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = {};
    dsv_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsv_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
    dsv_desc.Texture2DArray.MipSlice = 0u;
    dsv_desc.Texture2DArray.FirstArraySlice = 0u;
    dsv_desc.Texture2DArray.ArraySize = 6u;
    if (FAILED(device_->CreateDepthStencilView(probe_dsv_tex_.Get(), &dsv_desc, &probe_dsv_))) return false;

    // Constant buffers.
    auto make_cb = [&](uint32_t bytes, ComPtr<ID3D11Buffer>* out) {
      D3D11_BUFFER_DESC bd = {};
      bd.ByteWidth = (bytes + 15u) & ~15u;
      bd.Usage = D3D11_USAGE_DEFAULT;
      bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      return SUCCEEDED(device_->CreateBuffer(&bd, nullptr, out->GetAddressOf()));
    };
    if (!make_cb(sizeof(WrvProbeCb), &cb_probe_) ||
        !make_cb(sizeof(WrvClipmapCb), &cb_clipmap_) ||
        !make_cb(sizeof(WrvPassCb), &cb_pass_) ||
        !make_cb(sizeof(WrvReflectionCb), &cb_refl_)) {
      return false;
    }

    // Pipeline states.
    D3D11_RASTERIZER_DESC rs = {};
    rs.FillMode = D3D11_FILL_SOLID;
    rs.CullMode = D3D11_CULL_NONE;
    rs.DepthClipEnable = TRUE;
    if (FAILED(device_->CreateRasterizerState(&rs, &wrv_rs_))) return false;

    D3D11_RASTERIZER_DESC planar_rs = rs;
    planar_rs.CullMode = D3D11_CULL_FRONT;
    if (FAILED(device_->CreateRasterizerState(&planar_rs, &wrv_planar_rs_))) return false;

    D3D11_DEPTH_STENCIL_DESC ds = {};
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    if (FAILED(device_->CreateDepthStencilState(&ds, &wrv_ds_))) return false;

    D3D11_BLEND_DESC bs = {};
    bs.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&bs, &wrv_bs_))) return false;

    D3D11_SAMPLER_DESC ls = {};
    ls.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    ls.AddressU = ls.AddressV = ls.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    ls.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&ls, &wrv_linear_samp_))) return false;

    D3D11_SAMPLER_DESC ps = ls;
    ps.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(device_->CreateSamplerState(&ps, &wrv_point_samp_))) return false;

    if (wrv_forward_glass_enabled_) {
      ComPtr<ID3DBlob> glass_trace_blob, glass_filter_blob;
      if (!CompileHlslFile(shader_dir / "wrv_forward_trace.cs_5_0.hlsl", "main", "cs_5_0", &glass_trace_blob) ||
          !CompileHlslFile(shader_dir / "wrv_forward_filter.cs_5_0.hlsl", "main", "cs_5_0", &glass_filter_blob)) {
        return false;
      }
      if (FAILED(device_->CreateComputeShader(glass_trace_blob->GetBufferPointer(),
                                              glass_trace_blob->GetBufferSize(), nullptr, &wrv_glass_trace_cs_)) ||
          FAILED(device_->CreateComputeShader(glass_filter_blob->GetBufferPointer(),
                                              glass_filter_blob->GetBufferSize(), nullptr, &wrv_glass_filter_cs_))) {
        std::cerr << "Failed to create WRV forward glass compute shaders.\n";
        return false;
      }
      D3D11_DEPTH_STENCIL_DESC gds = {};
      gds.DepthEnable = TRUE;
      gds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
      gds.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
      if (FAILED(device_->CreateDepthStencilState(&gds, &wrv_glass_ds_ge_))) return false;
      gds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
      if (FAILED(device_->CreateDepthStencilState(&gds, &wrv_glass_ds_le_))) return false;
    }

    if (wrv_remote_probe_enabled_) {
      ComPtr<ID3DBlob> remote_target_blob;
      if (!CompileHlslFile(shader_dir / "wrv_probe_remote_target.cs_5_0.hlsl", "main", "cs_5_0",
                           &remote_target_blob)) {
        return false;
      }
      if (FAILED(device_->CreateComputeShader(remote_target_blob->GetBufferPointer(),
                                              remote_target_blob->GetBufferSize(), nullptr,
                                              &wrv_remote_target_cs_))) {
        std::cerr << "Failed to create wrv_probe_remote_target compute shader.\n";
        return false;
      }

      // Remote 6-face probe textures.
      if (FAILED(device_->CreateTexture2D(&depth_u32_desc, nullptr, &remote_probe_depth_u32_)) ||
          FAILED(device_->CreateShaderResourceView(remote_probe_depth_u32_.Get(), nullptr, &remote_probe_depth_u32_srv_)) ||
          FAILED(device_->CreateUnorderedAccessView(remote_probe_depth_u32_.Get(), nullptr, &remote_probe_depth_u32_uav_)) ||
          FAILED(device_->CreateTexture2D(&col_desc, nullptr, &remote_probe_colour_)) ||
          FAILED(device_->CreateShaderResourceView(remote_probe_colour_.Get(), nullptr, &remote_probe_colour_srv_)) ||
          FAILED(device_->CreateRenderTargetView(remote_probe_colour_.Get(), &col_rtv_desc, &remote_probe_colour_rtv_)) ||
          FAILED(device_->CreateTexture2D(&dsv_tex_desc, nullptr, &remote_probe_dsv_tex_)) ||
          FAILED(device_->CreateDepthStencilView(remote_probe_dsv_tex_.Get(), &dsv_desc, &remote_probe_dsv_))) {
        std::cerr << "Failed to create remote probe textures.\n";
        return false;
      }
      remote_probe_colour_mip_srvs_.resize(kProbeMips);
      remote_probe_colour_mip_uavs_.resize(kProbeMips);
      for (uint32_t mip = 0u; mip < kProbeMips; ++mip) {
        D3D11_SHADER_RESOURCE_VIEW_DESC msrv = {};
        msrv.Format = col_desc.Format;
        msrv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        msrv.Texture2DArray.MostDetailedMip = mip;
        msrv.Texture2DArray.MipLevels = 1u;
        msrv.Texture2DArray.FirstArraySlice = 0u;
        msrv.Texture2DArray.ArraySize = 6u;
        if (FAILED(device_->CreateShaderResourceView(remote_probe_colour_.Get(), &msrv, &remote_probe_colour_mip_srvs_[mip]))) {
          return false;
        }
        D3D11_UNORDERED_ACCESS_VIEW_DESC muav = {};
        muav.Format = col_desc.Format;
        muav.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
        muav.Texture2DArray.MipSlice = mip;
        muav.Texture2DArray.FirstArraySlice = 0u;
        muav.Texture2DArray.ArraySize = 6u;
        if (FAILED(device_->CreateUnorderedAccessView(remote_probe_colour_.Get(), &muav, &remote_probe_colour_mip_uavs_[mip]))) {
          return false;
        }
      }

      // 12-slice multi-probe arrays (slices 0..5 = front, slices 6..11 = remote).
      D3D11_TEXTURE2D_DESC md_desc = depth_u32_desc;
      md_desc.ArraySize = 12u;
      md_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      D3D11_TEXTURE2D_DESC mc_desc = col_desc;
      mc_desc.ArraySize = 12u;
      mc_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(device_->CreateTexture2D(&md_desc, nullptr, &multi_probe_depth_)) ||
          FAILED(device_->CreateShaderResourceView(multi_probe_depth_.Get(), nullptr, &multi_probe_depth_srv_)) ||
          FAILED(device_->CreateTexture2D(&mc_desc, nullptr, &multi_probe_colour_)) ||
          FAILED(device_->CreateShaderResourceView(multi_probe_colour_.Get(), nullptr, &multi_probe_colour_srv_))) {
        std::cerr << "Failed to create 12-slice multi-probe textures.\n";
        return false;
      }
    }

    wrv_shaders_dir_ = shader_dir;
    wrv_enabled_ = true;
    std::cout << "Initialized WRV replay pipeline from " << shader_dir.string() << "\n";
    return true;
  }

  void PreScanWrvCommands() {
    wrv_has_lighting_ = false;
    wrv_lighting_draw_index_ = 0u;
    wrv_view_proj_valid_ = false;
    size_t offset = 0u;
    while (offset + sizeof(CommandHeader) <= commands_data_.size()) {
      CommandHeader hdr = {};
      std::memcpy(&hdr, commands_data_.data() + offset, sizeof(hdr));
      offset += sizeof(hdr);
      if (offset + hdr.payload_bytes > commands_data_.size()) break;
      const uint8_t* payload = commands_data_.data() + offset;
      offset += hdr.payload_bytes;
      if (static_cast<CommandKind>(hdr.kind) != CommandKind::Draw || hdr.payload_bytes < sizeof(CmdDraw)) continue;
      CmdDraw cmd = {};
      std::memcpy(&cmd, payload, sizeof(cmd));
      const uint32_t ps_crc = GetShaderCrc(cmd.ps_id);
      if (ps_crc == kLightingPsCrc && !wrv_has_lighting_) {
        wrv_has_lighting_ = true;
        wrv_lighting_draw_index_ = cmd.draw_index;
        wrv_lighting_cb_scene_ = cmd.ps_cbs[0].valid ? cmd.ps_cbs[0] : cmd.vs_cbs[2];
        wrv_lighting_lights_srv_id_ = cmd.ps_srvs[11];
        // Extract camera_pos, camera_back, view_proj, depth_inverted, sun_dir, sun_color matching wrv_report.hpp.
        float view_inv[12] = {};
        if (ReadCbFloats(wrv_lighting_cb_scene_, 16u, 12u, view_inv)) {
          wrv_cam_pos_[0] = view_inv[3];
          wrv_cam_pos_[1] = view_inv[7];
          wrv_cam_pos_[2] = view_inv[11];
          wrv_cam_back_[0] = view_inv[2];
          wrv_cam_back_[1] = view_inv[6];
          wrv_cam_back_[2] = view_inv[10];
        }
        if (ReadCbFloats(wrv_lighting_cb_scene_, 64u, 16u, wrv_view_proj_)) {
          wrv_view_proj_valid_ = true;
        }
        if (ID3D11ShaderResourceView* depth_srv = GetSrv(cmd.ps_srvs[4]); depth_srv != nullptr) {
          ComPtr<ID3D11Resource> depth_res;
          depth_srv->GetResource(depth_res.GetAddressOf());
          ComPtr<ID3D11Texture2D> depth_tex;
          if (depth_res && SUCCEEDED(depth_res.As(&depth_tex))) {
            D3D11_TEXTURE2D_DESC dd = {};
            depth_tex->GetDesc(&dd);
            if (dd.Width > 0u && dd.Height > 0u) {
              wrv_lighting_w_ = dd.Width;
              wrv_lighting_h_ = dd.Height;
            }
          }
        }
        float proj[12] = {};
        if (ReadCbFloats(wrv_lighting_cb_scene_, 32u, 12u, proj)) {
          wrv_depth_inverted_ = (std::abs(proj[10]) < 0.5f) ? 1u : 0u;
        }
        float light_dir[3] = {};
        if (ReadCbFloats(wrv_lighting_cb_scene_, 104u, 3u, light_dir)) {
          const float sx = -light_dir[0];
          const float sy = -light_dir[1];
          const float sz = -light_dir[2];
          const float len = std::sqrt(sx * sx + sy * sy + sz * sz);
          if (len > 1e-6f) {
            wrv_sun_dir_[0] = sx / len;
            wrv_sun_dir_[1] = sy / len;
            wrv_sun_dir_[2] = sz / len;
          }
        }
        float light_col[3] = {};
        if (ReadCbFloats(wrv_lighting_cb_scene_, 100u, 3u, light_col)) {
          wrv_sun_color_[0] = light_col[0];
          wrv_sun_color_[1] = light_col[1];
          wrv_sun_color_[2] = light_col[2];
        }
        std::cout << std::format(
            "WRV lighting draw={}: cam=({:.2f}, {:.2f}, {:.2f}) depth_inv={} sun_dir=({:.2f}, {:.2f}, {:.2f}) sun_col=({:.2f}, {:.2f}, {:.2f})\n",
            wrv_lighting_draw_index_, wrv_cam_pos_[0], wrv_cam_pos_[1], wrv_cam_pos_[2],
            wrv_depth_inverted_, wrv_sun_dir_[0], wrv_sun_dir_[1], wrv_sun_dir_[2],
            wrv_sun_color_[0], wrv_sun_color_[1], wrv_sun_color_[2]);
      } else if (ps_crc == kWaterSsrPsCrc && !wrv_has_water_) {
        wrv_has_water_ = true;
        wrv_water_draw_index_ = cmd.draw_index;
        std::cout << std::format("WRV ssr2_water draw={}\n", wrv_water_draw_index_);
      }
    }
    if (!wrv_has_lighting_) {
      std::cerr << "Warning: lighting PS (0xCA3D8596) not found in capture.\n";
    }
  }

  bool IsMainGbufferDraw(const CmdDraw& cmd) const {
    if (cmd.dsv_id == kInvalidId || cmd.vs_id == kInvalidId || cmd.ps_id == kInvalidId) return false;
    auto vit = views_.find(static_cast<uint32_t>(cmd.dsv_id));
    if (vit == views_.end()) return false;
    auto rit = resources_.find(static_cast<uint32_t>(vit->second.record.resource_id));
    if (rit == resources_.end()) return false;
    return rit->second.meta.width == 1505u && rit->second.meta.height == 847u;
  }

  bool IsForwardGlassDraw(const CmdDraw& cmd) const {
    if (cmd.vs_id == kInvalidId || cmd.ps_id == kInvalidId || cmd.rtv_count == 0u || cmd.dsv_id == kInvalidId) {
      return false;
    }
    auto ps_it = shaders_.find(static_cast<uint32_t>(cmd.ps_id));
    if (ps_it == shaders_.end() || (!ps_it->second.has_forward_u7 && ps_it->second.crc32 != kGlassPsCrc)) {
      return false;
    }
    if (cmd.blend_state_id == kInvalidId || cmd.ds_state_id == kInvalidId) return false;
    auto bs_it = blend_states_.find(static_cast<uint32_t>(cmd.blend_state_id));
    auto ds_it = ds_states_.find(static_cast<uint32_t>(cmd.ds_state_id));
    if (bs_it == blend_states_.end() || ds_it == ds_states_.end()) return false;
    D3D11_BLEND_DESC bdesc = {};
    bs_it->second->GetDesc(&bdesc);
    if (!bdesc.RenderTarget[0].BlendEnable) return false;
    D3D11_DEPTH_STENCIL_DESC ddesc = {};
    ds_it->second->GetDesc(&ddesc);
    if (ddesc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ZERO) return false;
    auto vit = views_.find(static_cast<uint32_t>(cmd.rtvs[0]));
    if (vit == views_.end()) return false;
    auto rit = resources_.find(static_cast<uint32_t>(vit->second.record.resource_id));
    if (rit == resources_.end()) return false;
    return rit->second.meta.width == wrv_lighting_w_ && rit->second.meta.height == wrv_lighting_h_;
  }

  void InitWrvLamps() {
    wrv_lamp_count_ = 0u;
    if (!lamp_buffer_ || wrv_lighting_lights_srv_id_ == kInvalidId) {
      std::cout << "WRV lamps: lighting PS_SRV[11] not present (lamp_count=0).\n";
      return;
    }
    auto vit = views_.find(static_cast<uint32_t>(wrv_lighting_lights_srv_id_));
    if (vit == views_.end()) {
      std::cout << "WRV lamps: view " << wrv_lighting_lights_srv_id_ << " not found.\n";
      return;
    }
    const int32_t res_id = vit->second.record.resource_id;
    auto rit = resources_.find(static_cast<uint32_t>(res_id));
    if (rit == resources_.end() || !rit->second.buffer) {
      std::cout << "WRV lamps: resource " << res_id << " is not a buffer.\n";
      return;
    }

    D3D11_BUFFER_DESC bdesc = {};
    rit->second.buffer->GetDesc(&bdesc);
    std::vector<uint8_t> raw_bytes;
    D3D11_BUFFER_DESC sdesc = {};
    sdesc.ByteWidth = bdesc.ByteWidth;
    sdesc.Usage = D3D11_USAGE_STAGING;
    sdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> staging;
    if (SUCCEEDED(device_->CreateBuffer(&sdesc, nullptr, &staging))) {
      context_->CopyResource(staging.Get(), rit->second.buffer.Get());
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (SUCCEEDED(context_->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        raw_bytes.resize(bdesc.ByteWidth);
        std::memcpy(raw_bytes.data(), mapped.pData, bdesc.ByteWidth);
        context_->Unmap(staging.Get(), 0u);
      }
    }
    if (raw_bytes.empty()) {
      const fs::path res_path = frame_dir_ / "resources" / std::format("res_{}.bin", res_id);
      ReadBinaryFile(res_path, &raw_bytes);
    }

    const size_t record_count = raw_bytes.size() / sizeof(LightParamCpu);
    const auto* records = reinterpret_cast<const LightParamCpu*>(raw_bytes.data());
    std::vector<WrvCachedLamp> upload(kWrvLampCapacity);
    std::unordered_map<uint64_t, uint32_t> key_to_slot;
    uint32_t raw_active = 0u;
    uint32_t count = 0u;
    const auto mix_key64 = [](uint64_t h, uint64_t v) {
      return h ^ (v + 0x9E3779B97F4A7C15ull + (h << 6u) + (h >> 2u));
    };
    const auto quantize = [](float value, float scale) {
      return static_cast<int64_t>(std::llround(static_cast<double>(value) * scale));
    };
    for (size_t i = 0u; i < record_count; ++i) {
      const LightParamCpu& rec = records[i];
      const float color_max = std::max({rec.color[0], rec.color[1], rec.color[2]});
      if (!std::isfinite(rec.radius) || rec.radius <= 0.0f || !std::isfinite(color_max) || color_max <= 0.0f) {
        continue;
      }
      ++raw_active;
      const float vec_len_sq = rec.vec[0] * rec.vec[0] + rec.vec[1] * rec.vec[1] + rec.vec[2] * rec.vec[2];
      const bool is_spot = rec.spot_angle_inv > 0.0f && vec_len_sq > 1e-6f;
      // Match QuantizedLampKey in wrv_backend.hpp: 1 cm position quantization,
      // spot flag, and 1/16 quantized spot direction when is_spot is true.
      uint64_t key = 0x9E3779B97F4A7C15ull;
      key = mix_key64(key, static_cast<uint64_t>(quantize(rec.pos[0], 100.0f)));
      key = mix_key64(key, static_cast<uint64_t>(quantize(rec.pos[1], 100.0f)));
      key = mix_key64(key, static_cast<uint64_t>(quantize(rec.pos[2], 100.0f)));
      key = mix_key64(key, static_cast<uint64_t>(is_spot ? 1u : 0u));
      if (is_spot) {
        key = mix_key64(key, static_cast<uint64_t>(quantize(rec.vec[0], 16.0f)));
        key = mix_key64(key, static_cast<uint64_t>(quantize(rec.vec[1], 16.0f)));
        key = mix_key64(key, static_cast<uint64_t>(quantize(rec.vec[2], 16.0f)));
      }
      uint32_t slot = 0u;
      auto it = key_to_slot.find(key);
      if (it != key_to_slot.end()) {
        slot = it->second;
      } else {
        if (count >= kWrvLampCapacity) continue;
        slot = count++;
        key_to_slot.emplace(key, slot);
      }
      WrvCachedLamp& lamp = upload[slot];
      lamp.pos_radius[0] = rec.pos[0];
      lamp.pos_radius[1] = rec.pos[1];
      lamp.pos_radius[2] = rec.pos[2];
      lamp.pos_radius[3] = rec.radius;
      lamp.color_attenuation[0] = rec.color[0];
      lamp.color_attenuation[1] = rec.color[1];
      lamp.color_attenuation[2] = rec.color[2];
      lamp.color_attenuation[3] = rec.attenuation;
      lamp.spot_dir_angle[0] = rec.vec[0];
      lamp.spot_dir_angle[1] = rec.vec[1];
      lamp.spot_dir_angle[2] = rec.vec[2];
      lamp.spot_dir_angle[3] = is_spot ? rec.spot_angle_inv : 0.0f;
      lamp.params[0] = rec.attenuation_angle;
      lamp.params[1] = rec.radius_inv;
      lamp.params[2] = rec.translucency;
      lamp.params[3] = is_spot ? 1.0f : 0.0f;
    }
    wrv_lamp_count_ = count;
    context_->UpdateSubresource(lamp_buffer_.Get(), 0u, nullptr, upload.data(), 0u, 0u);
    std::cout << std::format("WRV lamps: res={} bytes={} records={} raw_active={} unique_uploaded={}\n",
                             res_id, raw_bytes.size(), record_count, raw_active, wrv_lamp_count_);
  }

  void UploadWrvProbeAndClipmap() {
    WrvProbeCb probe_cb = {};
    probe_cb.front_centre[0] = wrv_cam_pos_[0];
    probe_cb.front_centre[1] = wrv_cam_pos_[1];
    probe_cb.front_centre[2] = wrv_cam_pos_[2];
    probe_cb.front_centre[3] = 1.0f;
    probe_cb.back_centre[0] = wrv_cam_pos_[0];
    probe_cb.back_centre[1] = wrv_cam_pos_[1];
    probe_cb.back_centre[2] = wrv_cam_pos_[2];
    probe_cb.back_centre[3] = 1.0f;
    probe_cb.params[0] = kProbeRange;
    probe_cb.params[1] = static_cast<float>(kProbeRes);
    probe_cb.params[2] = 0.0f;  // target front
    probe_cb.params[3] = 0.0f;
    probe_cb.trace[0] = 96.0f;
    probe_cb.trace[1] = 0.25f;
    probe_cb.trace[2] = (3.14159265358979323846f * 0.5f) / static_cast<float>(kProbeRes);
    probe_cb.trace[3] = 1.0f;
    context_->UpdateSubresource(cb_probe_.Get(), 0u, nullptr, &probe_cb, 0u, 0u);

    WrvClipmapCb clip_cb = {};
    clip_cb.lamp_count = wrv_lamp_count_;
    clip_cb.camera_pos[0] = wrv_cam_pos_[0];
    clip_cb.camera_pos[1] = wrv_cam_pos_[1];
    clip_cb.camera_pos[2] = wrv_cam_pos_[2];
    clip_cb.camera_pos[3] = 1.0f;
    clip_cb.sun_dir[0] = wrv_sun_dir_[0];
    clip_cb.sun_dir[1] = wrv_sun_dir_[1];
    clip_cb.sun_dir[2] = wrv_sun_dir_[2];
    clip_cb.sun_color[0] = wrv_sun_color_[0];
    clip_cb.sun_color[1] = wrv_sun_color_[1];
    clip_cb.sun_color[2] = wrv_sun_color_[2];
    clip_cb.relight_scale[0] = 1.0f;
    clip_cb.relight_scale[1] = 1.0f;
    clip_cb.relight_scale[2] = 1.0f;
    clip_cb.relight_scale[3] = 1.0f;
    context_->UpdateSubresource(cb_clipmap_.Get(), 0u, nullptr, &clip_cb, 0u, 0u);
  }

  void ClearProbeOnce() {
    if (wrv_probe_cleared_) return;
    UploadWrvProbeAndClipmap();
    const UINT empty[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context_->ClearUnorderedAccessViewUint(probe_depth_u32_uav_.Get(), empty);
    context_->ClearRenderTargetView(probe_colour_rtv_.Get(), zero);
    context_->ClearDepthStencilView(probe_dsv_.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0u);
    wrv_probe_cleared_ = true;
  }

  void CaptureDrawIntoProbe(const CmdDraw& cmd) {
    ClearProbeOnce();
    if (!wrv_lighting_cb_scene_.valid && !cmd.vs_cbs[2].valid) return;

    // Preserve VS SRVs (bone/instance structured buffers t0, t15) bound by ExecDraw!
    UnbindComputeUavs();
    UnbindRenderTargets();

    ID3D11RenderTargetView* rtvs[1] = {probe_colour_rtv_.Get()};
    ID3D11UnorderedAccessView* uavs[1] = {probe_depth_u32_uav_.Get()};
    const UINT init_counts[1] = {0u};
    context_->OMSetRenderTargetsAndUnorderedAccessViews(1u, rtvs, probe_dsv_.Get(), 1u, 1u, uavs, init_counts);

    D3D11_VIEWPORT vp = {};
    vp.Width = static_cast<float>(kProbeRes);
    vp.Height = static_cast<float>(kProbeRes);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    context_->RSSetViewports(1u, &vp);
    context_->RSSetScissorRects(0u, nullptr);
    context_->RSSetState(wrv_rs_.Get());
    context_->OMSetDepthStencilState(wrv_ds_.Get(), 0u);
    const float bf[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context_->OMSetBlendState(wrv_bs_.Get(), bf, 0xFFFFFFFFu);

    // Real VS stays bound; select WrvProbeCameraUvReg{1..6}GS matching VS TEXCOORD1.xy register.
    ID3D11GeometryShader* probe_gs = wrv_gs_.Get();
    auto vs_it = shaders_.find(static_cast<uint32_t>(cmd.vs_id));
    if (vs_it != shaders_.end() && vs_it->second.texcoord0_reg >= 1 && vs_it->second.texcoord0_reg <= 6 &&
        wrv_uv_gs_[static_cast<size_t>(vs_it->second.texcoord0_reg - 1)]) {
      probe_gs = wrv_uv_gs_[static_cast<size_t>(vs_it->second.texcoord0_reg - 1)].Get();
      ++wrv_uv_gs_draws_;
    } else {
      ++wrv_non_uv_gs_draws_;
    }
    context_->GSSetShader(probe_gs, nullptr, 0u);
    context_->PSSetShader(wrv_probe_ps_.Get(), nullptr, 0u);

    ID3D11Buffer* b9_b11_gs[1] = {cb_probe_.Get()};
    context_->GSSetConstantBuffers(9u, 1u, b9_b11_gs);
    const CbBinding& scene_cb = (cmd.vs_cbs[2].valid && cmd.vs_cbs[2].data_size >= 384u)
                                    ? cmd.vs_cbs[2]
                                    : wrv_lighting_cb_scene_;
    if (scene_cb.data_size > 0u && scene_cb.data_offset + scene_cb.data_size <= cb_data_.size()) {
      const uint32_t clamped = std::min(scene_cb.data_size, kMaxCbBytes);
      const uint32_t aligned = (clamped + 15u) & ~15u;
      if (ID3D11Buffer* gs_b2 = GetOrCreateCbBuffer(static_cast<uint32_t>(ShaderStage::GS), 2u, aligned)) {
        const uint32_t cap = cb_pool_[static_cast<uint32_t>(ShaderStage::GS)][2u].capacity;
        std::memset(cb_upload_scratch_.data(), 0, cap);
        std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + scene_cb.data_offset, std::min(clamped, cap));
        context_->UpdateSubresource(gs_b2, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
        context_->GSSetConstantBuffers(2u, 1u, &gs_b2);
        context_->PSSetConstantBuffers(0u, 1u, &gs_b2);
      }
    }
    ID3D11Buffer* ps_b9[1] = {cb_probe_.Get()};
    ID3D11Buffer* ps_b11[1] = {cb_clipmap_.Get()};
    context_->PSSetConstantBuffers(9u, 1u, ps_b9);
    context_->PSSetConstantBuffers(11u, 1u, ps_b11);

    // Bind PS t0 albedo, optional t1 overlay, t3 lamp_srv, and s0 sampler; leave VS t0..t15 untouched.
    ID3D11ShaderResourceView* null_ps_srvs[kMaxSrvs] = {};
    null_ps_srvs[0] = GetSrv(cmd.ps_srvs[0]);
    const auto ps_it = shaders_.find(static_cast<uint32_t>(cmd.ps_id));
    if (ps_it != shaders_.end() && ps_it->second.has_tex1) {
      if (ID3D11ShaderResourceView* t1 = GetSrv(cmd.ps_srvs[1])) {
        D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
        t1->GetDesc(&view_desc);
        if (view_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D
            && IsColourOverlayFormat(view_desc.Format)) {
          null_ps_srvs[1] = t1;
        }
      }
    }
    null_ps_srvs[3] = lamp_srv_.Get();
    ID3D11SamplerState* s0[1] = {GetSampler(cmd.ps_samplers[0])};
    if (!s0[0]) s0[0] = wrv_linear_samp_.Get();
    context_->PSSetShaderResources(0u, kMaxSrvs, null_ps_srvs);
    context_->PSSetSamplers(0u, 1u, s0);

    switch (static_cast<DrawKind>(cmd.draw_kind)) {
      case DrawKind::Draw:
        context_->Draw(cmd.count, cmd.first);
        break;
      case DrawKind::DrawIndexed:
        context_->DrawIndexed(cmd.count, cmd.first, cmd.vertex_offset);
        break;
      case DrawKind::DrawInstanced:
        context_->DrawInstanced(cmd.count, cmd.instance_count, cmd.first, cmd.first_instance);
        break;
      case DrawKind::DrawIndexedInstanced:
        context_->DrawIndexedInstanced(cmd.count, cmd.instance_count, cmd.first,
                                       cmd.vertex_offset, cmd.first_instance);
        break;
    }

    context_->GSSetShader(nullptr, nullptr, 0u);
    UnbindRenderTargets();
    ++wrv_probe_draws_;
    if (wrv_remote_probe_enabled_ || wrv_planar_ref_enabled_) {
      wrv_probe_draw_cmds_.push_back(cmd);
    }
  }

  ID3D11ShaderResourceView* FindSrvByFormat(const int32_t (&srvs)[kMaxSrvs], bool want_depth, bool want_uint) const {
    for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
      if (srvs[i] == kInvalidId) continue;
      auto vit = views_.find(static_cast<uint32_t>(srvs[i]));
      if (vit == views_.end() || !vit->second.srv) continue;
      const DXGI_FORMAT f = vit->second.record.desc.srv.Format;
      if (want_depth) {
        if (f == DXGI_FORMAT_R24_UNORM_X8_TYPELESS || f == DXGI_FORMAT_R32_FLOAT ||
            f == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS) {
          return vit->second.srv.Get();
        }
      } else if (want_uint) {
        if (f == DXGI_FORMAT_R16G16B16A16_UINT || f == DXGI_FORMAT_R32G32B32A32_UINT ||
            f == DXGI_FORMAT_R8G8B8A8_UINT || f == DXGI_FORMAT_R16G16_UINT) {
          return vit->second.srv.Get();
        }
      }
    }
    return nullptr;
  }

  void RunProbeColourAndMips(const CmdDraw& lighting_cmd, const fs::path& out_dir) {
    UnbindRenderTargets();
    UnbindAllSrvs();
    UnbindComputeUavs();
    UploadWrvProbeAndClipmap();

    // Create temporary SRV for lighting RTV0.
    ComPtr<ID3D11ShaderResourceView> lit_srv;
    if (lighting_cmd.rtv_count > 0u) {
      auto vit = views_.find(static_cast<uint32_t>(lighting_cmd.rtvs[0]));
      if (vit != views_.end()) {
        auto rit = resources_.find(static_cast<uint32_t>(vit->second.record.resource_id));
        if (rit != resources_.end() && rit->second.tex2d) {
          device_->CreateShaderResourceView(rit->second.tex2d.Get(), nullptr, &lit_srv);
        }
      }
    }
    ID3D11ShaderResourceView* depth_srv = FindSrvByFormat(lighting_cmd.ps_srvs, true, false);
    ID3D11ShaderResourceView* mrt0_srv = FindSrvByFormat(lighting_cmd.ps_srvs, false, true);
    wrv_lighting_depth_srv_ = depth_srv;
    wrv_lighting_mrt0_srv_ = mrt0_srv;
    if (depth_srv) {
      ComPtr<ID3D11Resource> d_res;
      depth_srv->GetResource(&d_res);
      ComPtr<ID3D11Texture2D> d_tex;
      if (SUCCEEDED(d_res.As(&d_tex))) {
        D3D11_TEXTURE2D_DESC d_desc = {};
        d_tex->GetDesc(&d_desc);
        wrv_lighting_w_ = d_desc.Width;
        wrv_lighting_h_ = d_desc.Height;
      }
    }

    if (lit_srv && depth_srv) {
      std::cout << std::format("RunProbeColourAndMips: lit_srv=ok depth_srv=ok mrt0_srv={}\n",
                               mrt0_srv ? "ok" : "null");
      WrvPassCb pass_cb = {};
      pass_cb.pass_flags[1] = wrv_depth_inverted_;
      pass_cb.pass_flags[2] = 1u;  // Sora2nd
      const float response = 1.0f;
      std::memcpy(&pass_cb.trace_state[2], &response, sizeof(float));
      pass_cb.trace_state[3] = mrt0_srv ? 1u : 0u;
      context_->UpdateSubresource(cb_pass_.Get(), 0u, nullptr, &pass_cb, 0u, 0u);

      context_->CSSetShader(wrv_probe_col_cs_.Get(), nullptr, 0u);
      // Bind lighting cb_scene to CS b0.
      if (wrv_lighting_cb_scene_.valid && wrv_lighting_cb_scene_.data_size > 0u) {
        const uint32_t clamped = std::min(wrv_lighting_cb_scene_.data_size, kMaxCbBytes);
        const uint32_t aligned = (clamped + 15u) & ~15u;
        if (ID3D11Buffer* cs_b0 = GetOrCreateCbBuffer(static_cast<uint32_t>(ShaderStage::CS), 0u, aligned)) {
          const uint32_t cap = cb_pool_[static_cast<uint32_t>(ShaderStage::CS)][0u].capacity;
          std::memset(cb_upload_scratch_.data(), 0, cap);
          std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + wrv_lighting_cb_scene_.data_offset,
                      std::min(clamped, cap));
          context_->UpdateSubresource(cs_b0, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
          context_->CSSetConstantBuffers(0u, 1u, &cs_b0);
        }
      }
      ID3D11Buffer* b9 = cb_probe_.Get();
      ID3D11Buffer* b12 = cb_pass_.Get();
      context_->CSSetConstantBuffers(9u, 1u, &b9);
      context_->CSSetConstantBuffers(12u, 1u, &b12);
      ID3D11ShaderResourceView* srvs[4] = {lit_srv.Get(), depth_srv, mrt0_srv, probe_depth_u32_srv_.Get()};
      context_->CSSetShaderResources(0u, 4u, srvs);
      ID3D11UnorderedAccessView* uav0 = probe_colour_mip_uavs_[0].Get();
      const UINT init0 = 0u;
      context_->CSSetUnorderedAccessViews(0u, 1u, &uav0, &init0);
      ID3D11SamplerState* s0 = wrv_linear_samp_.Get();
      context_->CSSetSamplers(0u, 1u, &s0);
      context_->Dispatch(kProbeRes / 8u, kProbeRes / 8u, 6u);
      UnbindComputeUavs();
      UnbindAllSrvs();

      // Generate probe colour mip chain.
      context_->CSSetShader(wrv_probe_mips_cs_.Get(), nullptr, 0u);
      for (uint32_t mip = 1u; mip < kProbeMips; ++mip) {
        const uint32_t mw = std::max(1u, kProbeRes >> mip);
        ID3D11ShaderResourceView* src = probe_colour_mip_srvs_[mip - 1u].Get();
        ID3D11UnorderedAccessView* dst = probe_colour_mip_uavs_[mip].Get();
        context_->CSSetShaderResources(0u, 1u, &src);
        context_->CSSetUnorderedAccessViews(0u, 1u, &dst, &init0);
        context_->Dispatch((mw + 7u) / 8u, (mw + 7u) / 8u, 6u);
        UnbindComputeUavs();
        UnbindAllSrvs();
      }
      std::cout << "Dispatched wrv_probe_colour + " << (kProbeMips - 1u) << " mip passes.\n";
    } else {
      std::cerr << "Warning: missing lit_srv or depth_srv at lighting draw; skipped probe colour pass.\n";
    }

    SaveProbePanoramas(out_dir);
  }

  void RunWaterTrace(const CmdDraw& water_cmd, const fs::path& out_dir) {
    UnbindRenderTargets();
    UnbindAllSrvs();
    UnbindComputeUavs();

    ID3D11ShaderResourceView* water_depth = FindSrvByFormat(water_cmd.ps_srvs, true, false);
    ID3D11ShaderResourceView* water_mrt0 = FindSrvByFormat(water_cmd.ps_srvs, false, true);
    if (!water_depth) water_depth = wrv_lighting_depth_srv_;
    if (!water_mrt0) water_mrt0 = wrv_lighting_mrt0_srv_;
    if (!water_depth || !water_mrt0) {
      std::cerr << std::format("Warning: missing water_depth ({}) or water_mrt0 ({}) SRV at ssr2_water draw {}.\n",
                               water_depth ? "ok" : "null", water_mrt0 ? "ok" : "null", water_cmd.draw_index);
      for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
        if (water_cmd.ps_srvs[i] == kInvalidId) continue;
        auto vit = views_.find(static_cast<uint32_t>(water_cmd.ps_srvs[i]));
        if (vit == views_.end()) continue;
        auto rit = resources_.find(static_cast<uint32_t>(vit->second.record.resource_id));
        if (rit == resources_.end()) continue;
        std::cerr << std::format("  t{}: view={} res={} {}x{} srv_fmt={} res_fmt={}\n",
                                 i, water_cmd.ps_srvs[i], vit->second.record.resource_id,
                                 rit->second.meta.width, rit->second.meta.height,
                                 static_cast<uint32_t>(vit->second.record.desc.srv.Format),
                                 rit->second.meta.dxgi_format);
      }
      return;
    }

    // Derive dispatch resolution from water_depth texture.
    ComPtr<ID3D11Resource> wd_res;
    water_depth->GetResource(&wd_res);
    ComPtr<ID3D11Texture2D> wd_tex;
    if (FAILED(wd_res.As(&wd_tex))) return;
    D3D11_TEXTURE2D_DESC wd_desc = {};
    wd_tex->GetDesc(&wd_desc);
    const uint32_t ww = wd_desc.Width;
    const uint32_t wh = wd_desc.Height;

    D3D11_TEXTURE2D_DESC out_desc = {};
    out_desc.Width = ww;
    out_desc.Height = wh;
    out_desc.MipLevels = 1u;
    out_desc.ArraySize = 1u;
    out_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    out_desc.SampleDesc.Count = 1u;
    out_desc.Usage = D3D11_USAGE_DEFAULT;
    out_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> water_probe_tex, water_source_tex;
    ComPtr<ID3D11UnorderedAccessView> water_probe_uav, water_source_uav;
    if (FAILED(device_->CreateTexture2D(&out_desc, nullptr, &water_probe_tex)) ||
        FAILED(device_->CreateUnorderedAccessView(water_probe_tex.Get(), nullptr, &water_probe_uav))) {
      return;
    }
    out_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (FAILED(device_->CreateTexture2D(&out_desc, nullptr, &water_source_tex)) ||
        FAILED(device_->CreateUnorderedAccessView(water_source_tex.Get(), nullptr, &water_source_uav))) {
      return;
    }

    WrvReflectionCb refl_cb = {};
    refl_cb.dims[0] = ww;
    refl_cb.dims[1] = wh;
    refl_cb.dims[2] = ww;
    refl_cb.dims[3] = wh;
    refl_cb.flags[0] = 1u;  // Sora2nd
    refl_cb.flags[1] = wrv_depth_inverted_;
    refl_cb.flags[2] = 1u;
    refl_cb.miss[0] = 2.0f;  // sky miss mode 2
    refl_cb.miss[1] = 1.0f;
    refl_cb.miss[2] = static_cast<float>(kProbeRes);
    refl_cb.miss[3] = static_cast<float>(kProbeMips);
    refl_cb.rough[0] = 1.0f;
    refl_cb.rough[1] = 1.0f;
    refl_cb.trace[2] = 1.0f;  // water intensity
    refl_cb.apply[0] = refl_cb.apply[1] = refl_cb.apply[2] = refl_cb.apply[3] = 1.0f;
    refl_cb.ssr[0] = 0u;  // SSR off
    context_->UpdateSubresource(cb_refl_.Get(), 0u, nullptr, &refl_cb, 0u, 0u);

    WrvPassCb pass_cb = {};
    context_->UpdateSubresource(cb_pass_.Get(), 0u, nullptr, &pass_cb, 0u, 0u);

    context_->CSSetShader(wrv_water_cs_.Get(), nullptr, 0u);
    const CbBinding& scene_cb = water_cmd.ps_cbs[0].valid ? water_cmd.ps_cbs[0] : wrv_lighting_cb_scene_;
    if (scene_cb.valid && scene_cb.data_size > 0u) {
      const uint32_t clamped = std::min(scene_cb.data_size, kMaxCbBytes);
      const uint32_t aligned = (clamped + 15u) & ~15u;
      if (ID3D11Buffer* cs_b0 = GetOrCreateCbBuffer(static_cast<uint32_t>(ShaderStage::CS), 0u, aligned)) {
        const uint32_t cap = cb_pool_[static_cast<uint32_t>(ShaderStage::CS)][0u].capacity;
        std::memset(cb_upload_scratch_.data(), 0, cap);
        std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + scene_cb.data_offset, std::min(clamped, cap));
        context_->UpdateSubresource(cs_b0, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
        context_->CSSetConstantBuffers(0u, 1u, &cs_b0);
      }
    }
    ID3D11Buffer* b9 = cb_probe_.Get();
    ID3D11Buffer* b10 = cb_refl_.Get();
    ID3D11Buffer* b11 = cb_clipmap_.Get();
    ID3D11Buffer* b12 = cb_pass_.Get();
    context_->CSSetConstantBuffers(9u, 1u, &b9);
    context_->CSSetConstantBuffers(10u, 1u, &b10);
    context_->CSSetConstantBuffers(11u, 1u, &b11);
    context_->CSSetConstantBuffers(12u, 1u, &b12);

    ID3D11ShaderResourceView* srvs[19] = {};
    srvs[0] = water_depth;
    srvs[1] = water_mrt0;
    srvs[17] = probe_depth_u32_srv_.Get();
    srvs[18] = probe_colour_srv_.Get();
    context_->CSSetShaderResources(0u, 19u, srvs);

    ID3D11UnorderedAccessView* uavs[2] = {water_probe_uav.Get(), water_source_uav.Get()};
    const UINT init_counts[2] = {0u, 0u};
    context_->CSSetUnorderedAccessViews(0u, 2u, uavs, init_counts);

    ID3D11SamplerState* samps[3] = {wrv_linear_samp_.Get(), wrv_linear_samp_.Get(), wrv_point_samp_.Get()};
    context_->CSSetSamplers(0u, 3u, samps);

    context_->Dispatch((ww + 7u) / 8u, (wh + 7u) / 8u, 1u);
    UnbindComputeUavs();
    UnbindAllSrvs();
    context_->Flush();

    const fs::path wp_path = out_dir / "water_probe.png";
    const fs::path ws_path = out_dir / "water_source.png";
    if (SaveTexture2DPng(device_.Get(), context_.Get(), water_probe_tex.Get(), 0u, wp_path)) {
      std::cout << "Saved " << wp_path.string() << "\n";
    }
    if (SaveTexture2DPng(device_.Get(), context_.Get(), water_source_tex.Get(), 0u, ws_path)) {
      std::cout << "Saved " << ws_path.string() << "\n";
    }
  }

  void SaveGlassExportPng(ID3D11Texture2D* tex, uint32_t w, uint32_t h, const fs::path& out_path) {
    D3D11_TEXTURE2D_DESC sd = {};
    sd.Width = w;
    sd.Height = h;
    sd.MipLevels = 1u;
    sd.ArraySize = 1u;
    sd.Format = DXGI_FORMAT_R32_UINT;
    sd.SampleDesc.Count = 1u;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device_->CreateTexture2D(&sd, nullptr, &staging))) return;
    context_->CopyResource(staging.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(context_->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &m))) return;

    uint64_t nonzero = 0u;
    float min_depth = std::numeric_limits<float>::infinity();
    float max_depth = -std::numeric_limits<float>::infinity();
    float min_lod = std::numeric_limits<float>::infinity();
    float max_lod = -std::numeric_limits<float>::infinity();
    std::vector<uint8_t> bgra(static_cast<size_t>(w) * h * 4u, 0u);
    for (uint32_t y = 0u; y < h; ++y) {
      const uint32_t* srow = reinterpret_cast<const uint32_t*>(
          static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch);
      uint8_t* drow = bgra.data() + static_cast<size_t>(y) * w * 4u;
      for (uint32_t x = 0u; x < w; ++x) {
        const uint32_t packed = srow[x];
        if (packed != 0u) {
          ++nonzero;
          const float depth = static_cast<float>(packed >> 8u) * (1.0f / 16777215.0f);
          const float lod = static_cast<float>(packed & 0xFFu) * (1.0f / 16.0f);
          min_depth = std::min(min_depth, depth);
          max_depth = std::max(max_depth, depth);
          min_lod = std::min(min_lod, lod);
          max_lod = std::max(max_lod, lod);
          drow[x * 4u + 0u] = 255u;
          drow[x * 4u + 1u] = ClampUnorm8(lod / 16.0f);
          drow[x * 4u + 2u] = ClampUnorm8(depth * 20.0f);
          drow[x * 4u + 3u] = 255u;
        } else {
          drow[x * 4u + 3u] = 255u;
        }
      }
    }
    context_->Unmap(staging.Get(), 0u);

    if (nonzero > 0u) {
      std::cout << std::format(
          "glass_u7_export: nonzero={} / {} depth=[{:.6f}, {:.6f}] lod=[{:.3f}, {:.3f}]\n",
          nonzero, static_cast<uint64_t>(w) * h, min_depth, max_depth, min_lod, max_lod);
    } else {
      std::cout << std::format("glass_u7_export: nonzero=0 / {}\n", static_cast<uint64_t>(w) * h);
    }
    if (SavePngBgra8(out_path, w, h, bgra)) {
      std::cout << "Saved " << out_path.string() << "\n";
    }
  }

  void LogFrrStats(const char* label, ID3D11Texture2D* tex, uint32_t w, uint32_t h) {
    D3D11_TEXTURE2D_DESC sd = {};
    sd.Width = w;
    sd.Height = h;
    sd.MipLevels = 1u;
    sd.ArraySize = 1u;
    sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    sd.SampleDesc.Count = 1u;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device_->CreateTexture2D(&sd, nullptr, &staging))) return;
    context_->CopyResource(staging.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(context_->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &m))) return;

    uint64_t valid_px = 0u;
    uint64_t nonzero_rgb = 0u;
    uint64_t hole_px = 0u;
    double luma_sum = 0.0;
    double luma_sum_valid = 0.0;
    float max_rgb = -1.0f;
    uint32_t max_x = 0u, max_y = 0u;
    float max_r = 0.0f, max_g = 0.0f, max_b = 0.0f, max_a = 0.0f;
    for (uint32_t y = 0u; y < h; ++y) {
      const uint16_t* srow = reinterpret_cast<const uint16_t*>(
          static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch);
      for (uint32_t x = 0u; x < w; ++x) {
        const float r = HalfToFloat(srow[x * 4u + 0u]);
        const float g = HalfToFloat(srow[x * 4u + 1u]);
        const float b = HalfToFloat(srow[x * 4u + 2u]);
        const float a = HalfToFloat(srow[x * 4u + 3u]);
        if (std::isfinite(r) && std::isfinite(g) && std::isfinite(b)) {
          const float px_max = std::max(r, std::max(g, b));
          if (px_max > max_rgb) {
            max_rgb = px_max;
            max_x = x;
            max_y = y;
            max_r = r;
            max_g = g;
            max_b = b;
            max_a = a;
          }
        }
        if (a > 0.0f) {
          ++valid_px;
          if (a < 0.75f) ++hole_px;
          const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
          if (std::isfinite(luma)) luma_sum_valid += luma;
        }
        if (r > 0.0f || g > 0.0f || b > 0.0f) {
          ++nonzero_rgb;
          const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
          if (std::isfinite(luma)) luma_sum += luma;
        }
      }
    }
    context_->Unmap(staging.Get(), 0u);
    std::cout << std::format(
        "{}: nonzero_rgb={} valid(a>0)={} holes(0<a<0.75)={} mean_luma_nz={:.5f} mean_luma_valid={:.5f} "
        "max_rgb={:.3f} at ({},{}) rgba=({:.3f},{:.3f},{:.3f},{:.3f})\n",
        label, nonzero_rgb, valid_px, hole_px,
        nonzero_rgb > 0u ? (luma_sum / static_cast<double>(nonzero_rgb)) : 0.0,
        valid_px > 0u ? (luma_sum_valid / static_cast<double>(valid_px)) : 0.0,
        max_rgb, max_x, max_y, max_r, max_g, max_b, max_a);
  }

  void LogProbeColourStats(const char* label, ID3D11Texture2D* col_tex, ID3D11Texture2D* depth_u32_tex) {
    if (!col_tex || !depth_u32_tex) return;
    context_->Flush();

    D3D11_TEXTURE2D_DESC csrc = {};
    col_tex->GetDesc(&csrc);
    D3D11_TEXTURE2D_DESC csd = {};
    csd.Width = csrc.Width;
    csd.Height = csrc.Height;
    csd.MipLevels = 1u;
    csd.ArraySize = 6u;
    csd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    csd.SampleDesc.Count = 1u;
    csd.Usage = D3D11_USAGE_STAGING;
    csd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> col_stage;
    if (FAILED(device_->CreateTexture2D(&csd, nullptr, &col_stage))) return;

    D3D11_TEXTURE2D_DESC dsd = csd;
    dsd.Format = DXGI_FORMAT_R32_UINT;
    ComPtr<ID3D11Texture2D> dep_stage;
    if (FAILED(device_->CreateTexture2D(&dsd, nullptr, &dep_stage))) return;

    for (uint32_t f = 0u; f < 6u; ++f) {
      context_->CopySubresourceRegion(col_stage.Get(), f, 0u, 0u, 0u,
                                      col_tex, D3D11CalcSubresource(0u, f, csrc.MipLevels), nullptr);
      context_->CopySubresourceRegion(dep_stage.Get(), f, 0u, 0u, 0u,
                                      depth_u32_tex, f, nullptr);
    }

    struct BrightTexel {
      float raw_max = -1.0f;
      uint32_t face = 0u, x = 0u, y = 0u;
      float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;
      float ur = 0.0f, ug = 0.0f, ub = 0.0f;
      float depth_m = -1.0f;
    };
    std::array<BrightTexel, 3> top = {};
    float overall_max_raw = -1.0f;
    float overall_max_unpremul = -1.0f;
    float raw_at_max[4] = {};
    uint64_t gt_10 = 0u;
    uint64_t gt_100 = 0u;
    uint64_t unpremul_gt_10 = 0u;
    uint64_t unpremul_gt_100 = 0u;

    for (uint32_t f = 0u; f < 6u; ++f) {
      D3D11_MAPPED_SUBRESOURCE cm = {}, dm = {};
      if (FAILED(context_->Map(col_stage.Get(), f, D3D11_MAP_READ, 0u, &cm))) continue;
      const bool has_d = SUCCEEDED(context_->Map(dep_stage.Get(), f, D3D11_MAP_READ, 0u, &dm));
      for (uint32_t y = 0u; y < csrc.Height; ++y) {
        const uint16_t* crow = reinterpret_cast<const uint16_t*>(
            static_cast<const uint8_t*>(cm.pData) + static_cast<size_t>(y) * cm.RowPitch);
        const uint32_t* drow = has_d
            ? reinterpret_cast<const uint32_t*>(
                  static_cast<const uint8_t*>(dm.pData) + static_cast<size_t>(y) * dm.RowPitch)
            : nullptr;
        for (uint32_t x = 0u; x < csrc.Width; ++x) {
          const float r = HalfToFloat(crow[x * 4u + 0u]);
          const float g = HalfToFloat(crow[x * 4u + 1u]);
          const float b = HalfToFloat(crow[x * 4u + 2u]);
          const float a = HalfToFloat(crow[x * 4u + 3u]);
          if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) continue;
          const float raw_max = std::max(r, std::max(g, b));
          const float denom = std::max(a, 1e-4f);
          const float ur = r / denom;
          const float ug = g / denom;
          const float ub = b / denom;
          const float u_max = std::max(ur, std::max(ug, ub));
          if (raw_max > 10.0f) ++gt_10;
          if (raw_max > 100.0f) ++gt_100;
          if (u_max > 10.0f) ++unpremul_gt_10;
          if (u_max > 100.0f) ++unpremul_gt_100;
          if (raw_max > overall_max_raw) {
            overall_max_raw = raw_max;
            raw_at_max[0] = r;
            raw_at_max[1] = g;
            raw_at_max[2] = b;
            raw_at_max[3] = a;
          }
          if (u_max > overall_max_unpremul) overall_max_unpremul = u_max;
          if (raw_max > top[2].raw_max) {
            BrightTexel t;
            t.raw_max = raw_max;
            t.face = f;
            t.x = x;
            t.y = y;
            t.r = r;
            t.g = g;
            t.b = b;
            t.a = a;
            t.ur = ur;
            t.ug = ug;
            t.ub = ub;
            if (drow && drow[x] != 0xFFFFFFFFu) {
              t.depth_m = static_cast<float>((drow[x] & 0x7FFFFFFFu) >> 12u) * (kProbeRange / 524287.0f);
            }
            if (raw_max > top[0].raw_max) {
              top[2] = top[1];
              top[1] = top[0];
              top[0] = t;
            } else if (raw_max > top[1].raw_max) {
              top[2] = top[1];
              top[1] = t;
            } else {
              top[2] = t;
            }
          }
        }
      }
      if (has_d) context_->Unmap(dep_stage.Get(), f);
      context_->Unmap(col_stage.Get(), f);
    }

    std::cout << std::format(
        "PROBE_COLOUR_STATS [{}]: max_raw_rgb={:.3f} rgba_at_max=({:.3f},{:.3f},{:.3f},{:.3f}) "
        "max_unpremul_rgb={:.3f} raw>10={} raw>100={} unpremul>10={} unpremul>100={}\n",
        label, overall_max_raw, raw_at_max[0], raw_at_max[1], raw_at_max[2], raw_at_max[3],
        overall_max_unpremul, gt_10, gt_100, unpremul_gt_10, unpremul_gt_100);
    for (size_t i = 0; i < top.size(); ++i) {
      if (top[i].raw_max < 0.0f) continue;
      std::cout << std::format(
          "  top[{}]: face={} ({},{}) raw=({:.3f},{:.3f},{:.3f},{:.3f}) "
          "unpremul=({:.3f},{:.3f},{:.3f}) depth_m={:.4f}\n",
          i, top[i].face, top[i].x, top[i].y,
          top[i].r, top[i].g, top[i].b, top[i].a,
          top[i].ur, top[i].ug, top[i].ub, top[i].depth_m);
    }
  }

  void RunForwardGlassTrace(const fs::path& out_dir) {
    if (wrv_glass_draws_.empty() || !wrv_glass_trace_cs_ || !wrv_glass_filter_cs_) return;
    const uint32_t ww = wrv_lighting_w_;
    const uint32_t wh = wrv_lighting_h_;
    if (ww == 0u || wh == 0u || !wrv_lighting_depth_srv_ || !wrv_lighting_mrt0_srv_) {
      std::cerr << "Warning: missing lighting depth/mrt0 for forward glass trace.\n";
      return;
    }

    UnbindRenderTargets();
    UnbindAllSrvs();
    UnbindComputeUavs();

    // Create lod_export (R32_UINT), frr_raw & frr_filtered (RGBA16F), and replay_tmp RTV.
    D3D11_TEXTURE2D_DESC u32_desc = {};
    u32_desc.Width = ww;
    u32_desc.Height = wh;
    u32_desc.MipLevels = 1u;
    u32_desc.ArraySize = 1u;
    u32_desc.Format = DXGI_FORMAT_R32_UINT;
    u32_desc.SampleDesc.Count = 1u;
    u32_desc.Usage = D3D11_USAGE_DEFAULT;
    u32_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture2D> lod_tex;
    ComPtr<ID3D11ShaderResourceView> lod_srv;
    ComPtr<ID3D11UnorderedAccessView> lod_uav;
    if (FAILED(device_->CreateTexture2D(&u32_desc, nullptr, &lod_tex)) ||
        FAILED(device_->CreateShaderResourceView(lod_tex.Get(), nullptr, &lod_srv)) ||
        FAILED(device_->CreateUnorderedAccessView(lod_tex.Get(), nullptr, &lod_uav))) {
      std::cerr << "Failed to create glass lod_export target.\n";
      return;
    }

    D3D11_TEXTURE2D_DESC frr_desc = u32_desc;
    frr_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    ComPtr<ID3D11Texture2D> frr_raw_tex, frr_filt_tex;
    ComPtr<ID3D11ShaderResourceView> frr_raw_srv, frr_filt_srv;
    ComPtr<ID3D11UnorderedAccessView> frr_raw_uav, frr_filt_uav;
    if (FAILED(device_->CreateTexture2D(&frr_desc, nullptr, &frr_raw_tex)) ||
        FAILED(device_->CreateShaderResourceView(frr_raw_tex.Get(), nullptr, &frr_raw_srv)) ||
        FAILED(device_->CreateUnorderedAccessView(frr_raw_tex.Get(), nullptr, &frr_raw_uav)) ||
        FAILED(device_->CreateTexture2D(&frr_desc, nullptr, &frr_filt_tex)) ||
        FAILED(device_->CreateShaderResourceView(frr_filt_tex.Get(), nullptr, &frr_filt_srv)) ||
        FAILED(device_->CreateUnorderedAccessView(frr_filt_tex.Get(), nullptr, &frr_filt_uav))) {
      std::cerr << "Failed to create glass frr targets.\n";
      return;
    }

    D3D11_TEXTURE2D_DESC tmp_desc = u32_desc;
    tmp_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    tmp_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> replay_tmp_tex, replay1_tex, replay1_mag_tex;
    ComPtr<ID3D11RenderTargetView> replay_tmp_rtv, replay1_rtv, replay1_mag_rtv;
    if (FAILED(device_->CreateTexture2D(&tmp_desc, nullptr, &replay_tmp_tex)) ||
        FAILED(device_->CreateRenderTargetView(replay_tmp_tex.Get(), nullptr, &replay_tmp_rtv)) ||
        FAILED(device_->CreateTexture2D(&tmp_desc, nullptr, &replay1_tex)) ||
        FAILED(device_->CreateRenderTargetView(replay1_tex.Get(), nullptr, &replay1_rtv)) ||
        FAILED(device_->CreateTexture2D(&tmp_desc, nullptr, &replay1_mag_tex)) ||
        FAILED(device_->CreateRenderTargetView(replay1_mag_tex.Get(), nullptr, &replay1_mag_rtv))) {
      std::cerr << "Failed to create glass replay_tmp/replay1 RTVs.\n";
      return;
    }

    // Create exact blend states matching wrv_forward.hpp.
    ComPtr<ID3D11BlendState> glass_alpha_bs, glass_premul_bs;
    {
      D3D11_BLEND_DESC bd = {};
      bd.RenderTarget[0].BlendEnable = TRUE;
      bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
      bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
      bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
      bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
      bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
      bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
      bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
      device_->CreateBlendState(&bd, &glass_alpha_bs);
      bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
      device_->CreateBlendState(&bd, &glass_premul_bs);
    }

    // Diagnostic: print recorded state for each glass draw & disassemble its PS DXBC.
    for (size_t gi = 0u; gi < wrv_glass_draws_.size(); ++gi) {
      const CmdDraw& gd = wrv_glass_draws_[gi];
      int32_t rtv_res = kInvalidId, dsv_res = kInvalidId;
      if (gd.rtv_count > 0u) {
        if (auto it = views_.find(static_cast<uint32_t>(gd.rtvs[0])); it != views_.end()) rtv_res = it->second.record.resource_id;
      }
      if (auto it = views_.find(static_cast<uint32_t>(gd.dsv_id)); it != views_.end()) dsv_res = it->second.record.resource_id;
      std::cout << std::format(
          "GLASS_DRAW[{}]: draw={} vs_id={} (0x{:08X}) ps_id={} (0x{:08X}) rtv0={} (res={}) dsv={} (res={}) "
          "bs_id={} ds_id={} rs_id={} vp_count={}",
          gi, gd.draw_index, gd.vs_id, GetShaderCrc(gd.vs_id), gd.ps_id, GetShaderCrc(gd.ps_id),
          gd.rtv_count > 0u ? gd.rtvs[0] : kInvalidId, rtv_res, gd.dsv_id, dsv_res,
          gd.blend_state_id, gd.ds_state_id, gd.rs_state_id, gd.viewport_count);
      if (gd.viewport_count > 0u) {
        std::cout << std::format(" vp0=({:.1f},{:.1f},{:.1f}x{:.1f},{:.3f}..{:.3f})",
                                 gd.viewports[0].TopLeftX, gd.viewports[0].TopLeftY,
                                 gd.viewports[0].Width, gd.viewports[0].Height,
                                 gd.viewports[0].MinDepth, gd.viewports[0].MaxDepth);
      }
      std::cout << "\n";
      if (auto it = blend_states_.find(static_cast<uint32_t>(gd.blend_state_id)); it != blend_states_.end()) {
        D3D11_BLEND_DESC bd = {};
        it->second->GetDesc(&bd);
        const auto& rt0 = bd.RenderTarget[0];
        std::cout << std::format("  BLEND rt0: en={} src={} dst={} op={} srcA={} dstA={} opA={} mask=0x{:X} indep={}\n",
                                 rt0.BlendEnable, static_cast<int>(rt0.SrcBlend), static_cast<int>(rt0.DestBlend),
                                 static_cast<int>(rt0.BlendOp), static_cast<int>(rt0.SrcBlendAlpha),
                                 static_cast<int>(rt0.DestBlendAlpha), static_cast<int>(rt0.BlendOpAlpha),
                                 rt0.RenderTargetWriteMask, bd.IndependentBlendEnable);
      }
      if (auto it = ds_states_.find(static_cast<uint32_t>(gd.ds_state_id)); it != ds_states_.end()) {
        D3D11_DEPTH_STENCIL_DESC dd = {};
        it->second->GetDesc(&dd);
        std::cout << std::format("  DS: en={} write={} func={} stencil={}\n",
                                 dd.DepthEnable, static_cast<int>(dd.DepthWriteMask),
                                 static_cast<int>(dd.DepthFunc), dd.StencilEnable);
      }
      if (auto it = rs_states_.find(static_cast<uint32_t>(gd.rs_state_id)); it != rs_states_.end()) {
        D3D11_RASTERIZER_DESC rd = {};
        it->second->GetDesc(&rd);
        std::cout << std::format("  RS: fill={} cull={} ccw={} dbias={} dclip={} scissor={}\n",
                                 static_cast<int>(rd.FillMode), static_cast<int>(rd.CullMode),
                                 rd.FrontCounterClockwise, rd.DepthBias, rd.DepthClipEnable, rd.ScissorEnable);
      }
      if (gi == 0u) {
        if (gd.ps_cbs[0].valid && gd.ps_cbs[0].data_size >= 768u) {
          float mc[4] = {};
          std::memcpy(mc, cb_data_.data() + gd.ps_cbs[0].data_offset + 752u, sizeof(mc));
          std::cout << std::format("  GLASS_DRAW[0] PS cb0[47] mapColor_g=({:.5f},{:.5f},{:.5f},{:.5f}) data_size={}\n",
                                   mc[0], mc[1], mc[2], mc[3], gd.ps_cbs[0].data_size);
        } else {
          std::cout << std::format("  GLASS_DRAW[0] PS cb0 valid={} data_size={}\n",
                                   gd.ps_cbs[0].valid ? 1 : 0, gd.ps_cbs[0].data_size);
        }
        if (gd.ps_cbs[5].valid && gd.ps_cbs[5].data_size > 0u) {
          const uint32_t max_rows = std::min(9u, gd.ps_cbs[5].data_size / 16u);
          std::cout << std::format("  GLASS_DRAW[0] PS cb5 valid=1 data_size={} (printing {} rows):\n",
                                   gd.ps_cbs[5].data_size, max_rows);
          for (uint32_t row = 0u; row < max_rows; ++row) {
            float v[4] = {};
            std::memcpy(v, cb_data_.data() + gd.ps_cbs[5].data_offset + static_cast<size_t>(row) * 16u, sizeof(v));
            std::cout << std::format("    cb5[{}] = ({:.6f}, {:.6f}, {:.6f}, {:.6f})\n",
                                     row, v[0], v[1], v[2], v[3]);
          }
        } else {
          std::cout << std::format("  GLASS_DRAW[0] PS cb5 valid={} data_size={}\n",
                                   gd.ps_cbs[5].valid ? 1 : 0, gd.ps_cbs[5].data_size);
        }
        if (wrv_lighting_cb_scene_.valid && wrv_lighting_cb_scene_.data_size >= 768u) {
          float mc[4] = {};
          std::memcpy(mc, cb_data_.data() + wrv_lighting_cb_scene_.data_offset + 752u, sizeof(mc));
          std::cout << std::format("  LIGHTING cb0[47] mapColor_g=({:.5f},{:.5f},{:.5f},{:.5f})\n",
                                   mc[0], mc[1], mc[2], mc[3]);
        }
        if (auto sit = shaders_.find(static_cast<uint32_t>(gd.ps_id)); sit != shaders_.end() && !sit->second.dxbc.empty()) {
          ComPtr<ID3DBlob> disasm;
          if (SUCCEEDED(D3DDisassemble(sit->second.dxbc.data(), sit->second.dxbc.size(), 0u, nullptr, &disasm)) && disasm) {
            const std::string text(static_cast<const char*>(disasm->GetBufferPointer()), disasm->GetBufferSize());
            const fs::path dis_path = out_dir / std::format("ps_{}_0x{:08X}_disasm.txt", gd.ps_id, sit->second.crc32);
            std::ofstream ofs(dis_path, std::ios::binary);
            ofs << text;
            std::cout << std::format("Saved glass PS disasm ({} bytes) to {}\n", text.size(), dis_path.string());
            std::cout << "  has_forward_u7=" << (sit->second.has_forward_u7 ? 1 : 0) << "\n";
          }
        }
      }
    }

    // Copy lit scene RTV0 (glass_draws[0].rtvs[0]) into a ww x wh RGBA16F SRV (scene_copy_srv).
    ComPtr<ID3D11Texture2D> scene_copy_tex;
    ComPtr<ID3D11ShaderResourceView> scene_copy_srv;
    if (auto it = resources_.find(static_cast<uint32_t>(wrv_glass_rtv0_res_id_));
        it != resources_.end() && it->second.tex2d) {
      D3D11_TEXTURE2D_DESC lit_desc = {};
      it->second.tex2d->GetDesc(&lit_desc);
      D3D11_TEXTURE2D_DESC copy_desc = frr_desc;
      copy_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (SUCCEEDED(device_->CreateTexture2D(&copy_desc, nullptr, &scene_copy_tex)) &&
          SUCCEEDED(device_->CreateShaderResourceView(scene_copy_tex.Get(), nullptr, &scene_copy_srv))) {
        D3D11_BOX box = {0u, 0u, 0u, std::min(ww, lit_desc.Width), std::min(wh, lit_desc.Height), 1u};
        context_->CopySubresourceRegion(scene_copy_tex.Get(), 0u, 0u, 0u, 0u, it->second.tex2d.Get(), 0u, &box);
        std::cout << std::format("Copied glass RTV0 res={} ({}x{} fmt={}) -> scene_copy_srv ({}x{} RGBA16F).\n",
                                 wrv_glass_rtv0_res_id_, lit_desc.Width, lit_desc.Height,
                                 static_cast<uint32_t>(lit_desc.Format), ww, wh);
      }
    }

    // Step 1: Clear lod_export to 0 and re-issue glass_draws with u7 = lod_uav.
    const UINT zero_u[4] = {0u, 0u, 0u, 0u};
    const float zero_f[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context_->ClearUnorderedAccessViewUint(lod_uav.Get(), zero_u);
    context_->ClearRenderTargetView(replay_tmp_rtv.Get(), zero_f);

    const UINT init0 = 0u;
    ID3D11DepthStencilView* glass_dsv = GetDsv(wrv_glass_draws_[0].dsv_id);
    ID3D11DepthStencilState* glass_ds = wrv_depth_inverted_ ? wrv_glass_ds_ge_.Get() : wrv_glass_ds_le_.Get();
    auto draw_glass_list = [&](ID3D11RenderTargetView* target_rtv, ID3D11UnorderedAccessView* u7_uav_ptr,
                               ID3D11ShaderResourceView* t49_srv, ID3D11ShaderResourceView* t50_srv) {
      ID3D11RenderTargetView* rtvs_local[1] = {target_rtv};
      if (u7_uav_ptr != nullptr) {
        ID3D11UnorderedAccessView* u7_arr[1] = {u7_uav_ptr};
        context_->OMSetRenderTargetsAndUnorderedAccessViews(1u, rtvs_local, glass_dsv, 7u, 1u, u7_arr, &init0);
      } else {
        context_->OMSetRenderTargets(1u, rtvs_local, glass_dsv);
      }
      context_->OMSetDepthStencilState(glass_ds, 0u);
      for (const CmdDraw& gcmd : wrv_glass_draws_) {
        bool premul = false;
        if (auto bit = blend_states_.find(static_cast<uint32_t>(gcmd.blend_state_id)); bit != blend_states_.end()) {
          D3D11_BLEND_DESC bd = {};
          bit->second->GetDesc(&bd);
          premul = bd.RenderTarget[0].BlendEnable && bd.RenderTarget[0].SrcBlend == D3D11_BLEND_ONE;
        }
        context_->OMSetBlendState(premul ? glass_premul_bs.Get() : glass_alpha_bs.Get(), zero_f, 0xFFFFFFFFu);

        context_->IASetPrimitiveTopology(static_cast<D3D11_PRIMITIVE_TOPOLOGY>(gcmd.topology));
        context_->IASetInputLayout(GetOrCreateInputLayout(gcmd.input_layout_id, gcmd.vs_id));
        if (gcmd.ib_dyn_size > 0u) {
          ID3D11Buffer* ib = UploadDynamicSlice(&dyn_ib_, D3D11_BIND_INDEX_BUFFER, gcmd.ib_dyn_offset, gcmd.ib_dyn_size);
          context_->IASetIndexBuffer(ib, static_cast<DXGI_FORMAT>(gcmd.ib_format), 0u);
        } else if (gcmd.ib_resource_id != kInvalidId) {
          context_->IASetIndexBuffer(GetBuffer(gcmd.ib_resource_id), static_cast<DXGI_FORMAT>(gcmd.ib_format),
                                     gcmd.ib_offset);
        } else {
          context_->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0u);
        }

        const uint32_t vb_count = std::min(gcmd.vb_count, kMaxVbs);
        std::array<ID3D11Buffer*, kMaxVbs> vbs = {};
        std::array<UINT, kMaxVbs> strides = {};
        std::array<UINT, kMaxVbs> offsets = {};
        for (uint32_t i = 0u; i < vb_count; ++i) {
          const VbBinding& vb = gcmd.vbs[i];
          strides[i] = vb.stride;
          if (vb.dyn_size > 0u) {
            vbs[i] = UploadDynamicSlice(&dyn_vbs_[i], D3D11_BIND_VERTEX_BUFFER, vb.dyn_offset, vb.dyn_size);
            offsets[i] = 0u;
          } else {
            vbs[i] = GetBuffer(vb.resource_id);
            offsets[i] = vb.offset;
          }
        }
        context_->IASetVertexBuffers(0u, kMaxVbs, vbs.data(), strides.data(), offsets.data());

        auto bind_vs = shaders_.find(static_cast<uint32_t>(gcmd.vs_id));
        context_->VSSetShader((bind_vs != shaders_.end()) ? bind_vs->second.vs.Get() : nullptr, nullptr, 0u);
        auto bind_ps = shaders_.find(static_cast<uint32_t>(gcmd.ps_id));
        context_->PSSetShader((bind_ps != shaders_.end()) ? bind_ps->second.ps.Get() : nullptr, nullptr, 0u);
        context_->GSSetShader(nullptr, nullptr, 0u);

        ID3D11RasterizerState* rs = nullptr;
        if (gcmd.rs_state_id != kInvalidId) {
          if (auto it = rs_states_.find(static_cast<uint32_t>(gcmd.rs_state_id)); it != rs_states_.end()) {
            rs = it->second.Get();
          }
        }
        context_->RSSetState(rs);
        const uint32_t vp_count = std::min(gcmd.viewport_count, kMaxViewports);
        context_->RSSetViewports(vp_count, (vp_count > 0u) ? gcmd.viewports : nullptr);
        const uint32_t sc_count = std::min(gcmd.scissor_count, kMaxScissors);
        context_->RSSetScissorRects(sc_count, (sc_count > 0u) ? gcmd.scissors : nullptr);

        BindConstantBuffers(ShaderStage::VS, gcmd.vs_cbs);
        BindConstantBuffers(ShaderStage::PS, gcmd.ps_cbs);

        std::array<ID3D11ShaderResourceView*, kMaxSrvs> vs_srvs = {};
        std::array<ID3D11ShaderResourceView*, kMaxSrvs> ps_srvs = {};
        std::array<ID3D11SamplerState*, kMaxSamplers> vs_samps = {};
        std::array<ID3D11SamplerState*, kMaxSamplers> ps_samps = {};
        for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
          vs_srvs[i] = GetSrv(gcmd.vs_srvs[i]);
          ps_srvs[i] = GetSrv(gcmd.ps_srvs[i]);
        }
        for (uint32_t i = 0u; i < kMaxSamplers; ++i) {
          vs_samps[i] = GetSampler(gcmd.vs_samplers[i]);
          ps_samps[i] = GetSampler(gcmd.ps_samplers[i]);
        }
        context_->VSSetShaderResources(0u, kMaxSrvs, vs_srvs.data());
        context_->PSSetShaderResources(0u, kMaxSrvs, ps_srvs.data());
        if constexpr (kMaxSrvs <= 20u) {
          ID3D11ShaderResourceView* t20_srv = default_t20_3d_srv_.Get();
          context_->PSSetShaderResources(20u, 1u, &t20_srv);
        }
        if constexpr (kMaxSrvs <= 26u) {
          ID3D11ShaderResourceView* t26_srv = default_t26_3d_srv_.Get();
          context_->PSSetShaderResources(26u, 1u, &t26_srv);
        }
        ID3D11ShaderResourceView* frr_pair[2] = {t49_srv, t50_srv};
        context_->PSSetShaderResources(49u, 2u, frr_pair);
        context_->VSSetSamplers(0u, kMaxSamplers, vs_samps.data());
        context_->PSSetSamplers(0u, kMaxSamplers, ps_samps.data());

        switch (static_cast<DrawKind>(gcmd.draw_kind)) {
          case DrawKind::Draw:
            context_->Draw(gcmd.count, gcmd.first);
            break;
          case DrawKind::DrawIndexed:
            context_->DrawIndexed(gcmd.count, gcmd.first, gcmd.vertex_offset);
            break;
          case DrawKind::DrawInstanced:
            context_->DrawInstanced(gcmd.count, gcmd.instance_count, gcmd.first, gcmd.first_instance);
            break;
          case DrawKind::DrawIndexedInstanced:
            context_->DrawIndexedInstanced(gcmd.count, gcmd.instance_count, gcmd.first,
                                           gcmd.vertex_offset, gcmd.first_instance);
            break;
        }
      }
    };

    draw_glass_list(replay_tmp_rtv.Get(), lod_uav.Get(), nullptr, nullptr);

    UnbindRenderTargets();
    UnbindAllSrvs();
    context_->Flush();

    SaveGlassExportPng(lod_tex.Get(), ww, wh, out_dir / "glass_u7_export.png");

    // Inline diagnostic CS: measure exact reconstructed normal and reflection_dir
    // from wrv_forward_trace.cs_5_0.hlsl on all lod_export != 0 pixels.
    {
      static constexpr const char kGlassNormalDiagCsSource[] = R"hlsl(
Texture2D<uint> g_lod_export : register(t0);
RWTexture2D<float4> g_diag_out : register(u0);

cbuffer cb_scene : register(b0)
{
  float4x4 view_g : packoffset(c0);
  float4x4 viewInv_g : packoffset(c4);
  float4x4 proj_g : packoffset(c8);
  float4x4 projInv_g : packoffset(c12);
  float4x4 viewProjInv_g : packoffset(c20);
  float2 resolutionScaling_g : packoffset(c49);
};

cbuffer DiagDims : register(b1)
{
  uint2 g_dims;
  uint2 g_pad;
};

[numthreads(8, 8, 1)]
void main(uint2 trace_p : SV_DispatchThreadID)
{
  const uint full_w = g_dims.x;
  const uint full_h = g_dims.y;
  if (full_w == 0u || full_h == 0u || trace_p.x >= full_w || trace_p.y >= full_h) return;

  const uint packed = g_lod_export.Load(int3(trace_p, 0));
  if (packed == 0u)
  {
    g_diag_out[trace_p] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }

  const float depth = float(packed >> 8u) * (1.0 / 16777215.0);
  const float2 uv = (float2(trace_p) + 0.5) / float2(full_w, full_h);
  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 position = world_h.xyz / max(world_h.w, 1e-6);
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float3 view_dir = normalize(position - camera);

  const int2 offsets[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
  float3 neighbours[4] = {position, position, position, position};
  bool valid[4] = {false, false, false, false};
  float3 r1_neighbours[4] = {position, position, position, position};
  float r1_depth_diff[4] = {1e30, 1e30, 1e30, 1e30};
  bool r1_valid[4] = {false, false, false, false};
  const float depth_tolerance = max(depth * 0.12, 2e-4);
  [unroll]
  for (uint i = 0u; i < 4u; ++i)
  {
    for (uint r = 1u; r <= 3u; ++r)
    {
      const int2 coord = int2(trace_p) + offsets[i] * (int)r;
      if (coord.x < 0 || coord.y < 0 || coord.x >= (int)full_w || coord.y >= (int)full_h) break;
      const uint neighbour_packed = g_lod_export.Load(int3(coord, 0));
      if (neighbour_packed == 0u) break;
      const float neighbour_depth = float(neighbour_packed >> 8u) * (1.0 / 16777215.0);
      const float depth_diff = abs(neighbour_depth - depth);
      if (r > 1u && depth_diff > depth_tolerance) break;
      const float2 neighbour_uv = (float2(coord) + 0.5) / float2(full_w, full_h);
      const float4 neighbour_world_h =
          mul(float4(neighbour_uv.x * 2.0 - 1.0, 1.0 - neighbour_uv.y * 2.0, neighbour_depth, 1.0), viewProjInv_g);
      const float3 neighbour_world = neighbour_world_h.xyz / max(neighbour_world_h.w, 1e-6);
      if (r == 1u)
      {
        r1_neighbours[i] = neighbour_world;
        r1_depth_diff[i] = depth_diff;
        r1_valid[i] = true;
        if (depth_diff > depth_tolerance) break;
      }
      neighbours[i] = neighbour_world;
      valid[i] = true;
    }
  }
  float3 dx = 0.0;
  float3 dy = 0.0;
  bool dx_valid = false;
  bool dy_valid = false;
  if (valid[0] && valid[1])
  {
    dx = neighbours[1] - neighbours[0];
    dx_valid = true;
  }
  else if (valid[1])
  {
    dx = neighbours[1] - position;
    dx_valid = true;
  }
  else if (valid[0])
  {
    dx = position - neighbours[0];
    dx_valid = true;
  }
  else if (r1_valid[0] || r1_valid[1])
  {
    const bool use_right = r1_valid[1] && (!r1_valid[0] || r1_depth_diff[1] <= r1_depth_diff[0]);
    dx = use_right ? (r1_neighbours[1] - position) : (position - r1_neighbours[0]);
    dx_valid = true;
  }
  if (valid[2] && valid[3])
  {
    dy = neighbours[3] - neighbours[2];
    dy_valid = true;
  }
  else if (valid[3])
  {
    dy = neighbours[3] - position;
    dy_valid = true;
  }
  else if (valid[2])
  {
    dy = position - neighbours[2];
    dy_valid = true;
  }
  else if (r1_valid[2] || r1_valid[3])
  {
    const bool use_down = r1_valid[3] && (!r1_valid[2] || r1_depth_diff[3] <= r1_depth_diff[2]);
    dy = use_down ? (r1_neighbours[3] - position) : (position - r1_neighbours[2]);
    dy_valid = true;
  }
  float3 normal = 0.0;
  const float3 n = (dx_valid && dy_valid) ? cross(dx, dy) : 0.0;
  if (dot(n, n) > 1e-10)
  {
    normal = normalize(n);
    if (dot(normal, -view_dir) < 0.0) normal = -normal;
  }
  else
  {
    normal = -view_dir;
  }

  const float3 reflection_dir = reflect(view_dir, normal);
  g_diag_out[trace_p] = float4(normal * 0.5 + 0.5, reflection_dir.y < 0.0 ? 0.5 : 1.0);
}
)hlsl";

      ComPtr<ID3DBlob> cs_blob, err_blob;
      ComPtr<ID3D11ComputeShader> diag_cs;
      const HRESULT hr_cs = D3DCompile(kGlassNormalDiagCsSource, sizeof(kGlassNormalDiagCsSource) - 1u,
                                       "GlassNormalDiagCS", nullptr, nullptr, "main", "cs_5_0",
                                       D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &cs_blob, &err_blob);
      if (FAILED(hr_cs)) {
        std::cerr << std::format("D3DCompile failed for GlassNormalDiagCS: hr=0x{:08X}\n",
                                 static_cast<uint32_t>(hr_cs));
        if (err_blob) {
          std::cerr << static_cast<const char*>(err_blob->GetBufferPointer()) << "\n";
        }
      } else if (SUCCEEDED(device_->CreateComputeShader(cs_blob->GetBufferPointer(),
                                                        cs_blob->GetBufferSize(), nullptr, &diag_cs))) {
        ComPtr<ID3D11Texture2D> diag_tex;
        ComPtr<ID3D11UnorderedAccessView> diag_uav;
        ComPtr<ID3D11Buffer> dims_cb;
        D3D11_BUFFER_DESC dims_desc = {};
        dims_desc.ByteWidth = 16u;
        dims_desc.Usage = D3D11_USAGE_DEFAULT;
        dims_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        const uint32_t dims_data[4] = {ww, wh, 0u, 0u};
        D3D11_SUBRESOURCE_DATA dims_init = {dims_data, 0u, 0u};
        if (SUCCEEDED(device_->CreateTexture2D(&frr_desc, nullptr, &diag_tex)) &&
            SUCCEEDED(device_->CreateUnorderedAccessView(diag_tex.Get(), nullptr, &diag_uav)) &&
            SUCCEEDED(device_->CreateBuffer(&dims_desc, &dims_init, &dims_cb))) {
          if (wrv_lighting_cb_scene_.valid && wrv_lighting_cb_scene_.data_size > 0u) {
            const uint32_t clamped = std::min(wrv_lighting_cb_scene_.data_size, kMaxCbBytes);
            const uint32_t aligned = (clamped + 15u) & ~15u;
            if (ID3D11Buffer* cs_b0 = GetOrCreateCbBuffer(static_cast<uint32_t>(ShaderStage::CS), 0u, aligned)) {
              const uint32_t cap = cb_pool_[static_cast<uint32_t>(ShaderStage::CS)][0u].capacity;
              std::memset(cb_upload_scratch_.data(), 0, cap);
              std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + wrv_lighting_cb_scene_.data_offset,
                          std::min(clamped, cap));
              context_->UpdateSubresource(cs_b0, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
              context_->CSSetConstantBuffers(0u, 1u, &cs_b0);
            }
          }
          ID3D11Buffer* b1_diag = dims_cb.Get();
          context_->CSSetConstantBuffers(1u, 1u, &b1_diag);
          context_->CSSetShader(diag_cs.Get(), nullptr, 0u);
          ID3D11ShaderResourceView* diag_srv = lod_srv.Get();
          context_->CSSetShaderResources(0u, 1u, &diag_srv);
          ID3D11UnorderedAccessView* diag_uav_arr[1] = {diag_uav.Get()};
          context_->CSSetUnorderedAccessViews(0u, 1u, diag_uav_arr, &init0);
          context_->Dispatch((ww + 7u) / 8u, (wh + 7u) / 8u, 1u);
          UnbindComputeUavs();
          UnbindAllSrvs();
          context_->Flush();

          D3D11_TEXTURE2D_DESC sd = {};
          sd.Width = ww;
          sd.Height = wh;
          sd.MipLevels = 1u;
          sd.ArraySize = 1u;
          sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
          sd.SampleDesc.Count = 1u;
          sd.Usage = D3D11_USAGE_STAGING;
          sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
          ComPtr<ID3D11Texture2D> staging;
          if (SUCCEEDED(device_->CreateTexture2D(&sd, nullptr, &staging))) {
            context_->CopyResource(staging.Get(), diag_tex.Get());
            D3D11_MAPPED_SUBRESOURCE m = {};
            if (SUCCEEDED(context_->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &m))) {
              uint64_t total_px = 0u;
              uint64_t ny_gt_08 = 0u;
              uint64_t ny_le_08 = 0u;
              uint64_t refl_down = 0u;
              double sum_nx = 0.0;
              double sum_ny = 0.0;
              double sum_nz = 0.0;
              std::vector<uint8_t> bgra(static_cast<size_t>(ww) * wh * 4u, 0u);
              for (uint32_t y = 0u; y < wh; ++y) {
                const uint16_t* srow = reinterpret_cast<const uint16_t*>(
                    static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch);
                uint8_t* drow = bgra.data() + static_cast<size_t>(y) * ww * 4u;
                for (uint32_t x = 0u; x < ww; ++x) {
                  const float er = HalfToFloat(srow[x * 4u + 0u]);
                  const float eg = HalfToFloat(srow[x * 4u + 1u]);
                  const float eb = HalfToFloat(srow[x * 4u + 2u]);
                  const float ea = HalfToFloat(srow[x * 4u + 3u]);
                  if (ea > 0.0f) {
                    ++total_px;
                    const float nx = er * 2.0f - 1.0f;
                    const float ny = eg * 2.0f - 1.0f;
                    const float nz = eb * 2.0f - 1.0f;
                    sum_nx += nx;
                    sum_ny += ny;
                    sum_nz += nz;
                    if (ny > 0.8f) {
                      ++ny_gt_08;
                    } else {
                      ++ny_le_08;
                    }
                    if (ea < 0.75f) {
                      ++refl_down;
                    }
                    drow[x * 4u + 0u] = ClampUnorm8(eb);
                    drow[x * 4u + 1u] = ClampUnorm8(eg);
                    drow[x * 4u + 2u] = ClampUnorm8(er);
                    drow[x * 4u + 3u] = 255u;
                  } else {
                    drow[x * 4u + 3u] = 255u;
                  }
                }
              }
              context_->Unmap(staging.Get(), 0u);
              const double inv = total_px > 0u ? (1.0 / static_cast<double>(total_px)) : 0.0;
              std::cout << std::format(
                  "glass_normal_diag: total={} normal.y>0.8={} normal.y<=0.8={} reflection_dir.y<0={} "
                  "mean_normal=({:.5f}, {:.5f}, {:.5f})\n",
                  total_px, ny_gt_08, ny_le_08, refl_down, sum_nx * inv, sum_ny * inv, sum_nz * inv);
              const fs::path norm_path = out_dir / "glass_normal.png";
              if (SavePngBgra8(norm_path, ww, wh, bgra)) {
                std::cout << "Saved " << norm_path.string() << "\n";
              }
            }
          }
        }
      }
    }

    // Step 1b: Re-run wrv_probe_colour + mips using scene_copy_srv so probe_colour has the real lit scene.
    UploadWrvProbeAndClipmap();
    if (scene_copy_srv && wrv_probe_col_cs_ && wrv_probe_mips_cs_) {
      WrvPassCb col_pass_cb = {};
      col_pass_cb.pass_flags[1] = wrv_depth_inverted_;
      col_pass_cb.pass_flags[2] = 1u;  // Sora2nd
      const float response = 1.0f;
      std::memcpy(&col_pass_cb.trace_state[2], &response, sizeof(float));
      col_pass_cb.trace_state[3] = wrv_lighting_mrt0_srv_ ? 1u : 0u;
      context_->UpdateSubresource(cb_pass_.Get(), 0u, nullptr, &col_pass_cb, 0u, 0u);
      if (wrv_lighting_cb_scene_.valid && wrv_lighting_cb_scene_.data_size > 0u) {
        const uint32_t clamped = std::min(wrv_lighting_cb_scene_.data_size, kMaxCbBytes);
        const uint32_t aligned = (clamped + 15u) & ~15u;
        if (ID3D11Buffer* cs_b0 = GetOrCreateCbBuffer(static_cast<uint32_t>(ShaderStage::CS), 0u, aligned)) {
          const uint32_t cap = cb_pool_[static_cast<uint32_t>(ShaderStage::CS)][0u].capacity;
          std::memset(cb_upload_scratch_.data(), 0, cap);
          std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + wrv_lighting_cb_scene_.data_offset,
                      std::min(clamped, cap));
          context_->UpdateSubresource(cs_b0, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
          context_->CSSetConstantBuffers(0u, 1u, &cs_b0);
        }
      }
      ID3D11Buffer* b9_col = cb_probe_.Get();
      ID3D11Buffer* b12_col = cb_pass_.Get();
      context_->CSSetConstantBuffers(9u, 1u, &b9_col);
      context_->CSSetConstantBuffers(12u, 1u, &b12_col);
      context_->CSSetShader(wrv_probe_col_cs_.Get(), nullptr, 0u);
      ID3D11ShaderResourceView* col_srvs[4] = {scene_copy_srv.Get(), wrv_lighting_depth_srv_,
                                             wrv_lighting_mrt0_srv_, probe_depth_u32_srv_.Get()};
      context_->CSSetShaderResources(0u, 4u, col_srvs);
      ID3D11UnorderedAccessView* uav0 = probe_colour_mip_uavs_[0].Get();
      context_->CSSetUnorderedAccessViews(0u, 1u, &uav0, &init0);
      ID3D11SamplerState* s0 = wrv_linear_samp_.Get();
      context_->CSSetSamplers(0u, 1u, &s0);
      context_->Dispatch(kProbeRes / 8u, kProbeRes / 8u, 6u);
      UnbindComputeUavs();
      UnbindAllSrvs();

      context_->CSSetShader(wrv_probe_mips_cs_.Get(), nullptr, 0u);
      for (uint32_t mip = 1u; mip < kProbeMips; ++mip) {
        const uint32_t mw = std::max(1u, kProbeRes >> mip);
        ID3D11ShaderResourceView* src = probe_colour_mip_srvs_[mip - 1u].Get();
        ID3D11UnorderedAccessView* dst = probe_colour_mip_uavs_[mip].Get();
        context_->CSSetShaderResources(0u, 1u, &src);
        context_->CSSetUnorderedAccessViews(0u, 1u, &dst, &init0);
        context_->Dispatch((mw + 7u) / 8u, (mw + 7u) / 8u, 6u);
        UnbindComputeUavs();
        UnbindAllSrvs();
      }
      std::cout << "Re-dispatched wrv_probe_colour + mips from scene_copy_srv.\n";
    }

    // Step 2: Dispatch wrv_forward_trace.cs_5_0.hlsl (with exact WRV SSR settings).
    WrvReflectionCb refl_cb = {};
    refl_cb.dims[0] = ww;
    refl_cb.dims[1] = wh;
    refl_cb.dims[2] = ww;
    refl_cb.dims[3] = wh;
    refl_cb.flags[0] = 1u;  // Sora2nd
    refl_cb.flags[1] = wrv_depth_inverted_;
    refl_cb.flags[2] = 1u;
    refl_cb.miss[0] = 2.0f;
    refl_cb.miss[1] = 1.0f;
    refl_cb.miss[2] = 0.0f;  // t8 unbound for forward trace
    refl_cb.miss[3] = static_cast<float>(kProbeMips);
    refl_cb.rough[0] = 1.0f;
    refl_cb.rough[1] = 1.0f;
    refl_cb.apply[0] = refl_cb.apply[1] = refl_cb.apply[2] = refl_cb.apply[3] = 1.0f;
    refl_cb.ssr[0] = 1u;
    refl_cb.ssr_fade[0] = 0.55f;
    refl_cb.ssr_fade[1] = 0.20f;
    refl_cb.ssr_fade[2] = 1.0f;
    refl_cb.ssr_fade[3] = 1.0f;
    refl_cb.ssr_hit[0] = 0.10f;
    refl_cb.ssr_hit[1] = 1.0f;
    refl_cb.ssr_hit[2] = 0.30f;
    refl_cb.ssr_hit[3] = 5000.0f;
    refl_cb.ssr_flags[0] = 128u;
    context_->UpdateSubresource(cb_refl_.Get(), 0u, nullptr, &refl_cb, 0u, 0u);

    if (wrv_lighting_cb_scene_.valid && wrv_lighting_cb_scene_.data_size > 0u) {
      const uint32_t clamped = std::min(wrv_lighting_cb_scene_.data_size, kMaxCbBytes);
      const uint32_t aligned = (clamped + 15u) & ~15u;
      if (ID3D11Buffer* cs_b0 = GetOrCreateCbBuffer(static_cast<uint32_t>(ShaderStage::CS), 0u, aligned)) {
        const uint32_t cap = cb_pool_[static_cast<uint32_t>(ShaderStage::CS)][0u].capacity;
        std::memset(cb_upload_scratch_.data(), 0, cap);
        std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + wrv_lighting_cb_scene_.data_offset,
                    std::min(clamped, cap));
        context_->UpdateSubresource(cs_b0, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
        context_->CSSetConstantBuffers(0u, 1u, &cs_b0);
      }
    }
    ID3D11Buffer* b9 = cb_probe_.Get();
    ID3D11Buffer* b10 = cb_refl_.Get();
    ID3D11Buffer* b11 = cb_clipmap_.Get();
    ID3D11Buffer* b12 = cb_pass_.Get();
    context_->CSSetConstantBuffers(9u, 1u, &b9);
    context_->CSSetConstantBuffers(10u, 1u, &b10);
    context_->CSSetConstantBuffers(11u, 1u, &b11);
    context_->CSSetConstantBuffers(12u, 1u, &b12);

    ID3D11ShaderResourceView* trace_srvs[19] = {};
    trace_srvs[0] = lod_srv.Get();
    trace_srvs[1] = wrv_lighting_depth_srv_;
    trace_srvs[2] = wrv_lighting_mrt0_srv_;
    trace_srvs[3] = wrv_lighting_depth_srv_;
    trace_srvs[4] = scene_copy_srv.Get();
    trace_srvs[17] = probe_depth_u32_srv_.Get();
    trace_srvs[18] = probe_colour_srv_.Get();
    std::cout << std::format(
        "TRACE_SRVS: t0(lod)={} t1(depth)={} t2(mrt0)={} t3(hiz)={} t4(scene)={} t17(pdepth)={} t18(pcol)={}\n",
        lod_srv ? 1 : 0, wrv_lighting_depth_srv_ ? 1 : 0, wrv_lighting_mrt0_srv_ ? 1 : 0,
        wrv_lighting_depth_srv_ ? 1 : 0, scene_copy_srv ? 1 : 0,
        probe_depth_u32_srv_ ? 1 : 0, probe_colour_srv_ ? 1 : 0);
    if (scene_copy_tex) {
      LogFrrStats("scene_copy_t4", scene_copy_tex.Get(), ww, wh);
      SaveTexture2DPng(device_.Get(), context_.Get(), scene_copy_tex.Get(), 0u, out_dir / "scene_copy_t4.png");
    }
    if (wrv_lighting_mrt0_srv_) {
      ComPtr<ID3D11Resource> mrt0_res;
      wrv_lighting_mrt0_srv_->GetResource(&mrt0_res);
      std::cout << "  wrv_lighting_mrt0_srv_ bound=" << (mrt0_res ? 1 : 0) << "\n";
    }
    for (uint32_t slot : {19u, 20u, 26u}) {
      if (slot >= kMaxSrvs) {
        std::cout << std::format("  GLASS_DRAW[0] PS t{}: dropped (kMaxSrvs={})\n", slot, kMaxSrvs);
        continue;
      }
      const int32_t sid = wrv_glass_draws_[0].ps_srvs[slot];
      int32_t rid = kInvalidId;
      uint32_t rw = 0u, rh = 0u, rd = 0u, rfmt = 0u;
      if (sid != kInvalidId) {
        if (auto vit = views_.find(static_cast<uint32_t>(sid)); vit != views_.end()) {
          rid = vit->second.record.resource_id;
          if (auto rit = resources_.find(static_cast<uint32_t>(rid)); rit != resources_.end()) {
            rw = rit->second.meta.width;
            rh = rit->second.meta.height;
            rd = rit->second.meta.depth_or_array;
            rfmt = rit->second.meta.dxgi_format;
          }
        }
      }
      std::cout << std::format("  GLASS_DRAW[0] PS t{}: srv={} res={} ({}x{}x{} fmt={})\n",
                               slot, sid, rid, rw, rh, rd, rfmt);
    }
    ID3D11SamplerState* samps[3] = {wrv_linear_samp_.Get(), wrv_linear_samp_.Get(), wrv_point_samp_.Get()};
    context_->CSSetSamplers(0u, 3u, samps);

    // Compile per-pixel WRV forward trace diagnostic compute shader using the exact WRV headers/functions.
    ComPtr<ID3D11ComputeShader> trace_diag_cs;
    ComPtr<ID3D11Texture2D> diag_u_tex, diag_f0_tex, diag_f1_tex;
    ComPtr<ID3D11UnorderedAccessView> diag_u_uav, diag_f0_uav, diag_f1_uav;
    ComPtr<ID3D11Texture2D> diag_u_stage, diag_f0_stage, diag_f1_stage;
    {
      struct WrvDiagInclude : public ID3DInclude {
        fs::path root_dir;
        std::unordered_map<const void*, fs::path> parent_dirs;
        std::unordered_map<const void*, std::vector<uint8_t>> buffers;
        explicit WrvDiagInclude(fs::path root) : root_dir(std::move(root)) {}
        HRESULT STDMETHODCALLTYPE Open(D3D_INCLUDE_TYPE /*type*/, LPCSTR filename, LPCVOID parent_data,
                                       LPCVOID* out_data, UINT* out_bytes) override {
          fs::path base = root_dir;
          if (parent_data != nullptr) {
            if (auto it = parent_dirs.find(parent_data); it != parent_dirs.end()) {
              base = it->second;
            }
          }
          fs::path candidate = (base / filename).lexically_normal();
          if (!fs::exists(candidate)) {
            candidate = (root_dir / filename).lexically_normal();
          }
          std::vector<uint8_t> data;
          if (!ReadBinaryFile(candidate, &data)) {
            return E_FAIL;
          }
          const void* key = data.data();
          const UINT size = static_cast<UINT>(data.size());
          parent_dirs[key] = candidate.parent_path();
          buffers[key] = std::move(data);
          *out_data = key;
          *out_bytes = size;
          return S_OK;
        }
        HRESULT STDMETHODCALLTYPE Close(LPCVOID data) override {
          parent_dirs.erase(data);
          buffers.erase(data);
          return S_OK;
        }
      };

      static constexpr const char kWrvTraceDiagCsSource[] = R"hlsl(
#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"
#include "wrv_reflection_common.hlsli"
#include "wrv_reflection_trace.hlsli"

Texture2D<uint> g_lod_export : register(t0);
Texture2D<float4> g_depth : register(t1);
Texture2D<uint4> g_mrt0 : register(t2);
Texture2D<float> g_hiz : register(t3);
Texture2D<float4> g_scene : register(t4);
Texture2D<float4> g_motion : register(t5);
Texture2D<float4> g_sky : register(t7);
TextureCube<float4> g_env_cube : register(t8);
StructuredBuffer<uint4> g_refl_world_cache : register(t16);
Texture2DArray<uint> g_probe_front : register(t17);
Texture2DArray<float4> g_probe_colour : register(t18);

RWTexture2D<uint4> g_diag_u : register(u0);
RWTexture2D<float4> g_diag_f0 : register(u1);
RWTexture2D<float4> g_diag_f1 : register(u2);

SamplerState g_face_sampler : register(s0);
SamplerState g_linear_sampler : register(s1);
SamplerState g_point_sampler : register(s2);

cbuffer cb_scene : register(b0)
{
  float4x4 view_g : packoffset(c0);
  float4x4 viewInv_g : packoffset(c4);
  float4x4 proj_g : packoffset(c8);
  float4x4 projInv_g : packoffset(c12);
  float4x4 viewProjInv_g : packoffset(c20);
  float2 resolutionScaling_g : packoffset(c49);
};

[numthreads(8, 8, 1)]
void main(uint2 trace_p : SV_DispatchThreadID)
{
  const uint full_w = refl_dims.z;
  const uint full_h = refl_dims.w;
  if (full_w == 0u || full_h == 0u || trace_p.x >= full_w || trace_p.y >= full_h) return;

  const uint packed = g_lod_export.Load(int3(trace_p, 0));
  if (packed == 0u)
  {
    g_diag_u[trace_p] = uint4(0u, 0xFFu, 0xFFu, 0xFFu);
    g_diag_f0[trace_p] = float4(0.0, 0.0, 0.0, 0.0);
    g_diag_f1[trace_p] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }

  const float forward_roughness_scale = max(wrv_ao_params.y, 0.0);
  const bool forward_ssr = wrv_pass_flags.z != 0u;
  const float depth = float(packed >> 8u) * (1.0 / 16777215.0);
  const float lod = float(packed & 0xFFu) * (1.0 / 16.0);
  const float roughness = saturate((lod / max(refl_miss.w - 1.0, 1.0)) * forward_roughness_scale);
  const float2 uv = (float2(trace_p) + 0.5) / float2(full_w, full_h);
  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 position = world_h.xyz / max(world_h.w, 1e-6);
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float3 view_dir = normalize(position - camera);

  float3 normal = 0.0;
  if (wrv_pass_flags.y != 0u)
  {
    normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(trace_p, 0)).xy);
  }
  else
  {
    const int2 offsets[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
    float3 neighbours[4] = {position, position, position, position};
    bool valid[4] = {false, false, false, false};
    float3 r1_neighbours[4] = {position, position, position, position};
    float r1_depth_diff[4] = {1e30, 1e30, 1e30, 1e30};
    bool r1_valid[4] = {false, false, false, false};
    const float depth_tolerance = max(depth * 0.12, 2e-4);
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
      for (uint r = 1u; r <= 3u; ++r)
      {
        const int2 coord = int2(trace_p) + offsets[i] * (int)r;
        if (coord.x < 0 || coord.y < 0 || coord.x >= (int)full_w || coord.y >= (int)full_h) break;
        const uint neighbour_packed = g_lod_export.Load(int3(coord, 0));
        if (neighbour_packed == 0u) break;
        const float neighbour_depth = float(neighbour_packed >> 8u) * (1.0 / 16777215.0);
        const float depth_diff = abs(neighbour_depth - depth);
        if (r > 1u && depth_diff > depth_tolerance) break;
        const float2 neighbour_uv = (float2(coord) + 0.5) / float2(full_w, full_h);
        const float4 neighbour_world_h =
            mul(float4(neighbour_uv.x * 2.0 - 1.0, 1.0 - neighbour_uv.y * 2.0, neighbour_depth, 1.0), viewProjInv_g);
        const float3 neighbour_world = neighbour_world_h.xyz / max(neighbour_world_h.w, 1e-6);
        if (r == 1u)
        {
          r1_neighbours[i] = neighbour_world;
          r1_depth_diff[i] = depth_diff;
          r1_valid[i] = true;
          if (depth_diff > depth_tolerance) break;
        }
        neighbours[i] = neighbour_world;
        valid[i] = true;
      }
    }
    float3 dx = 0.0;
    float3 dy = 0.0;
    bool dx_valid = false;
    bool dy_valid = false;
    if (valid[0] && valid[1])
    {
      dx = neighbours[1] - neighbours[0];
      dx_valid = true;
    }
    else if (valid[1])
    {
      dx = neighbours[1] - position;
      dx_valid = true;
    }
    else if (valid[0])
    {
      dx = position - neighbours[0];
      dx_valid = true;
    }
    else if (r1_valid[0] || r1_valid[1])
    {
      const bool use_right = r1_valid[1] && (!r1_valid[0] || r1_depth_diff[1] <= r1_depth_diff[0]);
      dx = use_right ? (r1_neighbours[1] - position) : (position - r1_neighbours[0]);
      dx_valid = true;
    }
    if (valid[2] && valid[3])
    {
      dy = neighbours[3] - neighbours[2];
      dy_valid = true;
    }
    else if (valid[3])
    {
      dy = neighbours[3] - position;
      dy_valid = true;
    }
    else if (valid[2])
    {
      dy = position - neighbours[2];
      dy_valid = true;
    }
    else if (r1_valid[2] || r1_valid[3])
    {
      const bool use_down = r1_valid[3] && (!r1_valid[2] || r1_depth_diff[3] <= r1_depth_diff[2]);
      dy = use_down ? (r1_neighbours[3] - position) : (position - r1_neighbours[2]);
      dy_valid = true;
    }
    const float3 n = (dx_valid && dy_valid) ? cross(dx, dy) : 0.0;
    if (dot(n, n) > 1e-10)
    {
      normal = normalize(n);
      if (dot(normal, -view_dir) < 0.0) normal = -normal;
    }
    else
    {
      normal = -view_dir;
    }
  }

  const float3 reflection_dir = reflect(view_dir, normal);
  const float ndotv = dot(normal, -view_dir);
  uint flags = 1u;  // bit 0: valid floor pixel
  uint ssr_reject = 0xFFu;
  float3 ssr_rgb = 0.0;
  float ssr_weight = 0.0;
  if (forward_ssr && refl_ssr.x != 0u && roughness < 0.85)
  {
    flags |= 2u;  // bit 1: ssr attempted
    float3 screen_origin = float3(uv, depth);
    const float3 view_position = WrvSsrScreenToView(screen_origin, projInv_g);
    const float3 view_normal = normalize(mul(float4(normal, 0.0), view_g).xyz);
    const float ssr_bias = max(0.02, 0.002 * abs(view_position.z));
    const float3 biased_view = view_position + view_normal * ssr_bias;
    float3 march_view_origin = view_position;
    const float4 biased_clip = mul(float4(biased_view, 1.0), proj_g);
    if (biased_clip.w > 1e-5)
    {
      const float3 biased_ndc = biased_clip.xyz / biased_clip.w;
      const float3 biased_screen =
          float3(biased_ndc.x * 0.5 + 0.5, 0.5 - biased_ndc.y * 0.5, biased_ndc.z);
      if (all(biased_screen.xy >= 0.0) && all(biased_screen.xy <= 1.0))
      {
        march_view_origin = biased_view;
        screen_origin = biased_screen;
      }
    }
    const float3 view_direction = normalize(view_position);
    const float3 view_reflection = reflect(view_direction, view_normal);
    const float3 screen_direction = WrvSsrProjectDirection(march_view_origin, view_reflection, screen_origin, proj_g);
    const uint2 full = uint2(full_w, full_h);
    const uint max_intersections = clamp(refl_ssr_flags.x, 8u, 256u);
    bool exhausted = false;
    bool continued = false;
    const float3 hit = WrvSsrMarch(g_hiz, screen_origin, screen_direction, true, full, 0u, max_intersections,
                                   projInv_g, exhausted, continued);
    const float footprint_half_angle = roughness > 0.0 ? WrvReflectionHalfAngle(roughness) : 0.0;
    const WrvSsrHit trace = WrvSsrTraceHit(
        g_hiz, g_mrt0, g_scene, g_depth, g_motion, g_point_sampler, g_linear_sampler, screen_origin, uv, hit,
        screen_direction, full, full, projInv_g, viewProjInv_g, footprint_half_angle, exhausted, false,
        float2(1.0, 1.0));
    ssr_reject = trace.reject;
    ssr_rgb = trace.radiance;
    ssr_weight = WrvSsrHandoffWeight(uv, normal, view_dir, roughness, trace.confidence);
    if (any(ssr_rgb > 0.0)) flags |= 4u;  // bit 2: ssr_rgb > 0
  }

  uint probe_res = 0xFFu;
  uint fill_src = 0xFFu;
  float3 probe_hit = 0.0;
  float probe_distance = 0.0;
  float probe_lod = 0.0;
  if (ssr_weight < 0.99)
  {
    flags |= 8u;  // bit 3: probe ran
    const WrvReflectionResult reflection =
        WrvTraceReflection(position, normal, reflection_dir, roughness, camera, g_probe_front, g_probe_colour, g_sky,
                           g_env_cube, g_linear_sampler, g_refl_world_cache);
    probe_res = reflection.probe_result;
    fill_src = reflection.fill_source;
    if (reflection.probe_colour_weight > 0.0) flags |= 16u;  // bit 4: probe_colour_weight > 0
    if (any(reflection.radiance > 0.0)) flags |= 32u;        // bit 5: probe_radiance > 0
    const bool downward_miss = (reflection.probe_result == 1u && reflection_dir.y < -0.02);
    const bool probe_hole = ((reflection.probe_result == 2u || downward_miss) && reflection.cache_weight <= 0.0
                             && reflection.probe_colour_weight <= 0.0);
    if (probe_hole) flags |= 64u;                            // bit 6: probe_hole

    float3 dbg_hit = 0.0;
    float dbg_dist = 0.0;
    float3 dbg_centre = wrv_probe_front_centre.xyz;
    uint dbg_res = WrvTraceProbe(position, normal, reflection_dir, g_probe_front, dbg_hit, dbg_dist);
    uint hit_probe_id = (dbg_res == 3u) ? 0u : 0xFFu;
    if ((dbg_res == 1u || dbg_res == 2u) && wrv_probe_multi.x > 0u)
    {
      const uint extra_count = min(wrv_probe_multi.x, 4u);
      float best_d0 = 1e30;
      uint best_s0 = 0u;
      float3 best_c0 = 0.0;
      for (uint k = 1u; k <= extra_count; ++k)
      {
        const float4 extra = wrv_probe_extra_centres[k - 1u];
        if (extra.w < 0.5) continue;
        const float d = length(position - extra.xyz);
        if (d < best_d0)
        {
          best_d0 = d;
          best_c0 = extra.xyz;
          best_s0 = k * 6u;
        }
      }
      if (best_s0 != 0u)
      {
        float3 ch = 0.0;
        float cd = 0.0;
        if (WrvTraceProbeAt(position, normal, reflection_dir, g_probe_front, best_c0, best_s0, ch, cd) == 3u)
        {
          dbg_res = 3u;
          dbg_hit = ch;
          dbg_dist = cd;
          dbg_centre = best_c0;
          hit_probe_id = best_s0 / 6u;
        }
      }
    }
    flags |= (hit_probe_id & 0xFFu) << 8u;
    probe_hit = dbg_hit;
    probe_distance = dbg_dist;
    if (dbg_res == 3u && wrv_probe_trace.w >= 0.5f)
    {
      const float half_angle = roughness > 0.0 ? WrvReflectionHalfAngle(roughness) : 0.0;
      const float footprint_texels = 2.0 * tan(half_angle) * dbg_dist
          / max(length(dbg_hit - dbg_centre) * wrv_probe_trace.z, 1e-6);
      uint colour_w = 0u, colour_h = 0u, colour_faces = 0u, colour_levels = 1u;
      g_probe_colour.GetDimensions(0u, colour_w, colour_h, colour_faces, colour_levels);
      probe_lod = clamp(log2(max(footprint_texels, 1.0)) * max(wrv_probe_params.w, 0.0), 0.0,
                        min((float)max(colour_levels, 1u) - 1.0, 3.0));
    }
  }

  g_diag_u[trace_p] = uint4(flags, ssr_reject, probe_res, fill_src);
  g_diag_f0[trace_p] = float4(ssr_weight, position.y, probe_hit.y, probe_distance);
  g_diag_f1[trace_p] = float4(reflection_dir.y, ndotv, probe_lod, roughness);
}
)hlsl";

      WrvDiagInclude includer(wrv_shaders_dir_);
      ComPtr<ID3DBlob> cs_blob, err_blob;
      const HRESULT hr = D3DCompile(kWrvTraceDiagCsSource, sizeof(kWrvTraceDiagCsSource) - 1u,
                                    "wrv_trace_diag.cs_5_0.hlsl", nullptr, &includer, "main", "cs_5_0",
                                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &cs_blob, &err_blob);
      if (FAILED(hr)) {
        std::cerr << std::format("D3DCompile failed for wrv_trace_diag: hr=0x{:08X}\n",
                                 static_cast<uint32_t>(hr));
        if (err_blob && err_blob->GetBufferPointer()) {
          std::cerr << std::string_view(static_cast<const char*>(err_blob->GetBufferPointer()),
                                        err_blob->GetBufferSize()) << "\n";
        }
      } else if (SUCCEEDED(device_->CreateComputeShader(cs_blob->GetBufferPointer(),
                                                        cs_blob->GetBufferSize(), nullptr, &trace_diag_cs))) {
        D3D11_TEXTURE2D_DESC du = u32_desc;
        du.Format = DXGI_FORMAT_R32G32B32A32_UINT;
        du.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        D3D11_TEXTURE2D_DESC df = du;
        df.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        D3D11_TEXTURE2D_DESC su = du;
        su.BindFlags = 0u;
        su.Usage = D3D11_USAGE_STAGING;
        su.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        D3D11_TEXTURE2D_DESC sf = su;
        sf.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        if (FAILED(device_->CreateTexture2D(&du, nullptr, &diag_u_tex)) ||
            FAILED(device_->CreateUnorderedAccessView(diag_u_tex.Get(), nullptr, &diag_u_uav)) ||
            FAILED(device_->CreateTexture2D(&df, nullptr, &diag_f0_tex)) ||
            FAILED(device_->CreateUnorderedAccessView(diag_f0_tex.Get(), nullptr, &diag_f0_uav)) ||
            FAILED(device_->CreateTexture2D(&df, nullptr, &diag_f1_tex)) ||
            FAILED(device_->CreateUnorderedAccessView(diag_f1_tex.Get(), nullptr, &diag_f1_uav)) ||
            FAILED(device_->CreateTexture2D(&su, nullptr, &diag_u_stage)) ||
            FAILED(device_->CreateTexture2D(&sf, nullptr, &diag_f0_stage)) ||
            FAILED(device_->CreateTexture2D(&sf, nullptr, &diag_f1_stage))) {
          std::cerr << "Failed to create wrv_trace_diag textures.\n";
          trace_diag_cs.Reset();
        }
      }
    }

    const float rough_scales[1] = {0.0f};
    for (float rs : rough_scales) {
      WrvPassCb pass_cb = {};
      pass_cb.pass_flags[0] = 0u;
      pass_cb.pass_flags[1] = 0u;  // glass
      pass_cb.pass_flags[2] = 1u;  // SSR on
      pass_cb.pass_flags[3] = 0u;  // full-res
      pass_cb.ao_params[0] = 1.0f;
      pass_cb.ao_params[1] = rs;
      pass_cb.ao_params[2] = 0.0f;
      pass_cb.ao_params[3] = 0.0f;
      context_->UpdateSubresource(cb_pass_.Get(), 0u, nullptr, &pass_cb, 0u, 0u);

      context_->CSSetShader(wrv_glass_trace_cs_.Get(), nullptr, 0u);
      context_->CSSetShaderResources(0u, 19u, trace_srvs);
      ID3D11UnorderedAccessView* raw_uav_arr[1] = {frr_raw_uav.Get()};
      context_->CSSetUnorderedAccessViews(0u, 1u, raw_uav_arr, &init0);
      context_->Dispatch((ww + 7u) / 8u, (wh + 7u) / 8u, 1u);
      UnbindComputeUavs();
      UnbindAllSrvs();
      context_->Flush();
      LogFrrStats(std::format("glass_frr_raw[ao_y={:.1f}]", rs).c_str(), frr_raw_tex.Get(), ww, wh);
      if (rs == 0.0f) {
        const fs::path raw_path = out_dir / "glass_frr_raw.png";
        if (SaveTexture2DPng(device_.Get(), context_.Get(), frr_raw_tex.Get(), 0u, raw_path)) {
          std::cout << "Saved " << raw_path.string() << "\n";
        }
      }

      if (trace_diag_cs && (rs == 0.0f || rs == 0.2f)) {
        context_->CSSetShader(trace_diag_cs.Get(), nullptr, 0u);
        context_->CSSetShaderResources(0u, 19u, trace_srvs);
        ID3D11UnorderedAccessView* diag_uavs[3] = {diag_u_uav.Get(), diag_f0_uav.Get(), diag_f1_uav.Get()};
        const UINT diag_init[3] = {0u, 0u, 0u};
        context_->CSSetUnorderedAccessViews(0u, 3u, diag_uavs, diag_init);
        context_->Dispatch((ww + 7u) / 8u, (wh + 7u) / 8u, 1u);
        UnbindComputeUavs();
        UnbindAllSrvs();
        context_->Flush();

        context_->CopyResource(diag_u_stage.Get(), diag_u_tex.Get());
        context_->CopyResource(diag_f0_stage.Get(), diag_f0_tex.Get());
        context_->CopyResource(diag_f1_stage.Get(), diag_f1_tex.Get());
        D3D11_MAPPED_SUBRESOURCE mu = {}, mf0 = {}, mf1 = {};
        if (SUCCEEDED(context_->Map(diag_u_stage.Get(), 0u, D3D11_MAP_READ, 0u, &mu)) &&
            SUCCEEDED(context_->Map(diag_f0_stage.Get(), 0u, D3D11_MAP_READ, 0u, &mf0)) &&
            SUCCEEDED(context_->Map(diag_f1_stage.Get(), 0u, D3D11_MAP_READ, 0u, &mf1))) {
          struct Stat {
            double sum = 0.0;
            float mn = std::numeric_limits<float>::infinity();
            float mx = -std::numeric_limits<float>::infinity();
            uint64_t n = 0u;
            void Add(float v) {
              if (!std::isfinite(v)) return;
              sum += v;
              if (v < mn) mn = v;
              if (v > mx) mx = v;
              ++n;
            }
          };
          uint64_t valid_px = 0u;
          uint64_t ssr_attempted = 0u;
          uint64_t ssr_reject_hist[10] = {};
          uint64_t ssr_reject_other = 0u;
          uint64_t ssr_w_ge99 = 0u;
          uint64_t ssr_w_mid = 0u;
          uint64_t ssr_w_zero = 0u;
          uint64_t ssr_ge99_rgb_gt0 = 0u;
          uint64_t ssr_ge99_rgb_eq0 = 0u;

          uint64_t probe_ran = 0u;
          uint64_t probe_res_hist[4] = {};
          uint64_t probe_res_other = 0u;
          uint64_t probe_hole_cnt = 0u;
          uint64_t exact_fill1 = 0u;
          uint64_t exact_fill2 = 0u;
          uint64_t exact_fill_other = 0u;
          uint64_t exact_cw_gt0 = 0u;
          uint64_t exact_rad_gt0 = 0u;
          uint64_t exact_rad_eq0 = 0u;

          Stat st_pos_y, st_hit_y, st_dist, st_rdir_y, st_ndotv, st_lod;
          for (uint32_t y = 0u; y < wh; ++y) {
            const uint32_t* ru = reinterpret_cast<const uint32_t*>(
                static_cast<const uint8_t*>(mu.pData) + static_cast<size_t>(y) * mu.RowPitch);
            const float* rf0 = reinterpret_cast<const float*>(
                static_cast<const uint8_t*>(mf0.pData) + static_cast<size_t>(y) * mf0.RowPitch);
            const float* rf1 = reinterpret_cast<const float*>(
                static_cast<const uint8_t*>(mf1.pData) + static_cast<size_t>(y) * mf1.RowPitch);
            for (uint32_t x = 0u; x < ww; ++x) {
              const uint32_t flags = ru[x * 4u + 0u];
              if ((flags & 1u) == 0u) continue;
              ++valid_px;
              const uint32_t rej = ru[x * 4u + 1u];
              const uint32_t pres = ru[x * 4u + 2u];
              const uint32_t fsrc = ru[x * 4u + 3u];
              const float sw = rf0[x * 4u + 0u];
              const float pos_y = rf0[x * 4u + 1u];
              const float hit_y = rf0[x * 4u + 2u];
              const float dist = rf0[x * 4u + 3u];
              const float rdir_y = rf1[x * 4u + 0u];
              const float ndotv = rf1[x * 4u + 1u];
              const float plod = rf1[x * 4u + 2u];

              if ((flags & 2u) != 0u) {
                ++ssr_attempted;
                if (rej < 10u) ++ssr_reject_hist[rej];
                else ++ssr_reject_other;
              }
              if (sw >= 0.99f) {
                ++ssr_w_ge99;
                if ((flags & 4u) != 0u) ++ssr_ge99_rgb_gt0;
                else ++ssr_ge99_rgb_eq0;
              } else if (sw > 0.0f) {
                ++ssr_w_mid;
              } else {
                ++ssr_w_zero;
              }

              if ((flags & 8u) != 0u) {
                ++probe_ran;
                if (pres < 4u) ++probe_res_hist[pres];
                else ++probe_res_other;
                if ((flags & 64u) != 0u) ++probe_hole_cnt;
                if (pres == 3u) {
                  if (fsrc == 1u) ++exact_fill1;
                  else if (fsrc == 2u) ++exact_fill2;
                  else ++exact_fill_other;
                  if ((flags & 16u) != 0u) ++exact_cw_gt0;
                  if ((flags & 32u) != 0u) ++exact_rad_gt0;
                  else ++exact_rad_eq0;
                }
                st_pos_y.Add(pos_y);
                st_hit_y.Add(hit_y);
                st_dist.Add(dist);
                st_rdir_y.Add(rdir_y);
                st_ndotv.Add(ndotv);
                st_lod.Add(plod);
              }
            }
          }
          context_->Unmap(diag_u_stage.Get(), 0u);
          context_->Unmap(diag_f0_stage.Get(), 0u);
          context_->Unmap(diag_f1_stage.Get(), 0u);

          const auto pct = [&](uint64_t v, uint64_t denom) {
            return denom > 0u ? (100.0 * static_cast<double>(v) / static_cast<double>(denom)) : 0.0;
          };
          std::cout << std::format("\n=== TRACE_DIAG [rs={:.1f}] valid_floor_pixels={} ===\n", rs, valid_px);
          std::cout << std::format("  SSR attempted: {} ({:.2f}%)\n", ssr_attempted, pct(ssr_attempted, valid_px));
          static const char* kRejNames[10] = {
              "0=accepted", "1=offscreen", "2=self-hit", "3=sky", "4=backface",
              "5=maxlength", "6=thick_conv", "7=thick_exhaust", "8=reproj_offscreen", "9=water_other"};
          for (uint32_t i = 0u; i <= 8u; ++i) {
            std::cout << std::format("    reject {}: {} ({:.2f}%)\n",
                                     kRejNames[i], ssr_reject_hist[i], pct(ssr_reject_hist[i], ssr_attempted));
          }
          if (ssr_reject_other > 0u || ssr_reject_hist[9] > 0u) {
            std::cout << std::format("    reject 9/other: {}\n", ssr_reject_hist[9] + ssr_reject_other);
          }
          std::cout << std::format("  SSR weight: >=0.99={} ({:.2f}%)  (0,0.99)={} ({:.2f}%)  ==0={} ({:.2f}%)\n",
                                   ssr_w_ge99, pct(ssr_w_ge99, valid_px),
                                   ssr_w_mid, pct(ssr_w_mid, valid_px),
                                   ssr_w_zero, pct(ssr_w_zero, valid_px));
          std::cout << std::format("  SSR weight>=0.99 rgb: >0={} ({:.2f}%)  ==0={} ({:.2f}%)\n",
                                   ssr_ge99_rgb_gt0, pct(ssr_ge99_rgb_gt0, ssr_w_ge99),
                                   ssr_ge99_rgb_eq0, pct(ssr_ge99_rgb_eq0, ssr_w_ge99));
          std::cout << std::format("  Probe ran (ssr_weight<0.99): {} ({:.2f}%)  probe_hole={}\n",
                                   probe_ran, pct(probe_ran, valid_px), probe_hole_cnt);
          static const char* kProbeNames[4] = {"0=unavailable", "1=miss", "2=thick_hit", "3=exact_hit"};
          for (uint32_t i = 0u; i < 4u; ++i) {
            std::cout << std::format("    probe_result {}: {} ({:.2f}%)\n",
                                     kProbeNames[i], probe_res_hist[i], pct(probe_res_hist[i], probe_ran));
          }
          if (probe_res_other > 0u) {
            std::cout << std::format("    probe_result other: {}\n", probe_res_other);
          }
          const uint64_t exact_cnt = probe_res_hist[3];
          std::cout << std::format("  For probe_result==3 (exact_hit={}):\n", exact_cnt);
          std::cout << std::format("    fill_source==1 (colour cube): {} ({:.2f}%)\n",
                                   exact_fill1, pct(exact_fill1, exact_cnt));
          std::cout << std::format("    fill_source==2 (miss fallback): {} ({:.2f}%)\n",
                                   exact_fill2, pct(exact_fill2, exact_cnt));
          if (exact_fill_other > 0u) {
            std::cout << std::format("    fill_source other: {}\n", exact_fill_other);
          }
          std::cout << std::format("    probe_colour_weight>0: {} ({:.2f}%)\n",
                                   exact_cw_gt0, pct(exact_cw_gt0, exact_cnt));
          std::cout << std::format("    probe_radiance>0: {} ({:.2f}%)  ==0: {} ({:.2f}%)\n",
                                   exact_rad_gt0, pct(exact_rad_gt0, exact_cnt),
                                   exact_rad_eq0, pct(exact_rad_eq0, exact_cnt));
          auto print_stat = [](const char* name, const Stat& s) {
            if (s.n == 0u) {
              std::cout << std::format("    {}: n=0\n", name);
              return;
            }
            std::cout << std::format("    {}: mean={:.5f} min={:.5f} max={:.5f} (n={})\n",
                                     name, s.sum / static_cast<double>(s.n), s.mn, s.mx, s.n);
          };
          std::cout << "  Probe stats (all ssr_weight<0.99 pixels):\n";
          print_stat("position.y", st_pos_y);
          print_stat("probe_hit.y", st_hit_y);
          print_stat("probe_distance", st_dist);
          print_stat("reflection_dir.y", st_rdir_y);
          print_stat("dot(normal,-view_dir)", st_ndotv);
          print_stat("probe_lod", st_lod);
        } else {
          context_->Unmap(diag_u_stage.Get(), 0u);
          context_->Unmap(diag_f0_stage.Get(), 0u);
          context_->Unmap(diag_f1_stage.Get(), 0u);
          std::cerr << "Failed to map wrv_trace_diag staging textures.\n";
        }
      }

      // Step 3: Dispatch wrv_forward_filter.cs_5_0.hlsl.
      context_->CSSetShader(wrv_glass_filter_cs_.Get(), nullptr, 0u);
      ID3D11ShaderResourceView* filt_srvs[4] = {frr_raw_srv.Get(), lod_srv.Get(),
                                                wrv_lighting_depth_srv_, wrv_lighting_mrt0_srv_};
      context_->CSSetShaderResources(0u, 4u, filt_srvs);
      ID3D11UnorderedAccessView* filt_uav_arr[1] = {frr_filt_uav.Get()};
      context_->CSSetUnorderedAccessViews(0u, 1u, filt_uav_arr, &init0);
      context_->Dispatch((ww + 7u) / 8u, (wh + 7u) / 8u, 1u);
      UnbindComputeUavs();
      UnbindAllSrvs();
      context_->Flush();
      LogFrrStats(std::format("glass_frr_filtered[ao_y={:.1f}]", rs).c_str(), frr_filt_tex.Get(), ww, wh);
      if (rs == 0.0f) {
        const fs::path filt_path = out_dir / "glass_frr_filtered.png";
        if (SaveTexture2DPng(device_.Get(), context_.Get(), frr_filt_tex.Get(), 0u, filt_path)) {
          std::cout << "Saved " << filt_path.string() << "\n";
        }
      }
    }

    // Remote overhang probe diagnostic (--wrv-remote-probe).
    if (wrv_remote_probe_enabled_ && wrv_remote_target_cs_) {
      std::cout << "\n=== WRV REMOTE PROBE ===\n";
      // Step R1: Run wrv_probe_remote_target.cs_5_0.hlsl to compute exact remote_pos from glass_frr_raw.
      D3D11_BUFFER_DESC acc_desc = {};
      acc_desc.ByteWidth = 16u;
      acc_desc.Usage = D3D11_USAGE_DEFAULT;
      acc_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      acc_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
      ComPtr<ID3D11Buffer> acc_buf, acc_stage;
      ComPtr<ID3D11UnorderedAccessView> acc_uav;
      bool got_remote = false;
      float remote_pos[3] = {};
      uint32_t remote_count = 0u;
      if (SUCCEEDED(device_->CreateBuffer(&acc_desc, nullptr, &acc_buf))) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC auav = {};
        auav.Format = DXGI_FORMAT_R32_TYPELESS;
        auav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        auav.Buffer.FirstElement = 0u;
        auav.Buffer.NumElements = 4u;
        auav.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        D3D11_BUFFER_DESC st_desc = {};
        st_desc.ByteWidth = 16u;
        st_desc.Usage = D3D11_USAGE_STAGING;
        st_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(device_->CreateUnorderedAccessView(acc_buf.Get(), &auav, &acc_uav)) &&
            SUCCEEDED(device_->CreateBuffer(&st_desc, nullptr, &acc_stage))) {
          UploadWrvProbeAndClipmap();
          const UINT zero_u[4] = {0u, 0u, 0u, 0u};
          context_->ClearUnorderedAccessViewUint(acc_uav.Get(), zero_u);
          if (wrv_lighting_cb_scene_.valid && wrv_lighting_cb_scene_.data_size > 0u) {
            const uint32_t clamped = std::min(wrv_lighting_cb_scene_.data_size, kMaxCbBytes);
            const uint32_t aligned = (clamped + 15u) & ~15u;
            if (ID3D11Buffer* cs_b0 = GetOrCreateCbBuffer(static_cast<uint32_t>(ShaderStage::CS), 0u, aligned)) {
              const uint32_t cap = cb_pool_[static_cast<uint32_t>(ShaderStage::CS)][0u].capacity;
              std::memset(cb_upload_scratch_.data(), 0, cap);
              std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + wrv_lighting_cb_scene_.data_offset,
                          std::min(clamped, cap));
              context_->UpdateSubresource(cs_b0, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
              context_->CSSetConstantBuffers(0u, 1u, &cs_b0);
            }
          }
          ID3D11Buffer* rb9 = cb_probe_.Get();
          context_->CSSetConstantBuffers(9u, 1u, &rb9);
          context_->CSSetShader(wrv_remote_target_cs_.Get(), nullptr, 0u);
          ID3D11ShaderResourceView* r_srvs[2] = {lod_srv.Get(), frr_raw_srv.Get()};
          context_->CSSetShaderResources(0u, 2u, r_srvs);
          ID3D11UnorderedAccessView* r_uavs[1] = {acc_uav.Get()};
          context_->CSSetUnorderedAccessViews(0u, 1u, r_uavs, &init0);
          context_->Dispatch((ww + 63u) / 64u, (wh + 63u) / 64u, 1u);
          UnbindComputeUavs();
          UnbindAllSrvs();
          context_->Flush();

          context_->CopyResource(acc_stage.Get(), acc_buf.Get());
          D3D11_MAPPED_SUBRESOURCE am = {};
          if (SUCCEEDED(context_->Map(acc_stage.Get(), 0u, D3D11_MAP_READ, 0u, &am))) {
            const int32_t* vals = static_cast<const int32_t*>(am.pData);
            const uint32_t count = static_cast<uint32_t>(vals[3]);
            remote_count = count;
            if (count > 0u) {
              const float denom = static_cast<float>(count) * 16.0f;
              remote_pos[0] = static_cast<float>(vals[0]) / denom;
              remote_pos[1] = static_cast<float>(vals[1]) / denom + 1.5f;
              remote_pos[2] = static_cast<float>(vals[2]) / denom;
              got_remote = true;
            }
            std::cout << std::format(
                "REMOTE_TARGET: raw_sum=({}, {}, {}) count={}\n",
                vals[0], vals[1], vals[2], count);
            context_->Unmap(acc_stage.Get(), 0u);
          }
        }
      }

      if (!got_remote) {
        std::cout << "REMOTE_TARGET: count == 0; skipping remote probe capture.\n";
      } else {
        const float dx = remote_pos[0] - wrv_cam_pos_[0];
        const float dy = remote_pos[1] - wrv_cam_pos_[1];
        const float dz = remote_pos[2] - wrv_cam_pos_[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        std::cout << std::format(
            "REMOTE_TARGET: cam=({:.4f}, {:.4f}, {:.4f}) remote_pos=({:.4f}, {:.4f}, {:.4f}) count={} dist={:.4f}\n",
            wrv_cam_pos_[0], wrv_cam_pos_[1], wrv_cam_pos_[2],
            remote_pos[0], remote_pos[1], remote_pos[2], remote_count, dist);

        // Step R2: Re-run the exact same probe capture pass into remote_probe_* centred at remote_pos.
        const UINT empty_u[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
        const float zero_col[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        context_->ClearUnorderedAccessViewUint(remote_probe_depth_u32_uav_.Get(), empty_u);
        context_->ClearRenderTargetView(remote_probe_colour_rtv_.Get(), zero_col);
        context_->ClearDepthStencilView(remote_probe_dsv_.Get(),
                                        D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0u);

        WrvProbeCb cap_cb = {};
        cap_cb.front_centre[0] = wrv_cam_pos_[0];
        cap_cb.front_centre[1] = wrv_cam_pos_[1];
        cap_cb.front_centre[2] = wrv_cam_pos_[2];
        cap_cb.front_centre[3] = 1.0f;
        cap_cb.back_centre[0] = remote_pos[0];
        cap_cb.back_centre[1] = remote_pos[1];
        cap_cb.back_centre[2] = remote_pos[2];
        cap_cb.back_centre[3] = 1.0f;
        cap_cb.params[0] = kProbeRange;
        cap_cb.params[1] = static_cast<float>(kProbeRes);
        cap_cb.params[2] = 1.0f;  // target back (remote)
        cap_cb.params[3] = 0.0f;
        cap_cb.trace[0] = 96.0f;
        cap_cb.trace[1] = 0.25f;
        cap_cb.trace[2] = (3.14159265358979323846f * 0.5f) / static_cast<float>(kProbeRes);
        cap_cb.trace[3] = 1.0f;
        context_->UpdateSubresource(cb_probe_.Get(), 0u, nullptr, &cap_cb, 0u, 0u);

        uint32_t remote_draws = 0u;
        for (const CmdDraw& pcmd : wrv_probe_draw_cmds_) {
          UnbindAllSrvs();
          UnbindComputeUavs();
          UnbindRenderTargets();

          ID3D11RenderTargetView* rtvs[1] = {remote_probe_colour_rtv_.Get()};
          ID3D11UnorderedAccessView* uavs[1] = {remote_probe_depth_u32_uav_.Get()};
          context_->OMSetRenderTargetsAndUnorderedAccessViews(1u, rtvs, remote_probe_dsv_.Get(),
                                                              1u, 1u, uavs, &init0);

          D3D11_VIEWPORT vp = {};
          vp.Width = static_cast<float>(kProbeRes);
          vp.Height = static_cast<float>(kProbeRes);
          vp.MinDepth = 0.0f;
          vp.MaxDepth = 1.0f;
          context_->RSSetViewports(1u, &vp);
          context_->RSSetScissorRects(0u, nullptr);
          context_->RSSetState(wrv_rs_.Get());
          context_->OMSetDepthStencilState(wrv_ds_.Get(), 0u);
          const float bf[4] = {0.0f, 0.0f, 0.0f, 0.0f};
          context_->OMSetBlendState(wrv_bs_.Get(), bf, 0xFFFFFFFFu);

          // Bind IA + VS from the recorded draw command.
          context_->IASetPrimitiveTopology(static_cast<D3D11_PRIMITIVE_TOPOLOGY>(pcmd.topology));
          context_->IASetInputLayout(GetOrCreateInputLayout(pcmd.input_layout_id, pcmd.vs_id));
          if (pcmd.ib_dyn_size > 0u) {
            ID3D11Buffer* ib = UploadDynamicSlice(&dyn_ib_, D3D11_BIND_INDEX_BUFFER,
                                                  pcmd.ib_dyn_offset, pcmd.ib_dyn_size);
            context_->IASetIndexBuffer(ib, static_cast<DXGI_FORMAT>(pcmd.ib_format), 0u);
          } else if (pcmd.ib_resource_id != kInvalidId) {
            context_->IASetIndexBuffer(GetBuffer(pcmd.ib_resource_id),
                                       static_cast<DXGI_FORMAT>(pcmd.ib_format), pcmd.ib_offset);
          } else {
            context_->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0u);
          }
          const uint32_t vb_count = std::min(pcmd.vb_count, kMaxVbs);
          std::array<ID3D11Buffer*, kMaxVbs> vbs = {};
          std::array<UINT, kMaxVbs> strides = {};
          std::array<UINT, kMaxVbs> offsets = {};
          for (uint32_t i = 0u; i < vb_count; ++i) {
            const VbBinding& vb = pcmd.vbs[i];
            strides[i] = vb.stride;
            if (vb.dyn_size > 0u) {
              vbs[i] = UploadDynamicSlice(&dyn_vbs_[i], D3D11_BIND_VERTEX_BUFFER, vb.dyn_offset, vb.dyn_size);
              offsets[i] = 0u;
            } else {
              vbs[i] = GetBuffer(vb.resource_id);
              offsets[i] = vb.offset;
            }
          }
          context_->IASetVertexBuffers(0u, kMaxVbs, vbs.data(), strides.data(), offsets.data());

          auto vs_it = shaders_.find(static_cast<uint32_t>(pcmd.vs_id));
          context_->VSSetShader((vs_it != shaders_.end()) ? vs_it->second.vs.Get() : nullptr, nullptr, 0u);
          BindConstantBuffers(ShaderStage::VS, pcmd.vs_cbs);
          std::array<ID3D11ShaderResourceView*, kMaxSrvs> vs_srvs = {};
          std::array<ID3D11SamplerState*, kMaxSamplers> vs_samps = {};
          for (uint32_t i = 0u; i < kMaxSrvs; ++i) vs_srvs[i] = GetSrv(pcmd.vs_srvs[i]);
          for (uint32_t i = 0u; i < kMaxSamplers; ++i) vs_samps[i] = GetSampler(pcmd.vs_samplers[i]);
          context_->VSSetShaderResources(0u, kMaxSrvs, vs_srvs.data());
          context_->VSSetSamplers(0u, kMaxSamplers, vs_samps.data());

          ID3D11GeometryShader* probe_gs = wrv_gs_.Get();
          if (vs_it != shaders_.end() && vs_it->second.texcoord0_reg >= 1 && vs_it->second.texcoord0_reg <= 6 &&
              wrv_uv_gs_[static_cast<size_t>(vs_it->second.texcoord0_reg - 1)]) {
            probe_gs = wrv_uv_gs_[static_cast<size_t>(vs_it->second.texcoord0_reg - 1)].Get();
          }
          context_->GSSetShader(probe_gs, nullptr, 0u);
          context_->PSSetShader(wrv_probe_ps_.Get(), nullptr, 0u);
          ID3D11Buffer* b9_gs = cb_probe_.Get();
          ID3D11Buffer* b11_ps = cb_clipmap_.Get();
          context_->GSSetConstantBuffers(9u, 1u, &b9_gs);
          context_->PSSetConstantBuffers(9u, 1u, &b9_gs);
          context_->PSSetConstantBuffers(11u, 1u, &b11_ps);
          const CbBinding& scene_cb = (pcmd.vs_cbs[2].valid && pcmd.vs_cbs[2].data_size >= 384u)
                                          ? pcmd.vs_cbs[2]
                                          : wrv_lighting_cb_scene_;
          if (scene_cb.data_size > 0u && scene_cb.data_offset + scene_cb.data_size <= cb_data_.size()) {
            const uint32_t clamped = std::min(scene_cb.data_size, kMaxCbBytes);
            const uint32_t aligned = (clamped + 15u) & ~15u;
            if (ID3D11Buffer* gs_b2 = GetOrCreateCbBuffer(static_cast<uint32_t>(ShaderStage::GS), 2u, aligned)) {
              const uint32_t cap = cb_pool_[static_cast<uint32_t>(ShaderStage::GS)][2u].capacity;
              std::memset(cb_upload_scratch_.data(), 0, cap);
              std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + scene_cb.data_offset,
                          std::min(clamped, cap));
              context_->UpdateSubresource(gs_b2, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
              context_->GSSetConstantBuffers(2u, 1u, &gs_b2);
              context_->PSSetConstantBuffers(0u, 1u, &gs_b2);
            }
          }
          ID3D11ShaderResourceView* ps_srvs[kMaxSrvs] = {};
          ps_srvs[0] = GetSrv(pcmd.ps_srvs[0]);
          const auto ps_it = shaders_.find(static_cast<uint32_t>(pcmd.ps_id));
          if (ps_it != shaders_.end() && ps_it->second.has_tex1) {
            if (ID3D11ShaderResourceView* t1 = GetSrv(pcmd.ps_srvs[1])) {
              D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
              t1->GetDesc(&view_desc);
              if (view_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D
                  && IsColourOverlayFormat(view_desc.Format)) {
                ps_srvs[1] = t1;
              }
            }
          }
          ps_srvs[3] = lamp_srv_.Get();
          ID3D11SamplerState* ps_s0[1] = {GetSampler(pcmd.ps_samplers[0])};
          if (!ps_s0[0]) ps_s0[0] = wrv_linear_samp_.Get();
          context_->PSSetShaderResources(0u, kMaxSrvs, ps_srvs);
          context_->PSSetSamplers(0u, 1u, ps_s0);

          switch (static_cast<DrawKind>(pcmd.draw_kind)) {
            case DrawKind::Draw:
              context_->Draw(pcmd.count, pcmd.first);
              break;
            case DrawKind::DrawIndexed:
              context_->DrawIndexed(pcmd.count, pcmd.first, pcmd.vertex_offset);
              break;
            case DrawKind::DrawInstanced:
              context_->DrawInstanced(pcmd.count, pcmd.instance_count, pcmd.first, pcmd.first_instance);
              break;
            case DrawKind::DrawIndexedInstanced:
              context_->DrawIndexedInstanced(pcmd.count, pcmd.instance_count, pcmd.first,
                                             pcmd.vertex_offset, pcmd.first_instance);
              break;
          }
          context_->GSSetShader(nullptr, nullptr, 0u);
          UnbindRenderTargets();
          ++remote_draws;
        }
        std::cout << std::format("Captured {} draws into remote probe at ({:.4f}, {:.4f}, {:.4f}).\n",
                                 remote_draws, remote_pos[0], remote_pos[1], remote_pos[2]);
        LogProbeColourStats("remote_probe_colour[after_capture]",
                            remote_probe_colour_.Get(), remote_probe_depth_u32_.Get());

        // Step R3: Run wrv_probe_colour.cs_5_0.hlsl + mips on remote probe slices with front_centre = remote_pos.
        if (scene_copy_srv && wrv_probe_col_cs_ && wrv_probe_mips_cs_) {
          WrvProbeCb rem_col_cb = cap_cb;
          rem_col_cb.front_centre[0] = remote_pos[0];
          rem_col_cb.front_centre[1] = remote_pos[1];
          rem_col_cb.front_centre[2] = remote_pos[2];
          rem_col_cb.front_centre[3] = 1.0f;
          rem_col_cb.params[2] = 0.0f;
          context_->UpdateSubresource(cb_probe_.Get(), 0u, nullptr, &rem_col_cb, 0u, 0u);

          WrvPassCb col_pass_cb = {};
          col_pass_cb.pass_flags[1] = wrv_depth_inverted_;
          col_pass_cb.pass_flags[2] = 1u;  // Sora2nd
          const float response = 1.0f;
          std::memcpy(&col_pass_cb.trace_state[2], &response, sizeof(float));
          col_pass_cb.trace_state[3] = wrv_lighting_mrt0_srv_ ? 1u : 0u;
          context_->UpdateSubresource(cb_pass_.Get(), 0u, nullptr, &col_pass_cb, 0u, 0u);

          if (wrv_lighting_cb_scene_.valid && wrv_lighting_cb_scene_.data_size > 0u) {
            const uint32_t clamped = std::min(wrv_lighting_cb_scene_.data_size, kMaxCbBytes);
            const uint32_t aligned = (clamped + 15u) & ~15u;
            if (ID3D11Buffer* cs_b0 = GetOrCreateCbBuffer(static_cast<uint32_t>(ShaderStage::CS), 0u, aligned)) {
              const uint32_t cap = cb_pool_[static_cast<uint32_t>(ShaderStage::CS)][0u].capacity;
              std::memset(cb_upload_scratch_.data(), 0, cap);
              std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + wrv_lighting_cb_scene_.data_offset,
                          std::min(clamped, cap));
              context_->UpdateSubresource(cs_b0, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
              context_->CSSetConstantBuffers(0u, 1u, &cs_b0);
            }
          }
          ID3D11Buffer* rb9 = cb_probe_.Get();
          ID3D11Buffer* rb12 = cb_pass_.Get();
          context_->CSSetConstantBuffers(9u, 1u, &rb9);
          context_->CSSetConstantBuffers(12u, 1u, &rb12);
          context_->CSSetShader(wrv_probe_col_cs_.Get(), nullptr, 0u);
          ID3D11ShaderResourceView* rcol_srvs[4] = {scene_copy_srv.Get(), wrv_lighting_depth_srv_,
                                                  wrv_lighting_mrt0_srv_, remote_probe_depth_u32_srv_.Get()};
          context_->CSSetShaderResources(0u, 4u, rcol_srvs);
          ID3D11UnorderedAccessView* ruav0 = remote_probe_colour_mip_uavs_[0].Get();
          context_->CSSetUnorderedAccessViews(0u, 1u, &ruav0, &init0);
          ID3D11SamplerState* rs0 = wrv_linear_samp_.Get();
          context_->CSSetSamplers(0u, 1u, &rs0);
          context_->Dispatch(kProbeRes / 8u, kProbeRes / 8u, 6u);
          UnbindComputeUavs();
          UnbindAllSrvs();

          context_->CSSetShader(wrv_probe_mips_cs_.Get(), nullptr, 0u);
          for (uint32_t mip = 1u; mip < kProbeMips; ++mip) {
            const uint32_t mw = std::max(1u, kProbeRes >> mip);
            ID3D11ShaderResourceView* src = remote_probe_colour_mip_srvs_[mip - 1u].Get();
            ID3D11UnorderedAccessView* dst = remote_probe_colour_mip_uavs_[mip].Get();
            context_->CSSetShaderResources(0u, 1u, &src);
            context_->CSSetUnorderedAccessViews(0u, 1u, &dst, &init0);
            context_->Dispatch((mw + 7u) / 8u, (mw + 7u) / 8u, 6u);
            UnbindComputeUavs();
            UnbindAllSrvs();
          }
          std::cout << "Dispatched wrv_probe_colour + mips on remote probe slices.\n";
          LogProbeColourStats("remote_probe_colour[after_screen_pass]",
                              remote_probe_colour_.Get(), remote_probe_depth_u32_.Get());
        }

        // Step R4: Save remote_probe_panorama.png and remote_probe_colour.png.
        SaveProbePanoramasEx(out_dir, remote_probe_depth_u32_.Get(), remote_probe_colour_.Get(),
                             "remote_probe_panorama.png", "remote_probe_colour.png");

        // Step R5: Assemble 12-slice multi-probe arrays (slices 0..5 front, 6..11 remote).
        for (uint32_t f = 0u; f < 6u; ++f) {
          context_->CopySubresourceRegion(multi_probe_depth_.Get(), f, 0u, 0u, 0u,
                                          probe_depth_u32_.Get(), f, nullptr);
          context_->CopySubresourceRegion(multi_probe_depth_.Get(), 6u + f, 0u, 0u, 0u,
                                          remote_probe_depth_u32_.Get(), f, nullptr);
          for (uint32_t mip = 0u; mip < kProbeMips; ++mip) {
            const UINT src_sub = D3D11CalcSubresource(mip, f, kProbeMips);
            const UINT dst_front = D3D11CalcSubresource(mip, f, kProbeMips);
            const UINT dst_remote = D3D11CalcSubresource(mip, 6u + f, kProbeMips);
            context_->CopySubresourceRegion(multi_probe_colour_.Get(), dst_front, 0u, 0u, 0u,
                                            probe_colour_.Get(), src_sub, nullptr);
            context_->CopySubresourceRegion(multi_probe_colour_.Get(), dst_remote, 0u, 0u, 0u,
                                            remote_probe_colour_.Get(), src_sub, nullptr);
          }
        }

        // Step R6: Update b9 with extra_centres[0] = (remote_pos, 1.0), multi = (1, 6, 1, 1).
        WrvProbeCb multi_cb = {};
        multi_cb.front_centre[0] = wrv_cam_pos_[0];
        multi_cb.front_centre[1] = wrv_cam_pos_[1];
        multi_cb.front_centre[2] = wrv_cam_pos_[2];
        multi_cb.front_centre[3] = 1.0f;
        multi_cb.back_centre[0] = remote_pos[0];
        multi_cb.back_centre[1] = remote_pos[1];
        multi_cb.back_centre[2] = remote_pos[2];
        multi_cb.back_centre[3] = 1.0f;
        multi_cb.params[0] = kProbeRange;
        multi_cb.params[1] = static_cast<float>(kProbeRes);
        multi_cb.params[2] = 0.0f;
        multi_cb.params[3] = 0.0f;
        multi_cb.trace[0] = 96.0f;
        multi_cb.trace[1] = 0.25f;
        multi_cb.trace[2] = (3.14159265358979323846f * 0.5f) / static_cast<float>(kProbeRes);
        multi_cb.trace[3] = 1.0f;
        multi_cb.extra_centres[0][0] = remote_pos[0];
        multi_cb.extra_centres[0][1] = remote_pos[1];
        multi_cb.extra_centres[0][2] = remote_pos[2];
        multi_cb.extra_centres[0][3] = 1.0f;
        multi_cb.multi[0] = 1u;  // extra_probe_count
        multi_cb.multi[1] = 6u;  // slice_stride
        multi_cb.multi[2] = 1u;  // remote_slot
        multi_cb.multi[3] = 1u;  // flags
        context_->UpdateSubresource(cb_probe_.Get(), 0u, nullptr, &multi_cb, 0u, 0u);

        ID3D11ShaderResourceView* multi_trace_srvs[19] = {};
        std::memcpy(multi_trace_srvs, trace_srvs, sizeof(multi_trace_srvs));
        multi_trace_srvs[17] = multi_probe_depth_srv_.Get();
        multi_trace_srvs[18] = multi_probe_colour_srv_.Get();

        // Step R7: Run wrv_forward_trace + TRACE_DIAG for SSR=1 and SSR=0 (SSR=0 last for output PNGs).
        for (uint32_t ssr_on : {1u, 0u}) {
          if (wrv_lighting_cb_scene_.valid && wrv_lighting_cb_scene_.data_size > 0u) {
            const uint32_t clamped = std::min(wrv_lighting_cb_scene_.data_size, kMaxCbBytes);
            const uint32_t aligned = (clamped + 15u) & ~15u;
            if (ID3D11Buffer* cs_b0 = GetOrCreateCbBuffer(static_cast<uint32_t>(ShaderStage::CS), 0u, aligned)) {
              const uint32_t cap = cb_pool_[static_cast<uint32_t>(ShaderStage::CS)][0u].capacity;
              std::memset(cb_upload_scratch_.data(), 0, cap);
              std::memcpy(cb_upload_scratch_.data(), cb_data_.data() + wrv_lighting_cb_scene_.data_offset,
                          std::min(clamped, cap));
              context_->UpdateSubresource(cs_b0, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
              context_->CSSetConstantBuffers(0u, 1u, &cs_b0);
            }
          }
          ID3D11Buffer* b9_m = cb_probe_.Get();
          ID3D11Buffer* b10_m = cb_refl_.Get();
          ID3D11Buffer* b11_m = cb_clipmap_.Get();
          ID3D11Buffer* b12_m = cb_pass_.Get();
          context_->CSSetConstantBuffers(9u, 1u, &b9_m);
          context_->CSSetConstantBuffers(10u, 1u, &b10_m);
          context_->CSSetConstantBuffers(11u, 1u, &b11_m);
          context_->CSSetConstantBuffers(12u, 1u, &b12_m);
          context_->CSSetSamplers(0u, 3u, samps);

          WrvPassCb mpass_cb = {};
          mpass_cb.pass_flags[0] = 0u;
          mpass_cb.pass_flags[1] = 0u;  // glass
          mpass_cb.pass_flags[2] = ssr_on;
          mpass_cb.pass_flags[3] = 0u;  // full-res
          mpass_cb.ao_params[0] = 1.0f;
          mpass_cb.ao_params[1] = 0.0f;
          context_->UpdateSubresource(cb_pass_.Get(), 0u, nullptr, &mpass_cb, 0u, 0u);

          context_->CSSetShader(wrv_glass_trace_cs_.Get(), nullptr, 0u);
          context_->CSSetShaderResources(0u, 19u, multi_trace_srvs);
          ID3D11UnorderedAccessView* raw_uav_arr[1] = {frr_raw_uav.Get()};
          context_->CSSetUnorderedAccessViews(0u, 1u, raw_uav_arr, &init0);
          context_->Dispatch((ww + 7u) / 8u, (wh + 7u) / 8u, 1u);
          UnbindComputeUavs();
          UnbindAllSrvs();
          context_->Flush();
          LogFrrStats(std::format("remote_glass_frr_raw[ssr={}]", ssr_on).c_str(), frr_raw_tex.Get(), ww, wh);

          if (trace_diag_cs) {
            context_->CSSetShader(trace_diag_cs.Get(), nullptr, 0u);
            context_->CSSetShaderResources(0u, 19u, multi_trace_srvs);
            ID3D11UnorderedAccessView* diag_uavs[3] = {diag_u_uav.Get(), diag_f0_uav.Get(), diag_f1_uav.Get()};
            const UINT diag_init[3] = {0u, 0u, 0u};
            context_->CSSetUnorderedAccessViews(0u, 3u, diag_uavs, diag_init);
            context_->Dispatch((ww + 7u) / 8u, (wh + 7u) / 8u, 1u);
            UnbindComputeUavs();
            UnbindAllSrvs();
            context_->Flush();

            context_->CopyResource(diag_u_stage.Get(), diag_u_tex.Get());
            context_->CopyResource(diag_f0_stage.Get(), diag_f0_tex.Get());
            context_->CopyResource(diag_f1_stage.Get(), diag_f1_tex.Get());
            D3D11_MAPPED_SUBRESOURCE mu = {}, mf0 = {}, mf1 = {};
            if (SUCCEEDED(context_->Map(diag_u_stage.Get(), 0u, D3D11_MAP_READ, 0u, &mu)) &&
                SUCCEEDED(context_->Map(diag_f0_stage.Get(), 0u, D3D11_MAP_READ, 0u, &mf0)) &&
                SUCCEEDED(context_->Map(diag_f1_stage.Get(), 0u, D3D11_MAP_READ, 0u, &mf1))) {
              struct Stat {
                double sum = 0.0;
                float mn = std::numeric_limits<float>::infinity();
                float mx = -std::numeric_limits<float>::infinity();
                uint64_t n = 0u;
                void Add(float v) {
                  if (!std::isfinite(v)) return;
                  sum += v;
                  if (v < mn) mn = v;
                  if (v > mx) mx = v;
                  ++n;
                }
              };
              uint64_t valid_px = 0u;
              uint64_t ssr_attempted = 0u;
              uint64_t ssr_reject_hist[10] = {};
              uint64_t ssr_w_ge99 = 0u, ssr_w_mid = 0u, ssr_w_zero = 0u;
              uint64_t probe_ran = 0u;
              uint64_t probe_res_hist[4] = {};
              uint64_t probe_hole_cnt = 0u;
              uint64_t hit_probe0 = 0u, hit_probe1 = 0u, hit_probe_other = 0u;
              uint64_t exact_fill1 = 0u, exact_fill2 = 0u, exact_fill_other = 0u;
              uint64_t exact_cw_gt0 = 0u, exact_rad_gt0 = 0u, exact_rad_eq0 = 0u;
              Stat st_pos_y, st_hit_y, st_dist, st_rdir_y, st_ndotv, st_lod;
              Stat st_p1_hit_y, st_p1_dist;

              for (uint32_t y = 0u; y < wh; ++y) {
                const uint32_t* ru = reinterpret_cast<const uint32_t*>(
                    static_cast<const uint8_t*>(mu.pData) + static_cast<size_t>(y) * mu.RowPitch);
                const float* rf0 = reinterpret_cast<const float*>(
                    static_cast<const uint8_t*>(mf0.pData) + static_cast<size_t>(y) * mf0.RowPitch);
                const float* rf1 = reinterpret_cast<const float*>(
                    static_cast<const uint8_t*>(mf1.pData) + static_cast<size_t>(y) * mf1.RowPitch);
                for (uint32_t x = 0u; x < ww; ++x) {
                  const uint32_t flags = ru[x * 4u + 0u];
                  if ((flags & 1u) == 0u) continue;
                  ++valid_px;
                  const uint32_t rej = ru[x * 4u + 1u];
                  const uint32_t pres = ru[x * 4u + 2u];
                  const uint32_t fsrc = ru[x * 4u + 3u];
                  const uint32_t hit_pid = (flags >> 8u) & 0xFFu;
                  const float sw = rf0[x * 4u + 0u];
                  const float pos_y = rf0[x * 4u + 1u];
                  const float hit_y = rf0[x * 4u + 2u];
                  const float dist = rf0[x * 4u + 3u];
                  const float rdir_y = rf1[x * 4u + 0u];
                  const float ndotv = rf1[x * 4u + 1u];
                  const float plod = rf1[x * 4u + 2u];

                  if ((flags & 2u) != 0u) {
                    ++ssr_attempted;
                    if (rej < 10u) ++ssr_reject_hist[rej];
                  }
                  if (sw >= 0.99f) ++ssr_w_ge99;
                  else if (sw > 0.0f) ++ssr_w_mid;
                  else ++ssr_w_zero;

                  if ((flags & 8u) != 0u) {
                    ++probe_ran;
                    if (pres < 4u) ++probe_res_hist[pres];
                    if ((flags & 64u) != 0u) ++probe_hole_cnt;
                    if (pres == 3u) {
                      if (hit_pid == 0u) ++hit_probe0;
                      else if (hit_pid == 1u) {
                        ++hit_probe1;
                        st_p1_hit_y.Add(hit_y);
                        st_p1_dist.Add(dist);
                      } else {
                        ++hit_probe_other;
                      }
                      if (fsrc == 1u) ++exact_fill1;
                      else if (fsrc == 2u) ++exact_fill2;
                      else ++exact_fill_other;
                      if ((flags & 16u) != 0u) ++exact_cw_gt0;
                      if ((flags & 32u) != 0u) ++exact_rad_gt0;
                      else ++exact_rad_eq0;
                    }
                    st_pos_y.Add(pos_y);
                    st_hit_y.Add(hit_y);
                    st_dist.Add(dist);
                    st_rdir_y.Add(rdir_y);
                    st_ndotv.Add(ndotv);
                    st_lod.Add(plod);
                  }
                }
              }
              context_->Unmap(diag_u_stage.Get(), 0u);
              context_->Unmap(diag_f0_stage.Get(), 0u);
              context_->Unmap(diag_f1_stage.Get(), 0u);

              const auto pct = [&](uint64_t v, uint64_t denom) {
                return denom > 0u ? (100.0 * static_cast<double>(v) / static_cast<double>(denom)) : 0.0;
              };
              std::cout << std::format("\n=== TRACE_DIAG [MULTI-PROBE ssr={}] valid_floor_pixels={} ===\n",
                                       ssr_on, valid_px);
              std::cout << std::format("  SSR attempted: {} ({:.2f}%)  weight>=0.99={}  mid={}  zero={}\n",
                                       ssr_attempted, pct(ssr_attempted, valid_px),
                                       ssr_w_ge99, ssr_w_mid, ssr_w_zero);
              std::cout << std::format("  Probe ran: {} ({:.2f}%)  probe_hole={}\n",
                                       probe_ran, pct(probe_ran, valid_px), probe_hole_cnt);
              static const char* kProbeNames[4] = {"0=unavailable", "1=miss", "2=thick_hit", "3=exact_hit"};
              for (uint32_t i = 0u; i < 4u; ++i) {
                std::cout << std::format("    probe_result {}: {} ({:.2f}%)\n",
                                         kProbeNames[i], probe_res_hist[i], pct(probe_res_hist[i], probe_ran));
              }
              const uint64_t exact_cnt = probe_res_hist[3];
              std::cout << std::format("  Exact hit probe source (exact_hit={}):\n", exact_cnt);
              std::cout << std::format("    probe 0 (front/cam): {} ({:.2f}%)\n",
                                       hit_probe0, pct(hit_probe0, exact_cnt));
              std::cout << std::format("    probe 1 (remote):    {} ({:.2f}%)\n",
                                       hit_probe1, pct(hit_probe1, exact_cnt));
              if (hit_probe_other > 0u) {
                std::cout << std::format("    probe other:         {} ({:.2f}%)\n",
                                         hit_probe_other, pct(hit_probe_other, exact_cnt));
              }
              std::cout << std::format("    fill_source==1 (colour cube): {} ({:.2f}%)\n",
                                       exact_fill1, pct(exact_fill1, exact_cnt));
              std::cout << std::format("    fill_source==2 (miss fallback): {} ({:.2f}%)\n",
                                       exact_fill2, pct(exact_fill2, exact_cnt));
              std::cout << std::format("    probe_colour_weight>0: {} ({:.2f}%)  radiance>0: {} ({:.2f}%)  ==0: {}\n",
                                       exact_cw_gt0, pct(exact_cw_gt0, exact_cnt),
                                       exact_rad_gt0, pct(exact_rad_gt0, exact_cnt), exact_rad_eq0);
              auto print_stat = [](const char* name, const Stat& s) {
                if (s.n == 0u) {
                  std::cout << std::format("    {}: n=0\n", name);
                  return;
                }
                std::cout << std::format("    {}: mean={:.5f} min={:.5f} max={:.5f} (n={})\n",
                                         name, s.sum / static_cast<double>(s.n), s.mn, s.mx, s.n);
              };
              print_stat("position.y", st_pos_y);
              print_stat("probe_hit.y", st_hit_y);
              print_stat("probe_distance", st_dist);
              print_stat("probe1.probe_hit.y", st_p1_hit_y);
              print_stat("probe1.probe_distance", st_p1_dist);
              print_stat("reflection_dir.y", st_rdir_y);
              print_stat("dot(normal,-view_dir)", st_ndotv);
              print_stat("probe_lod", st_lod);
            } else {
              context_->Unmap(diag_u_stage.Get(), 0u);
              context_->Unmap(diag_f0_stage.Get(), 0u);
              context_->Unmap(diag_f1_stage.Get(), 0u);
            }
          }
        }

        // Step R8: Save remote_glass_frr.png (ssr=0) and filter into frr_filt_tex so Step 4 composites remote result.
        const fs::path rem_frr_path = out_dir / "remote_glass_frr.png";
        if (SaveTexture2DPng(device_.Get(), context_.Get(), frr_raw_tex.Get(), 0u, rem_frr_path)) {
          std::cout << "Saved " << rem_frr_path.string() << "\n";
        }
        ID3D11Buffer* rfilt_b10 = cb_refl_.Get();
        ID3D11Buffer* rfilt_b12 = cb_pass_.Get();
        context_->CSSetConstantBuffers(10u, 1u, &rfilt_b10);
        context_->CSSetConstantBuffers(12u, 1u, &rfilt_b12);
        ID3D11SamplerState* rfilt_s0 = wrv_linear_samp_.Get();
        context_->CSSetSamplers(0u, 1u, &rfilt_s0);
        context_->CSSetShader(wrv_glass_filter_cs_.Get(), nullptr, 0u);
        ID3D11ShaderResourceView* rfilt_srvs[4] = {frr_raw_srv.Get(), lod_srv.Get(),
                                                  wrv_lighting_depth_srv_, wrv_lighting_mrt0_srv_};
        context_->CSSetShaderResources(0u, 4u, rfilt_srvs);
        ID3D11UnorderedAccessView* rfilt_uav_arr[1] = {frr_filt_uav.Get()};
        context_->CSSetUnorderedAccessViews(0u, 1u, rfilt_uav_arr, &init0);
        context_->Dispatch((ww + 7u) / 8u, (wh + 7u) / 8u, 1u);
        UnbindComputeUavs();
        UnbindAllSrvs();
        context_->Flush();
        LogFrrStats("remote_glass_frr_filt", frr_filt_tex.Get(), ww, wh);
      }
    }

    // Snapshot pre-glass res=225 scene buffer before Step 4 composites remote delta (used by planar pass).
    std::vector<float> pre_glass_scene_buf;
    DXGI_FORMAT pre_glass_scene_fmt = DXGI_FORMAT_UNKNOWN;
    if (wrv_planar_ref_enabled_) {
      if (auto sit = resources_.find(static_cast<uint32_t>(wrv_glass_rtv0_res_id_));
          sit != resources_.end() && sit->second.tex2d) {
        D3D11_TEXTURE2D_DESC sdesc = {};
        sit->second.tex2d->GetDesc(&sdesc);
        pre_glass_scene_fmt = sdesc.Format;
        if (sdesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
          D3D11_TEXTURE2D_DESC st_d = sdesc;
          st_d.MipLevels = 1u;
          st_d.ArraySize = 1u;
          st_d.SampleDesc.Count = 1u;
          st_d.SampleDesc.Quality = 0u;
          st_d.Usage = D3D11_USAGE_STAGING;
          st_d.BindFlags = 0u;
          st_d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
          st_d.MiscFlags = 0u;
          ComPtr<ID3D11Texture2D> st_tex;
          if (SUCCEEDED(device_->CreateTexture2D(&st_d, nullptr, &st_tex))) {
            context_->CopySubresourceRegion(st_tex.Get(), 0u, 0u, 0u, 0u, sit->second.tex2d.Get(), 0u, nullptr);
            D3D11_MAPPED_SUBRESOURCE sm = {};
            if (SUCCEEDED(context_->Map(st_tex.Get(), 0u, D3D11_MAP_READ, 0u, &sm))) {
              pre_glass_scene_buf.resize(static_cast<size_t>(ww) * wh * 4u, 0.0f);
              const uint32_t copy_w = std::min(ww, sdesc.Width);
              const uint32_t copy_h = std::min(wh, sdesc.Height);
              for (uint32_t y = 0u; y < copy_h; ++y) {
                const uint16_t* srow = reinterpret_cast<const uint16_t*>(
                    static_cast<const uint8_t*>(sm.pData) + static_cast<size_t>(y) * sm.RowPitch);
                float* drow = pre_glass_scene_buf.data() + static_cast<size_t>(y) * ww * 4u;
                for (uint32_t x = 0u; x < copy_w * 4u; ++x) {
                  drow[x] = HalfToFloat(srow[x]);
                }
              }
              context_->Unmap(st_tex.Get(), 0u);
            }
          }
        }
      }
    }

    if (wrv_planar_ref_enabled_ && wrv_has_lighting_) {
      std::cout << std::format("\n=== PLANAR REFLECTION GROUND TRUTH (Y = {:.3f}) ===\n", wrv_planar_ref_y_);
      std::cout << std::format("WRV probe capture GS breakdown: uv_gs_draws={} non_uv_gs_draws={}\n",
                               wrv_uv_gs_draws_, wrv_non_uv_gs_draws_);

      // Helper to multiply 4x4 row-major matrices representing cb_scene math matrices (cb[r*4+c]).
      auto mul4 = [](const float a[16], const float b[16], float out[16]) {
        for (int r = 0; r < 4; ++r) {
          for (int c = 0; c < 4; ++c) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += a[r * 4 + k] * b[k * 4 + c];
            out[r * 4 + c] = sum;
          }
        }
      };

      // Build mirrored cb_scene bytes from wrv_lighting_cb_scene_.
      std::vector<uint8_t> mirror_cb_bytes;
      if (wrv_lighting_cb_scene_.valid && wrv_lighting_cb_scene_.data_size >= 384u &&
          wrv_lighting_cb_scene_.data_offset + wrv_lighting_cb_scene_.data_size <= cb_data_.size()) {
        mirror_cb_bytes.assign(
            cb_data_.data() + wrv_lighting_cb_scene_.data_offset,
            cb_data_.data() + wrv_lighting_cb_scene_.data_offset + wrv_lighting_cb_scene_.data_size);
        float* f = reinterpret_cast<float*>(mirror_cb_bytes.data());
        // Reflection matrix across Y = plane_y (column-vector convention matching cb[3,7,11] == cam_pos):
        // p' = R * p => (x, 2*plane_y - y, z, 1).
        const float R[16] = {
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, -1.0f, 0.0f, 2.0f * wrv_planar_ref_y_,
            0.0f, 0.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f};
        float view_m[16], view_inv_m[16], vp_m[16], vp_inv_m[16];
        mul4(&f[0], R, view_m);          // view_mirror = view * R
        mul4(R, &f[16], view_inv_m);     // viewInv_mirror = R * viewInv

        float proj_m[16], proj_inv_m[16];
        std::memcpy(proj_m, &f[32], sizeof(proj_m));
        std::memcpy(proj_inv_m, &f[48], sizeof(proj_inv_m));
        mul4(&f[64], R, vp_m);           // viewProj_mirror = viewProj * R
        mul4(R, &f[80], vp_inv_m);       // viewProjInv_mirror = R * viewProjInv

        auto inv4 = [](const float m[16], float out[16]) -> bool {
          double aug[4][8] = {};
          for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) aug[r][c] = static_cast<double>(m[r * 4 + c]);
            aug[r][4 + r] = 1.0;
          }
          for (int col = 0; col < 4; ++col) {
            int piv = col;
            double best = std::abs(aug[col][col]);
            for (int r = col + 1; r < 4; ++r) {
              const double v = std::abs(aug[r][col]);
              if (v > best) {
                best = v;
                piv = r;
              }
            }
            if (best < 1e-12) return false;
            if (piv != col) {
              for (int k = 0; k < 8; ++k) std::swap(aug[col][k], aug[piv][k]);
            }
            const double diag = aug[col][col];
            for (int k = 0; k < 8; ++k) aug[col][k] /= diag;
            for (int r = 0; r < 4; ++r) {
              if (r == col) continue;
              const double factor = aug[r][col];
              for (int k = 0; k < 8; ++k) aug[r][k] -= factor * aug[col][k];
            }
          }
          for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) out[r * 4 + c] = static_cast<float>(aug[r][4 + c]);
          }
          return true;
        };

        auto mul4_vec = [](const float m[16], const float v[4], float out[4]) {
          for (int r = 0; r < 4; ++r) {
            out[r] = m[r * 4 + 0] * v[0] + m[r * 4 + 1] * v[1] +
                     m[r * 4 + 2] * v[2] + m[r * 4 + 3] * v[3];
          }
        };

        if (wrv_depth_inverted_) {
          // Oblique near-plane clip for world y >= wrv_planar_ref_y_ + 0.05f.
          const float clip_y = wrv_planar_ref_y_ + 0.05f;
          const float P_world[4] = {0.0f, 1.0f, 0.0f, -clip_y};
          float P_view[4] = {};
          for (int c = 0; c < 4; ++c) {
            float sum = 0.0f;
            for (int r = 0; r < 4; ++r) sum += P_world[r] * view_inv_m[r * 4 + c];
            P_view[c] = sum;
          }
          const float Q_clip[4] = {
              P_view[0] >= 0.0f ? 1.0f : -1.0f,
              P_view[1] >= 0.0f ? 1.0f : -1.0f,
              1e-4f,
              1.0f};
          float Q_view[4] = {};
          mul4_vec(&f[48], Q_clip, Q_view);
          if (Q_view[3] < 0.0f) {
            for (int i = 0; i < 4; ++i) Q_view[i] = -Q_view[i];
          }
          const float M3[4] = {proj_m[12], proj_m[13], proj_m[14], proj_m[15]};
          const float w_q = M3[0] * Q_view[0] + M3[1] * Q_view[1] + M3[2] * Q_view[2] + M3[3] * Q_view[3];
          const float p_q = P_view[0] * Q_view[0] + P_view[1] * Q_view[1] + P_view[2] * Q_view[2] + P_view[3] * Q_view[3];
          if (w_q > 1e-6f && p_q > 1e-6f) {
            const float scale = w_q / p_q;
            float proj_oblique[16], proj_inv_oblique[16];
            std::memcpy(proj_oblique, proj_m, sizeof(proj_oblique));
            for (int c = 0; c < 4; ++c) {
              proj_oblique[8 + c] = M3[c] - scale * P_view[c];
            }
            if (inv4(proj_oblique, proj_inv_oblique)) {
              float vp_oblique[16], vp_inv_oblique[16];
              mul4(proj_oblique, view_m, vp_oblique);
              mul4(view_inv_m, proj_inv_oblique, vp_inv_oblique);
              std::memcpy(proj_m, proj_oblique, sizeof(proj_m));
              std::memcpy(proj_inv_m, proj_inv_oblique, sizeof(proj_inv_m));
              std::memcpy(vp_m, vp_oblique, sizeof(vp_m));
              std::memcpy(vp_inv_m, vp_inv_oblique, sizeof(vp_inv_m));

              const float p_above[4] = {128.0f, -52.0f, -490.0f, 1.0f};
              const float p_below[4] = {128.0f, -58.0f, -490.0f, 1.0f};
              float c_above[4] = {}, c_below[4] = {};
              mul4_vec(vp_m, p_above, c_above);
              mul4_vec(vp_m, p_below, c_below);
              const float z_above = c_above[2] / std::max(std::abs(c_above[3]), 1e-9f);
              const float z_below = c_below[2] / std::max(std::abs(c_below[3]), 1e-9f);
              std::cout << std::format(
                  "Planar oblique clip: clip_y={:.3f} w_q={:.6f} p_q={:.6f} scale={:.6f} "
                  "P_view=({:.4f},{:.4f},{:.4f},{:.4f}) test_above_z/w={:.6f} test_below_z/w={:.6f}\n",
                  clip_y, w_q, p_q, scale,
                  P_view[0], P_view[1], P_view[2], P_view[3],
                  z_above, z_below);
            } else {
              std::cerr << "Planar oblique clip: failed to invert proj_oblique.\n";
            }
          } else {
            std::cerr << std::format(
                "Planar oblique clip skipped: w_q={:.6f} p_q={:.6f}\n", w_q, p_q);
          }
        }

        std::memcpy(&f[0], view_m, sizeof(view_m));
        std::memcpy(&f[16], view_inv_m, sizeof(view_inv_m));
        std::memcpy(&f[32], proj_m, sizeof(proj_m));
        std::memcpy(&f[48], proj_inv_m, sizeof(proj_inv_m));
        std::memcpy(&f[64], vp_m, sizeof(vp_m));
        std::memcpy(&f[80], vp_inv_m, sizeof(vp_inv_m));

        float check_id[16] = {};
        mul4(vp_m, vp_inv_m, check_id);
        float max_err = 0.0f;
        for (int r = 0; r < 4; ++r) {
          for (int c = 0; c < 4; ++c) {
            const float expected = (r == c) ? 1.0f : 0.0f;
            max_err = std::max(max_err, std::abs(check_id[r * 4 + c] - expected));
          }
        }
        std::cout << std::format(
            "Planar mirror camera: orig=({:.3f}, {:.3f}, {:.3f}) mirrored=({:.3f}, {:.3f}, {:.3f}) vp*vpInv_max_err={:.6f}\n",
            wrv_cam_pos_[0], wrv_cam_pos_[1], wrv_cam_pos_[2],
            view_inv_m[3], view_inv_m[7], view_inv_m[11], max_err);
      }

      if (!mirror_cb_bytes.empty()) {
        // Clone every unique RTV/DSV resource used by the main G-buffer draws.
        struct PlanarClone {
          ComPtr<ID3D11Texture2D> tex;
          ComPtr<ID3D11RenderTargetView> rtv;
          ComPtr<ID3D11DepthStencilView> dsv;
          ComPtr<ID3D11ShaderResourceView> srv;
          DXGI_FORMAT tex_fmt = DXGI_FORMAT_UNKNOWN;
        };
        std::unordered_map<int32_t, PlanarClone> res_clones;

        auto ensure_clone = [&](int32_t orig_res_id, bool need_rtv, bool need_dsv,
                                DXGI_FORMAT rtv_fmt, DXGI_FORMAT dsv_fmt, DXGI_FORMAT srv_fmt) -> PlanarClone* {
          if (orig_res_id == kInvalidId) return nullptr;
          auto existing = res_clones.find(orig_res_id);
          if (existing != res_clones.end()) return &existing->second;
          auto rit = resources_.find(static_cast<uint32_t>(orig_res_id));
          if (rit == resources_.end() || !rit->second.tex2d) return nullptr;
          D3D11_TEXTURE2D_DESC td = {};
          rit->second.tex2d->GetDesc(&td);
          td.Usage = D3D11_USAGE_DEFAULT;
          td.BindFlags = D3D11_BIND_SHADER_RESOURCE |
                         (need_rtv ? D3D11_BIND_RENDER_TARGET : 0u) |
                         (need_dsv ? D3D11_BIND_DEPTH_STENCIL : 0u);
          td.CPUAccessFlags = 0u;
          td.MiscFlags = 0u;
          if (need_dsv) {
            if (td.Format == DXGI_FORMAT_D24_UNORM_S8_UINT) td.Format = DXGI_FORMAT_R24G8_TYPELESS;
            else if (td.Format == DXGI_FORMAT_D32_FLOAT) td.Format = DXGI_FORMAT_R32_TYPELESS;
            else if (td.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT) td.Format = DXGI_FORMAT_R32G8X24_TYPELESS;
          }
          PlanarClone cl;
          cl.tex_fmt = td.Format;
          if (FAILED(device_->CreateTexture2D(&td, nullptr, &cl.tex))) {
            std::cerr << std::format("Planar: failed to clone res={} fmt={}\n",
                                     orig_res_id, static_cast<uint32_t>(td.Format));
            return nullptr;
          }
          if (need_rtv) {
            D3D11_RENDER_TARGET_VIEW_DESC rd = {};
            rd.Format = (rtv_fmt != DXGI_FORMAT_UNKNOWN) ? rtv_fmt : td.Format;
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            device_->CreateRenderTargetView(cl.tex.Get(), &rd, &cl.rtv);
          }
          if (need_dsv) {
            D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
            dd.Format = (dsv_fmt != DXGI_FORMAT_UNKNOWN) ? dsv_fmt : td.Format;
            if (dd.Format == DXGI_FORMAT_R24G8_TYPELESS) dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
            else if (dd.Format == DXGI_FORMAT_R32_TYPELESS) dd.Format = DXGI_FORMAT_D32_FLOAT;
            else if (dd.Format == DXGI_FORMAT_R32G8X24_TYPELESS) dd.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
            dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            device_->CreateDepthStencilView(cl.tex.Get(), &dd, &cl.dsv);
          }
          D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
          sd.Format = srv_fmt;
          if (sd.Format == DXGI_FORMAT_UNKNOWN) {
            if (td.Format == DXGI_FORMAT_R24G8_TYPELESS) sd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            else if (td.Format == DXGI_FORMAT_R32_TYPELESS) sd.Format = DXGI_FORMAT_R32_FLOAT;
            else if (td.Format == DXGI_FORMAT_R32G8X24_TYPELESS) sd.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            else sd.Format = td.Format;
          }
          sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
          sd.Texture2D.MostDetailedMip = 0u;
          sd.Texture2D.MipLevels = td.MipLevels;
          if (FAILED(device_->CreateShaderResourceView(cl.tex.Get(), &sd, &cl.srv))) {
            std::cerr << std::format("Planar: failed to create SRV for clone res={} fmt={}\n",
                                     orig_res_id, static_cast<uint32_t>(sd.Format));
          }
          auto [it, _] = res_clones.emplace(orig_res_id, std::move(cl));
          return &it->second;
        };

        // Pre-allocate clones from all recorded G-buffer draws.
        int32_t main_dsv_res = kInvalidId;
        for (const CmdDraw& gcmd : wrv_probe_draw_cmds_) {
          for (uint32_t i = 0u; i < std::min(gcmd.rtv_count, kMaxRtvs); ++i) {
            if (gcmd.rtvs[i] == kInvalidId) continue;
            auto vit = views_.find(static_cast<uint32_t>(gcmd.rtvs[i]));
            if (vit != views_.end()) {
              ensure_clone(vit->second.record.resource_id, true, false,
                           vit->second.record.desc.rtv.Format, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN);
            }
          }
          if (gcmd.dsv_id != kInvalidId) {
            auto vit = views_.find(static_cast<uint32_t>(gcmd.dsv_id));
            if (vit != views_.end()) {
              main_dsv_res = vit->second.record.resource_id;
              ensure_clone(main_dsv_res, false, true,
                           DXGI_FORMAT_UNKNOWN, vit->second.record.desc.dsv.Format, DXGI_FORMAT_UNKNOWN);
            }
          }
        }

        // Clear all cloned MRTs and DSVs.
        const float clear_zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const float clear_depth = wrv_depth_inverted_ ? 0.0f : 1.0f;
        for (auto& [res_id, cl] : res_clones) {
          if (cl.rtv) context_->ClearRenderTargetView(cl.rtv.Get(), clear_zero);
          if (cl.dsv) {
            context_->ClearDepthStencilView(cl.dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                                            clear_depth, 0u);
          }
        }

        auto bind_mirror_cb_stage = [&](ShaderStage stage, uint32_t slot) {
          const uint32_t clamped = std::min(static_cast<uint32_t>(mirror_cb_bytes.size()), kMaxCbBytes);
          const uint32_t aligned = (clamped + 15u) & ~15u;
          if (ID3D11Buffer* buf = GetOrCreateCbBuffer(static_cast<uint32_t>(stage), slot, aligned)) {
            const uint32_t cap = cb_pool_[static_cast<uint32_t>(stage)][slot].capacity;
            std::memset(cb_upload_scratch_.data(), 0, cap);
            std::memcpy(cb_upload_scratch_.data(), mirror_cb_bytes.data(), std::min(clamped, cap));
            context_->UpdateSubresource(buf, 0u, nullptr, cb_upload_scratch_.data(), 0u, 0u);
            if (stage == ShaderStage::VS) context_->VSSetConstantBuffers(slot, 1u, &buf);
            else if (stage == ShaderStage::PS) context_->PSSetConstantBuffers(slot, 1u, &buf);
          }
        };

        auto bind_ia_and_draw = [&](const CmdDraw& dcmd) {
          context_->IASetPrimitiveTopology(static_cast<D3D11_PRIMITIVE_TOPOLOGY>(dcmd.topology));
          context_->IASetInputLayout(GetOrCreateInputLayout(dcmd.input_layout_id, dcmd.vs_id));
          if (dcmd.ib_dyn_size > 0u) {
            ID3D11Buffer* ib = UploadDynamicSlice(&dyn_ib_, D3D11_BIND_INDEX_BUFFER,
                                                  dcmd.ib_dyn_offset, dcmd.ib_dyn_size);
            context_->IASetIndexBuffer(ib, static_cast<DXGI_FORMAT>(dcmd.ib_format), 0u);
          } else if (dcmd.ib_resource_id != kInvalidId) {
            context_->IASetIndexBuffer(GetBuffer(dcmd.ib_resource_id),
                                       static_cast<DXGI_FORMAT>(dcmd.ib_format), dcmd.ib_offset);
          } else {
            context_->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0u);
          }
          const uint32_t vb_count = std::min(dcmd.vb_count, kMaxVbs);
          std::array<ID3D11Buffer*, kMaxVbs> vbs = {};
          std::array<UINT, kMaxVbs> strides = {};
          std::array<UINT, kMaxVbs> offsets = {};
          for (uint32_t i = 0u; i < vb_count; ++i) {
            const VbBinding& vb = dcmd.vbs[i];
            strides[i] = vb.stride;
            if (vb.dyn_size > 0u) {
              vbs[i] = UploadDynamicSlice(&dyn_vbs_[i], D3D11_BIND_VERTEX_BUFFER, vb.dyn_offset, vb.dyn_size);
              offsets[i] = 0u;
            } else {
              vbs[i] = GetBuffer(vb.resource_id);
              offsets[i] = vb.offset;
            }
          }
          context_->IASetVertexBuffers(0u, kMaxVbs, vbs.data(), strides.data(), offsets.data());
          switch (static_cast<DrawKind>(dcmd.draw_kind)) {
            case DrawKind::Draw:
              context_->Draw(dcmd.count, dcmd.first);
              break;
            case DrawKind::DrawIndexed:
              context_->DrawIndexed(dcmd.count, dcmd.first, dcmd.vertex_offset);
              break;
            case DrawKind::DrawInstanced:
              context_->DrawInstanced(dcmd.count, dcmd.instance_count, dcmd.first, dcmd.first_instance);
              break;
            case DrawKind::DrawIndexedInstanced:
              context_->DrawIndexedInstanced(dcmd.count, dcmd.instance_count, dcmd.first,
                                             dcmd.vertex_offset, dcmd.first_instance);
              break;
          }
        };

        // Pass P1: Replay opaque G-buffer draws into cloned MRTs with mirrored cb_scene and CULL_FRONT.
        uint32_t planar_gbuf_draws = 0u;
        uint32_t planar_vs_cb_patched = 0u;
        uint32_t planar_ps_cb_patched = 0u;
        for (const CmdDraw& gcmd : wrv_probe_draw_cmds_) {
          UnbindAllSrvs();
          UnbindComputeUavs();
          UnbindRenderTargets();

          const uint32_t rtv_count = std::min(gcmd.rtv_count, kMaxRtvs);
          std::array<ID3D11RenderTargetView*, kMaxRtvs> rtvs = {};
          for (uint32_t i = 0u; i < rtv_count; ++i) {
            if (gcmd.rtvs[i] == kInvalidId) continue;
            auto vit = views_.find(static_cast<uint32_t>(gcmd.rtvs[i]));
            if (vit != views_.end()) {
              auto cit = res_clones.find(vit->second.record.resource_id);
              if (cit != res_clones.end()) rtvs[i] = cit->second.rtv.Get();
            }
          }
          ID3D11DepthStencilView* dsv = nullptr;
          if (gcmd.dsv_id != kInvalidId) {
            auto vit = views_.find(static_cast<uint32_t>(gcmd.dsv_id));
            if (vit != views_.end()) {
              auto cit = res_clones.find(vit->second.record.resource_id);
              if (cit != res_clones.end()) dsv = cit->second.dsv.Get();
            }
          }
          context_->OMSetRenderTargets(rtv_count, rtvs.data(), dsv);
          auto vs_it = shaders_.find(static_cast<uint32_t>(gcmd.vs_id));
          auto ps_it = shaders_.find(static_cast<uint32_t>(gcmd.ps_id));
          context_->VSSetShader((vs_it != shaders_.end()) ? vs_it->second.vs.Get() : nullptr, nullptr, 0u);
          context_->PSSetShader((ps_it != shaders_.end()) ? ps_it->second.ps.Get() : nullptr, nullptr, 0u);
          context_->GSSetShader(nullptr, nullptr, 0u);

          ID3D11BlendState* blend = nullptr;
          if (gcmd.blend_state_id != kInvalidId) {
            if (auto it = blend_states_.find(static_cast<uint32_t>(gcmd.blend_state_id)); it != blend_states_.end()) {
              blend = it->second.Get();
            }
          }
          context_->OMSetBlendState(blend, gcmd.blend_factor, gcmd.sample_mask);
          ID3D11DepthStencilState* ds = nullptr;
          if (gcmd.ds_state_id != kInvalidId) {
            if (auto it = ds_states_.find(static_cast<uint32_t>(gcmd.ds_state_id)); it != ds_states_.end()) {
              ds = it->second.Get();
            }
          }
          context_->OMSetDepthStencilState(ds, gcmd.stencil_ref);
          context_->RSSetState(wrv_planar_rs_.Get());  // D3D11_CULL_FRONT for mirrored winding!
          const uint32_t vp_count = std::min(gcmd.viewport_count, kMaxViewports);
          context_->RSSetViewports(vp_count, (vp_count > 0u) ? gcmd.viewports : nullptr);
          const uint32_t sc_count = std::min(gcmd.scissor_count, kMaxScissors);
          context_->RSSetScissorRects(sc_count, (sc_count > 0u) ? gcmd.scissors : nullptr);

          BindConstantBuffers(ShaderStage::VS, gcmd.vs_cbs);
          BindConstantBuffers(ShaderStage::PS, gcmd.ps_cbs);
          if (vs_it != shaders_.end() && vs_it->second.scene_cb_slot >= 0) {
            bind_mirror_cb_stage(ShaderStage::VS, static_cast<uint32_t>(vs_it->second.scene_cb_slot));
            ++planar_vs_cb_patched;
          }
          if (ps_it != shaders_.end() && ps_it->second.scene_cb_slot >= 0) {
            bind_mirror_cb_stage(ShaderStage::PS, static_cast<uint32_t>(ps_it->second.scene_cb_slot));
            ++planar_ps_cb_patched;
          }

          std::array<ID3D11ShaderResourceView*, kMaxSrvs> vs_srvs = {};
          std::array<ID3D11ShaderResourceView*, kMaxSrvs> ps_srvs = {};
          std::array<ID3D11SamplerState*, kMaxSamplers> vs_samps = {};
          std::array<ID3D11SamplerState*, kMaxSamplers> ps_samps = {};
          for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
            vs_srvs[i] = GetSrv(gcmd.vs_srvs[i]);
            ps_srvs[i] = GetSrv(gcmd.ps_srvs[i]);
          }
          for (uint32_t i = 0u; i < kMaxSamplers; ++i) {
            vs_samps[i] = GetSampler(gcmd.vs_samplers[i]);
            ps_samps[i] = GetSampler(gcmd.ps_samplers[i]);
          }
          context_->VSSetShaderResources(0u, kMaxSrvs, vs_srvs.data());
          context_->PSSetShaderResources(0u, kMaxSrvs, ps_srvs.data());
          context_->VSSetSamplers(0u, kMaxSamplers, vs_samps.data());
          context_->PSSetSamplers(0u, kMaxSamplers, ps_samps.data());

          bind_ia_and_draw(gcmd);
          ++planar_gbuf_draws;
        }
        std::cout << std::format(
            "Planar G-buffer pass: replayed {} draws across {} cloned resources (patched vs_cb={} ps_cb={}).\n",
            planar_gbuf_draws, res_clones.size(), planar_vs_cb_patched, planar_ps_cb_patched);

        // Pass P2: Create planar colour RT (1505x847 RGBA16F) and replay lighting draw with mirrored G-buffer SRVs.
        D3D11_TEXTURE2D_DESC pcol_d = {};
        pcol_d.Width = ww;
        pcol_d.Height = wh;
        pcol_d.MipLevels = 1u;
        pcol_d.ArraySize = 1u;
        pcol_d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        pcol_d.SampleDesc.Count = 1u;
        pcol_d.Usage = D3D11_USAGE_DEFAULT;
        pcol_d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> planar_col_tex;
        ComPtr<ID3D11RenderTargetView> planar_col_rtv;
        ComPtr<ID3D11ShaderResourceView> planar_col_srv;
        if (SUCCEEDED(device_->CreateTexture2D(&pcol_d, nullptr, &planar_col_tex)) &&
            SUCCEEDED(device_->CreateRenderTargetView(planar_col_tex.Get(), nullptr, &planar_col_rtv)) &&
            SUCCEEDED(device_->CreateShaderResourceView(planar_col_tex.Get(), nullptr, &planar_col_srv))) {
          UnbindAllSrvs();
          UnbindComputeUavs();
          UnbindRenderTargets();
          context_->ClearRenderTargetView(planar_col_rtv.Get(), clear_zero);

          ID3D11RenderTargetView* prtvs[1] = {planar_col_rtv.Get()};
          context_->OMSetRenderTargets(1u, prtvs, nullptr);
          auto lvs_it = shaders_.find(static_cast<uint32_t>(wrv_lighting_cmd_.vs_id));
          auto lps_it = shaders_.find(static_cast<uint32_t>(wrv_lighting_cmd_.ps_id));
          context_->VSSetShader((lvs_it != shaders_.end()) ? lvs_it->second.vs.Get() : nullptr, nullptr, 0u);
          context_->PSSetShader((lps_it != shaders_.end()) ? lps_it->second.ps.Get() : nullptr, nullptr, 0u);
          context_->GSSetShader(nullptr, nullptr, 0u);

          ID3D11BlendState* lblend = nullptr;
          if (wrv_lighting_cmd_.blend_state_id != kInvalidId) {
            if (auto it = blend_states_.find(static_cast<uint32_t>(wrv_lighting_cmd_.blend_state_id));
                it != blend_states_.end()) lblend = it->second.Get();
          }
          context_->OMSetBlendState(lblend, wrv_lighting_cmd_.blend_factor, wrv_lighting_cmd_.sample_mask);
          ID3D11DepthStencilState* lds = nullptr;
          if (wrv_lighting_cmd_.ds_state_id != kInvalidId) {
            if (auto it = ds_states_.find(static_cast<uint32_t>(wrv_lighting_cmd_.ds_state_id));
                it != ds_states_.end()) lds = it->second.Get();
          }
          context_->OMSetDepthStencilState(lds, wrv_lighting_cmd_.stencil_ref);
          context_->RSSetState(wrv_rs_.Get());
          const uint32_t lvp_count = std::min(wrv_lighting_cmd_.viewport_count, kMaxViewports);
          context_->RSSetViewports(lvp_count, (lvp_count > 0u) ? wrv_lighting_cmd_.viewports : nullptr);
          const uint32_t lsc_count = std::min(wrv_lighting_cmd_.scissor_count, kMaxScissors);
          context_->RSSetScissorRects(lsc_count, (lsc_count > 0u) ? wrv_lighting_cmd_.scissors : nullptr);

          BindConstantBuffers(ShaderStage::VS, wrv_lighting_cmd_.vs_cbs);
          BindConstantBuffers(ShaderStage::PS, wrv_lighting_cmd_.ps_cbs);
          if (lps_it != shaders_.end() && lps_it->second.scene_cb_slot >= 0) {
            bind_mirror_cb_stage(ShaderStage::PS, static_cast<uint32_t>(lps_it->second.scene_cb_slot));
          } else {
            bind_mirror_cb_stage(ShaderStage::PS, 0u);
          }
          if (lvs_it != shaders_.end() && lvs_it->second.scene_cb_slot >= 0) {
            bind_mirror_cb_stage(ShaderStage::VS, static_cast<uint32_t>(lvs_it->second.scene_cb_slot));
          }

          std::array<ID3D11ShaderResourceView*, kMaxSrvs> lps_srvs = {};
          std::array<ID3D11SamplerState*, kMaxSamplers> lps_samps = {};
          uint32_t remapped_srvs = 0u;
          for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
            lps_srvs[i] = GetSrv(wrv_lighting_cmd_.ps_srvs[i]);
            if (wrv_lighting_cmd_.ps_srvs[i] != kInvalidId) {
              auto vit = views_.find(static_cast<uint32_t>(wrv_lighting_cmd_.ps_srvs[i]));
              if (vit != views_.end()) {
                auto cit = res_clones.find(vit->second.record.resource_id);
                if (cit != res_clones.end() && cit->second.srv) {
                  lps_srvs[i] = cit->second.srv.Get();
                  ++remapped_srvs;
                }
              }
            }
          }
          for (uint32_t i = 0u; i < kMaxSamplers; ++i) {
            lps_samps[i] = GetSampler(wrv_lighting_cmd_.ps_samplers[i]);
          }
          context_->PSSetShaderResources(0u, kMaxSrvs, lps_srvs.data());
          context_->PSSetSamplers(0u, kMaxSamplers, lps_samps.data());
          bind_ia_and_draw(wrv_lighting_cmd_);
          std::cout << std::format("Planar lighting pass: replayed draw {} (remapped {} G-buffer SRVs).\n",
                                   wrv_lighting_cmd_.draw_index, remapped_srvs);

          // Pass P3: Replay non-glass forward draws with mirror DSV + mirrored cb_scene + CULL_FRONT.
          ID3D11DepthStencilView* mirror_dsv = nullptr;
          if (main_dsv_res != kInvalidId) {
            if (auto cit = res_clones.find(main_dsv_res); cit != res_clones.end()) {
              mirror_dsv = cit->second.dsv.Get();
            }
          }
          uint32_t planar_fwd_draws = 0u;
          for (const CmdDraw& fcmd : wrv_post_lighting_draws_) {
            auto rvit = views_.find(static_cast<uint32_t>(fcmd.rtvs[0]));
            if (rvit == views_.end() || rvit->second.record.resource_id != wrv_glass_rtv0_res_id_) {
              continue;
            }
            UnbindAllSrvs();
            UnbindComputeUavs();
            UnbindRenderTargets();
            context_->OMSetRenderTargets(1u, prtvs, mirror_dsv);
            auto fvs_it = shaders_.find(static_cast<uint32_t>(fcmd.vs_id));
            auto fps_it = shaders_.find(static_cast<uint32_t>(fcmd.ps_id));
            context_->VSSetShader((fvs_it != shaders_.end()) ? fvs_it->second.vs.Get() : nullptr, nullptr, 0u);
            context_->PSSetShader((fps_it != shaders_.end()) ? fps_it->second.ps.Get() : nullptr, nullptr, 0u);
            context_->GSSetShader(nullptr, nullptr, 0u);
            ID3D11BlendState* fblend = nullptr;
            if (fcmd.blend_state_id != kInvalidId) {
              if (auto it = blend_states_.find(static_cast<uint32_t>(fcmd.blend_state_id));
                  it != blend_states_.end()) fblend = it->second.Get();
            }
            context_->OMSetBlendState(fblend, fcmd.blend_factor, fcmd.sample_mask);
            ID3D11DepthStencilState* fds = nullptr;
            if (fcmd.ds_state_id != kInvalidId) {
              if (auto it = ds_states_.find(static_cast<uint32_t>(fcmd.ds_state_id));
                  it != ds_states_.end()) fds = it->second.Get();
            }
            context_->OMSetDepthStencilState(fds, fcmd.stencil_ref);
            context_->RSSetState(wrv_planar_rs_.Get());  // D3D11_CULL_FRONT for mirrored winding!
            const uint32_t fvp_count = std::min(fcmd.viewport_count, kMaxViewports);
            context_->RSSetViewports(fvp_count, (fvp_count > 0u) ? fcmd.viewports : nullptr);
            const uint32_t fsc_count = std::min(fcmd.scissor_count, kMaxScissors);
            context_->RSSetScissorRects(fsc_count, (fsc_count > 0u) ? fcmd.scissors : nullptr);
            BindConstantBuffers(ShaderStage::VS, fcmd.vs_cbs);
            BindConstantBuffers(ShaderStage::PS, fcmd.ps_cbs);
            if (fvs_it != shaders_.end() && fvs_it->second.scene_cb_slot >= 0) {
              bind_mirror_cb_stage(ShaderStage::VS, static_cast<uint32_t>(fvs_it->second.scene_cb_slot));
            }
            if (fps_it != shaders_.end() && fps_it->second.scene_cb_slot >= 0) {
              bind_mirror_cb_stage(ShaderStage::PS, static_cast<uint32_t>(fps_it->second.scene_cb_slot));
            }
            std::array<ID3D11ShaderResourceView*, kMaxSrvs> fvs_srvs = {};
            std::array<ID3D11ShaderResourceView*, kMaxSrvs> fps_srvs = {};
            std::array<ID3D11SamplerState*, kMaxSamplers> fvs_samps = {};
            std::array<ID3D11SamplerState*, kMaxSamplers> fps_samps = {};
            for (uint32_t i = 0u; i < kMaxSrvs; ++i) {
              fvs_srvs[i] = GetSrv(fcmd.vs_srvs[i]);
              fps_srvs[i] = GetSrv(fcmd.ps_srvs[i]);
            }
            for (uint32_t i = 0u; i < kMaxSamplers; ++i) {
              fvs_samps[i] = GetSampler(fcmd.vs_samplers[i]);
              fps_samps[i] = GetSampler(fcmd.ps_samplers[i]);
            }
            context_->VSSetShaderResources(0u, kMaxSrvs, fvs_srvs.data());
            context_->PSSetShaderResources(0u, kMaxSrvs, fps_srvs.data());
            context_->VSSetSamplers(0u, kMaxSamplers, fvs_samps.data());
            context_->PSSetSamplers(0u, kMaxSamplers, fps_samps.data());
            bind_ia_and_draw(fcmd);
            ++planar_fwd_draws;
          }
          UnbindRenderTargets();
          UnbindAllSrvs();
          context_->Flush();
          std::cout << std::format("Planar forward pass: replayed {} non-glass draws.\n", planar_fwd_draws);

          // Save planar_reflection_raw.png.
          const fs::path planar_raw_path = out_dir / "planar_reflection_raw.png";
          if (SaveTexture2DPng(device_.Get(), context_.Get(), planar_col_tex.Get(), 0u, planar_raw_path)) {
            std::cout << "Saved " << planar_raw_path.string() << "\n";
          }

          // Mask planar reflection to glass_lod_export pixels to create planar_glass_frr.
          std::vector<uint32_t> lod_vals(static_cast<size_t>(ww) * wh, 0u);
          {
            D3D11_TEXTURE2D_DESC lst = {};
            lst.Width = ww;
            lst.Height = wh;
            lst.MipLevels = 1u;
            lst.ArraySize = 1u;
            lst.Format = DXGI_FORMAT_R32_UINT;
            lst.SampleDesc.Count = 1u;
            lst.Usage = D3D11_USAGE_STAGING;
            lst.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> lod_st;
            if (SUCCEEDED(device_->CreateTexture2D(&lst, nullptr, &lod_st))) {
              context_->CopyResource(lod_st.Get(), lod_tex.Get());
              D3D11_MAPPED_SUBRESOURCE lm = {};
              if (SUCCEEDED(context_->Map(lod_st.Get(), 0u, D3D11_MAP_READ, 0u, &lm))) {
                for (uint32_t y = 0u; y < wh; ++y) {
                  std::memcpy(&lod_vals[static_cast<size_t>(y) * ww],
                              static_cast<const uint8_t*>(lm.pData) + static_cast<size_t>(y) * lm.RowPitch,
                              ww * 4u);
                }
                context_->Unmap(lod_st.Get(), 0u);
              }
            }
          }
          std::vector<float> pcol_buf;
          ComPtr<ID3D11Texture2D> planar_frr_tex;
          ComPtr<ID3D11ShaderResourceView> planar_frr_srv;
          {
            D3D11_TEXTURE2D_DESC pst = pcol_d;
            pst.Usage = D3D11_USAGE_STAGING;
            pst.BindFlags = 0u;
            pst.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> pcol_st;
            if (SUCCEEDED(device_->CreateTexture2D(&pst, nullptr, &pcol_st))) {
              context_->CopyResource(pcol_st.Get(), planar_col_tex.Get());
              D3D11_MAPPED_SUBRESOURCE pm = {};
              if (SUCCEEDED(context_->Map(pcol_st.Get(), 0u, D3D11_MAP_READ, 0u, &pm))) {
                pcol_buf.resize(static_cast<size_t>(ww) * wh * 4u, 0.0f);
                for (uint32_t y = 0u; y < wh; ++y) {
                  const uint16_t* srow = reinterpret_cast<const uint16_t*>(
                      static_cast<const uint8_t*>(pm.pData) + static_cast<size_t>(y) * pm.RowPitch);
                  float* drow = pcol_buf.data() + static_cast<size_t>(y) * ww * 4u;
                  for (uint32_t x = 0u; x < ww * 4u; ++x) drow[x] = HalfToFloat(srow[x]);
                }
                context_->Unmap(pcol_st.Get(), 0u);
              }
            }
          }
          if (!pcol_buf.empty()) {
            const size_t px_count = static_cast<size_t>(ww) * wh;
            std::vector<uint16_t> pfrr_half(px_count * 4u, 0u);
            uint64_t masked_nz = 0u;
            for (size_t i = 0u; i < px_count; ++i) {
              if (lod_vals[i] != 0u) {
                pfrr_half[i * 4u + 0u] = FloatToHalf(pcol_buf[i * 4u + 0u]);
                pfrr_half[i * 4u + 1u] = FloatToHalf(pcol_buf[i * 4u + 1u]);
                pfrr_half[i * 4u + 2u] = FloatToHalf(pcol_buf[i * 4u + 2u]);
                pfrr_half[i * 4u + 3u] = FloatToHalf(1.0f);
                ++masked_nz;
              }
            }
            D3D11_SUBRESOURCE_DATA init_pfrr = {pfrr_half.data(), ww * 8u, 0u};
            if (SUCCEEDED(device_->CreateTexture2D(&pcol_d, &init_pfrr, &planar_frr_tex)) &&
                SUCCEEDED(device_->CreateShaderResourceView(planar_frr_tex.Get(), nullptr, &planar_frr_srv))) {
              LogFrrStats("planar_glass_frr", planar_frr_tex.Get(), ww, wh);
              const fs::path pfrr_path = out_dir / "planar_glass_frr.png";
              if (SaveTexture2DPng(device_.Get(), context_.Get(), planar_frr_tex.Get(), 0u, pfrr_path)) {
                std::cout << std::format("Saved {} (masked_pixels={})\n", pfrr_path.string(), masked_nz);
              }

              // Replay glass Pass 1 with t49 = planar_frr_srv, t50 = lod_srv.
              ComPtr<ID3D11Texture2D> planar_r1_tex;
              ComPtr<ID3D11RenderTargetView> planar_r1_rtv;
              if (SUCCEEDED(device_->CreateTexture2D(&tmp_desc, nullptr, &planar_r1_tex)) &&
                  SUCCEEDED(device_->CreateRenderTargetView(planar_r1_tex.Get(), nullptr, &planar_r1_rtv))) {
                UnbindRenderTargets();
                UnbindAllSrvs();
                UnbindComputeUavs();
                context_->ClearRenderTargetView(planar_r1_rtv.Get(), zero_f);
                draw_glass_list(planar_r1_rtv.Get(), nullptr, planar_frr_srv.Get(), lod_srv.Get());
                UnbindRenderTargets();
                UnbindAllSrvs();
                context_->Flush();

                // Read replay0 and planar_replay1 for planar_glass_delta.
                auto read_f16 = [&](ID3D11Texture2D* tex, std::vector<float>* out) -> bool {
                  D3D11_TEXTURE2D_DESC sd = {};
                  tex->GetDesc(&sd);
                  sd.Usage = D3D11_USAGE_STAGING;
                  sd.BindFlags = 0u;
                  sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                  ComPtr<ID3D11Texture2D> st;
                  if (FAILED(device_->CreateTexture2D(&sd, nullptr, &st))) return false;
                  context_->CopyResource(st.Get(), tex);
                  D3D11_MAPPED_SUBRESOURCE m = {};
                  if (FAILED(context_->Map(st.Get(), 0u, D3D11_MAP_READ, 0u, &m))) return false;
                  out->resize(px_count * 4u, 0.0f);
                  for (uint32_t y = 0u; y < wh; ++y) {
                    const uint16_t* srow = reinterpret_cast<const uint16_t*>(
                        static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch);
                    float* drow = out->data() + static_cast<size_t>(y) * ww * 4u;
                    for (uint32_t x = 0u; x < ww * 4u; ++x) drow[x] = HalfToFloat(srow[x]);
                  }
                  context_->Unmap(st.Get(), 0u);
                  return true;
                };
                std::vector<float> pr0_buf, pr1_buf;
                if (read_f16(replay_tmp_tex.Get(), &pr0_buf) && read_f16(planar_r1_tex.Get(), &pr1_buf)) {
                  std::vector<uint8_t> pd_bgra(px_count * 4u, 0u);
                  std::vector<float> pd_buf(px_count * 4u, 0.0f);
                  uint64_t pd_nz = 0u;
                  for (size_t i = 0u; i < px_count; ++i) {
                    if (lod_vals[i] != 0u) {
                      const float dr = pr1_buf[i * 4u + 0u] - pr0_buf[i * 4u + 0u];
                      const float dg = pr1_buf[i * 4u + 1u] - pr0_buf[i * 4u + 1u];
                      const float db = pr1_buf[i * 4u + 2u] - pr0_buf[i * 4u + 2u];
                      pd_buf[i * 4u + 0u] = dr;
                      pd_buf[i * 4u + 1u] = dg;
                      pd_buf[i * 4u + 2u] = db;
                      if (dr != 0.0f || dg != 0.0f || db != 0.0f) ++pd_nz;
                      pd_bgra[i * 4u + 0u] = ClampUnorm8(std::abs(db) * 4.0f);
                      pd_bgra[i * 4u + 1u] = ClampUnorm8(std::abs(dg) * 4.0f);
                      pd_bgra[i * 4u + 2u] = ClampUnorm8(std::abs(dr) * 4.0f);
                      pd_bgra[i * 4u + 3u] = 255u;
                    } else {
                      pd_bgra[i * 4u + 3u] = 255u;
                    }
                  }
                  const fs::path pdelta_path = out_dir / "planar_glass_delta.png";
                  if (SavePngBgra8(pdelta_path, ww, wh, pd_bgra)) {
                    std::cout << std::format("Saved {} (nz_rgb={})\n", pdelta_path.string(), pd_nz);
                  }
                  if (!pre_glass_scene_buf.empty() && pre_glass_scene_fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                    std::vector<uint8_t> comp_bgra(px_count * 4u, 0u);
                    for (size_t i = 0u; i < px_count; ++i) {
                      comp_bgra[i * 4u + 0u] = LinearToSrgb8Clamp(pre_glass_scene_buf[i * 4u + 2u] + pd_buf[i * 4u + 2u]);
                      comp_bgra[i * 4u + 1u] = LinearToSrgb8Clamp(pre_glass_scene_buf[i * 4u + 1u] + pd_buf[i * 4u + 1u]);
                      comp_bgra[i * 4u + 2u] = LinearToSrgb8Clamp(pre_glass_scene_buf[i * 4u + 0u] + pd_buf[i * 4u + 0u]);
                      comp_bgra[i * 4u + 3u] = 255u;
                    }
                    const fs::path preplay_path = out_dir / "planar_replayed_frame.png";
                    if (SavePngBgra8(preplay_path, ww, wh, comp_bgra)) {
                      std::cout << "Saved " << preplay_path.string() << "\n";
                    }
                    const fs::path ppretaa_path = out_dir / "planar_pretaa.png";
                    if (SavePngBgra8(ppretaa_path, ww, wh, comp_bgra)) {
                      std::cout << "Saved " << ppretaa_path.string() << "\n";
                    }
                  }
                }
              }
            }
          }
        }
      }
    }

    // Step 4: Pass 1 replay with t49 = frr_filt_srv, t50 = lod_srv (rs = 0.0f since it ran last).
    UnbindRenderTargets();
    UnbindAllSrvs();
    UnbindComputeUavs();
    context_->ClearRenderTargetView(replay1_rtv.Get(), zero_f);
    draw_glass_list(replay1_rtv.Get(), nullptr, frr_filt_srv.Get(), lod_srv.Get());
    UnbindRenderTargets();
    UnbindAllSrvs();
    context_->Flush();

    // Step 4b: Pass 1 replay with constant bright magenta (1, 0, 1, 1) in t49.
    ComPtr<ID3D11Texture2D> mag_tex;
    ComPtr<ID3D11ShaderResourceView> mag_srv;
    ComPtr<ID3D11BlendState> opaque_bs;
    {
      D3D11_BLEND_DESC obd = {};
      obd.RenderTarget[0].BlendEnable = FALSE;
      obd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
      device_->CreateBlendState(&obd, &opaque_bs);
    }
    ComPtr<ID3D11Texture2D> r0_op_tex, r1_mag_op_tex;
    ComPtr<ID3D11RenderTargetView> r0_op_rtv, r1_mag_op_rtv;
    device_->CreateTexture2D(&tmp_desc, nullptr, &r0_op_tex);
    device_->CreateRenderTargetView(r0_op_tex.Get(), nullptr, &r0_op_rtv);
    device_->CreateTexture2D(&tmp_desc, nullptr, &r1_mag_op_tex);
    device_->CreateRenderTargetView(r1_mag_op_tex.Get(), nullptr, &r1_mag_op_rtv);

    auto draw_glass_list_opaque = [&](ID3D11RenderTargetView* target_rtv,
                                      ID3D11ShaderResourceView* t49_srv, ID3D11ShaderResourceView* t50_srv) {
      ID3D11RenderTargetView* rtvs_local[1] = {target_rtv};
      context_->OMSetRenderTargets(1u, rtvs_local, glass_dsv);
      context_->OMSetDepthStencilState(glass_ds, 0u);
      context_->OMSetBlendState(opaque_bs.Get(), zero_f, 0xFFFFFFFFu);
      for (const CmdDraw& gcmd : wrv_glass_draws_) {
        context_->IASetPrimitiveTopology(static_cast<D3D11_PRIMITIVE_TOPOLOGY>(gcmd.topology));
        context_->IASetInputLayout(GetOrCreateInputLayout(gcmd.input_layout_id, gcmd.vs_id));
        if (gcmd.ib_dyn_size > 0u) {
          ID3D11Buffer* ib = UploadDynamicSlice(&dyn_ib_, D3D11_BIND_INDEX_BUFFER, gcmd.ib_dyn_offset, gcmd.ib_dyn_size);
          context_->IASetIndexBuffer(ib, static_cast<DXGI_FORMAT>(gcmd.ib_format), 0u);
        } else if (gcmd.ib_resource_id != kInvalidId) {
          context_->IASetIndexBuffer(GetBuffer(gcmd.ib_resource_id), static_cast<DXGI_FORMAT>(gcmd.ib_format), gcmd.ib_offset);
        } else {
          context_->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0u);
        }
        const uint32_t vb_count = std::min(gcmd.vb_count, kMaxVbs);
        std::array<ID3D11Buffer*, kMaxVbs> vbs = {};
        std::array<UINT, kMaxVbs> strides = {};
        std::array<UINT, kMaxVbs> offsets = {};
        for (uint32_t i = 0u; i < vb_count; ++i) {
          const VbBinding& vb = gcmd.vbs[i];
          strides[i] = vb.stride;
          if (vb.dyn_size > 0u) {
            vbs[i] = UploadDynamicSlice(&dyn_vbs_[i], D3D11_BIND_VERTEX_BUFFER, vb.dyn_offset, vb.dyn_size);
            offsets[i] = 0u;
          } else {
            vbs[i] = GetBuffer(vb.resource_id);
            offsets[i] = vb.offset;
          }
        }
        context_->IASetVertexBuffers(0u, kMaxVbs, vbs.data(), strides.data(), offsets.data());
        auto bind_vs = shaders_.find(static_cast<uint32_t>(gcmd.vs_id));
        context_->VSSetShader((bind_vs != shaders_.end()) ? bind_vs->second.vs.Get() : nullptr, nullptr, 0u);
        auto bind_ps = shaders_.find(static_cast<uint32_t>(gcmd.ps_id));
        context_->PSSetShader((bind_ps != shaders_.end()) ? bind_ps->second.ps.Get() : nullptr, nullptr, 0u);
        context_->GSSetShader(nullptr, nullptr, 0u);
        ID3D11RasterizerState* rs = nullptr;
        if (auto it = rs_states_.find(static_cast<uint32_t>(gcmd.rs_state_id)); it != rs_states_.end()) rs = it->second.Get();
        context_->RSSetState(rs);
        const uint32_t vp_count = std::min(gcmd.viewport_count, kMaxViewports);
        context_->RSSetViewports(vp_count, (vp_count > 0u) ? gcmd.viewports : nullptr);
        const uint32_t sc_count = std::min(gcmd.scissor_count, kMaxScissors);
        context_->RSSetScissorRects(sc_count, (sc_count > 0u) ? gcmd.scissors : nullptr);
        BindConstantBuffers(ShaderStage::VS, gcmd.vs_cbs);
        BindConstantBuffers(ShaderStage::PS, gcmd.ps_cbs);
        std::array<ID3D11ShaderResourceView*, kMaxSrvs> vs_srvs = {};
        std::array<ID3D11ShaderResourceView*, kMaxSrvs> ps_srvs = {};
        std::array<ID3D11SamplerState*, kMaxSamplers> vs_samps = {};
        std::array<ID3D11SamplerState*, kMaxSamplers> ps_samps = {};
        for (uint32_t i = 0u; i < kMaxSrvs; ++i) { vs_srvs[i] = GetSrv(gcmd.vs_srvs[i]); ps_srvs[i] = GetSrv(gcmd.ps_srvs[i]); }
        for (uint32_t i = 0u; i < kMaxSamplers; ++i) { vs_samps[i] = GetSampler(gcmd.vs_samplers[i]); ps_samps[i] = GetSampler(gcmd.ps_samplers[i]); }
        context_->VSSetShaderResources(0u, kMaxSrvs, vs_srvs.data());
        context_->PSSetShaderResources(0u, kMaxSrvs, ps_srvs.data());
        if constexpr (kMaxSrvs <= 20u) {
          ID3D11ShaderResourceView* t20_srv = default_t20_3d_srv_.Get();
          context_->PSSetShaderResources(20u, 1u, &t20_srv);
        }
        if constexpr (kMaxSrvs <= 26u) {
          ID3D11ShaderResourceView* t26_srv = default_t26_3d_srv_.Get();
          context_->PSSetShaderResources(26u, 1u, &t26_srv);
        }
        ID3D11ShaderResourceView* frr_pair[2] = {t49_srv, t50_srv};
        context_->PSSetShaderResources(49u, 2u, frr_pair);
        context_->VSSetSamplers(0u, kMaxSamplers, vs_samps.data());
        context_->PSSetSamplers(0u, kMaxSamplers, ps_samps.data());
        switch (static_cast<DrawKind>(gcmd.draw_kind)) {
          case DrawKind::Draw: context_->Draw(gcmd.count, gcmd.first); break;
          case DrawKind::DrawIndexed: context_->DrawIndexed(gcmd.count, gcmd.first, gcmd.vertex_offset); break;
          case DrawKind::DrawInstanced: context_->DrawInstanced(gcmd.count, gcmd.instance_count, gcmd.first, gcmd.first_instance); break;
          case DrawKind::DrawIndexedInstanced: context_->DrawIndexedInstanced(gcmd.count, gcmd.instance_count, gcmd.first, gcmd.vertex_offset, gcmd.first_instance); break;
        }
      }
    };

    context_->ClearRenderTargetView(r0_op_rtv.Get(), zero_f);
    draw_glass_list_opaque(r0_op_rtv.Get(), nullptr, nullptr);
    UnbindRenderTargets(); UnbindAllSrvs(); context_->Flush();

    {
      D3D11_TEXTURE2D_DESC md = frr_desc;
      md.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      md.Usage = D3D11_USAGE_IMMUTABLE;
      std::vector<uint16_t> mag_data(static_cast<size_t>(ww) * wh * 4u);
      for (size_t i = 0u; i < static_cast<size_t>(ww) * wh; ++i) {
        mag_data[i * 4u + 0u] = 0x3C00u;  // 1.0
        mag_data[i * 4u + 1u] = 0x0000u;  // 0.0
        mag_data[i * 4u + 2u] = 0x3C00u;  // 1.0
        mag_data[i * 4u + 3u] = 0x3C00u;  // 1.0
      }
      D3D11_SUBRESOURCE_DATA init = {mag_data.data(), ww * 8u, 0u};
      if (SUCCEEDED(device_->CreateTexture2D(&md, &init, &mag_tex)) &&
          SUCCEEDED(device_->CreateShaderResourceView(mag_tex.Get(), nullptr, &mag_srv))) {
        context_->ClearRenderTargetView(replay1_mag_rtv.Get(), zero_f);
        draw_glass_list(replay1_mag_rtv.Get(), nullptr, mag_srv.Get(), lod_srv.Get());
        UnbindRenderTargets(); UnbindAllSrvs(); context_->Flush();

        context_->ClearRenderTargetView(r1_mag_op_rtv.Get(), zero_f);
        draw_glass_list_opaque(r1_mag_op_rtv.Get(), mag_srv.Get(), lod_srv.Get());
        UnbindRenderTargets(); UnbindAllSrvs(); context_->Flush();
      }
    }

    // Read back replay0, replay1, replay1_mag and compute exact stats + PNGs.
    auto read_rgba16f = [&](ID3D11Texture2D* tex, std::vector<float>* out) -> bool {
      D3D11_TEXTURE2D_DESC sd = {};
      sd.Width = ww;
      sd.Height = wh;
      sd.MipLevels = 1u;
      sd.ArraySize = 1u;
      sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      sd.SampleDesc.Count = 1u;
      sd.Usage = D3D11_USAGE_STAGING;
      sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> st;
      if (FAILED(device_->CreateTexture2D(&sd, nullptr, &st))) return false;
      context_->CopyResource(st.Get(), tex);
      D3D11_MAPPED_SUBRESOURCE m = {};
      if (FAILED(context_->Map(st.Get(), 0u, D3D11_MAP_READ, 0u, &m))) return false;
      out->resize(static_cast<size_t>(ww) * wh * 4u);
      for (uint32_t y = 0u; y < wh; ++y) {
        const uint16_t* srow = reinterpret_cast<const uint16_t*>(
            static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch);
        float* drow = out->data() + static_cast<size_t>(y) * ww * 4u;
        for (uint32_t x = 0u; x < ww * 4u; ++x) {
          drow[x] = HalfToFloat(srow[x]);
        }
      }
      context_->Unmap(st.Get(), 0u);
      return true;
    };
    auto log_buf_stats = [&](const char* name, const std::vector<float>& buf) {
      uint64_t nz = 0u, nz_a = 0u;
      double sr = 0.0, sg = 0.0, sb = 0.0, sa = 0.0;
      float mr = 0.0f, mg = 0.0f, mb = 0.0f, ma = 0.0f;
      for (size_t i = 0u; i < static_cast<size_t>(ww) * wh; ++i) {
        const float r = buf[i * 4u + 0u], g = buf[i * 4u + 1u], b = buf[i * 4u + 2u], a = buf[i * 4u + 3u];
        if (r != 0.0f || g != 0.0f || b != 0.0f) {
          ++nz;
          sr += r; sg += g; sb += b;
          mr = std::max(mr, r); mg = std::max(mg, g); mb = std::max(mb, b);
        }
        if (a != 0.0f) {
          ++nz_a;
          sa += a;
          ma = std::max(ma, a);
        }
      }
      const double inv = nz > 0u ? (1.0 / static_cast<double>(nz)) : 0.0;
      const double inv_a = nz_a > 0u ? (1.0 / static_cast<double>(nz_a)) : 0.0;
      std::cout << std::format(
          "{}: nz_rgb={} mean_rgb=({:.5f},{:.5f},{:.5f}) max_rgb=({:.5f},{:.5f},{:.5f}) nz_a={} mean_a={:.5f} max_a={:.5f}\n",
          name, nz, sr * inv, sg * inv, sb * inv, mr, mg, mb, nz_a, sa * inv_a, ma);
    };
    auto log_delta_stats = [&](const char* name, const std::vector<float>& a, const std::vector<float>& b,
                               bool save_png, const fs::path& png_path) {
      uint64_t gt_1e4 = 0u;
      double sr = 0.0, sg = 0.0, sb = 0.0;
      float mr = 0.0f, mg = 0.0f, mb = 0.0f;
      std::vector<uint8_t> bgra(static_cast<size_t>(ww) * wh * 4u, 0u);
      for (size_t i = 0u; i < static_cast<size_t>(ww) * wh; ++i) {
        const float dr = std::abs(b[i * 4u + 0u] - a[i * 4u + 0u]);
        const float dg = std::abs(b[i * 4u + 1u] - a[i * 4u + 1u]);
        const float db = std::abs(b[i * 4u + 2u] - a[i * 4u + 2u]);
        if (dr > 1e-4f || dg > 1e-4f || db > 1e-4f) ++gt_1e4;
        sr += dr; sg += dg; sb += db;
        mr = std::max(mr, dr); mg = std::max(mg, dg); mb = std::max(mb, db);
        if (save_png) {
          bgra[i * 4u + 0u] = ClampUnorm8(db * 4.0f);
          bgra[i * 4u + 1u] = ClampUnorm8(dg * 4.0f);
          bgra[i * 4u + 2u] = ClampUnorm8(dr * 4.0f);
          bgra[i * 4u + 3u] = 255u;
        }
      }
      const double inv = (ww * wh) > 0u ? (1.0 / static_cast<double>(ww * wh)) : 0.0;
      std::cout << std::format(
          "{}: delta>1e-4={} mean_abs_rgb=({:.6f},{:.6f},{:.6f}) max_abs_rgb=({:.5f},{:.5f},{:.5f})\n",
          name, gt_1e4, sr * inv, sg * inv, sb * inv, mr, mg, mb);
      if (save_png && SavePngBgra8(png_path, ww, wh, bgra)) {
        std::cout << "Saved " << png_path.string() << "\n";
      }
    };

    std::vector<float> r0_buf, r1_buf, frr_filt_buf, r1_mag_buf;
    if (read_rgba16f(replay_tmp_tex.Get(), &r0_buf) &&
        read_rgba16f(replay1_tex.Get(), &r1_buf) &&
        read_rgba16f(frr_filt_tex.Get(), &frr_filt_buf)) {
      log_buf_stats("glass_replay0", r0_buf);
      log_buf_stats("glass_replay1", r1_buf);
      const size_t px_count = static_cast<size_t>(ww) * wh;
      std::vector<float> delta_buf(px_count * 4u, 0.0f);
      uint64_t nz_rgb = 0u, gt_1e4 = 0u;
      double sr = 0.0, sg = 0.0, sb = 0.0;
      float mr = 0.0f, mg = 0.0f, mb = 0.0f;
      std::vector<uint8_t> delta_bgra(px_count * 4u, 0u);
      for (size_t i = 0u; i < px_count; ++i) {
        if (frr_filt_buf[i * 4u + 3u] > 0.0f) {
          const float dr = r1_buf[i * 4u + 0u] - r0_buf[i * 4u + 0u];
          const float dg = r1_buf[i * 4u + 1u] - r0_buf[i * 4u + 1u];
          const float db = r1_buf[i * 4u + 2u] - r0_buf[i * 4u + 2u];
          delta_buf[i * 4u + 0u] = dr;
          delta_buf[i * 4u + 1u] = dg;
          delta_buf[i * 4u + 2u] = db;
          delta_buf[i * 4u + 3u] = 1.0f;
          if (dr != 0.0f || dg != 0.0f || db != 0.0f) {
            ++nz_rgb;
            sr += dr; sg += dg; sb += db;
            mr = std::max(mr, std::abs(dr));
            mg = std::max(mg, std::abs(dg));
            mb = std::max(mb, std::abs(db));
          }
          if (std::abs(dr) > 1e-4f || std::abs(dg) > 1e-4f || std::abs(db) > 1e-4f) {
            ++gt_1e4;
          }
          delta_bgra[i * 4u + 0u] = ClampUnorm8(std::abs(db) * 4.0f);
          delta_bgra[i * 4u + 1u] = ClampUnorm8(std::abs(dg) * 4.0f);
          delta_bgra[i * 4u + 2u] = ClampUnorm8(std::abs(dr) * 4.0f);
          delta_bgra[i * 4u + 3u] = 255u;
        } else {
          delta_bgra[i * 4u + 3u] = 255u;
        }
      }
      const double inv_nz = nz_rgb > 0u ? (1.0 / static_cast<double>(nz_rgb)) : 0.0;
      std::cout << std::format(
          "glass_delta: nz_rgb={} delta>1e-4={} mean_rgb=({:.5f},{:.5f},{:.5f}) max_rgb=({:.5f},{:.5f},{:.5f})\n",
          nz_rgb, gt_1e4, sr * inv_nz, sg * inv_nz, sb * inv_nz, mr, mg, mb);
      const fs::path delta_path = out_dir / "glass_delta.png";
      if (SavePngBgra8(delta_path, ww, wh, delta_bgra)) {
        std::cout << "Saved " << delta_path.string() << "\n";
      }
      SaveTexture2DPng(device_.Get(), context_.Get(), replay_tmp_tex.Get(), 0u, out_dir / "glass_replay0.png");
      SaveTexture2DPng(device_.Get(), context_.Get(), replay1_tex.Get(), 0u, out_dir / "glass_replay1.png");

      // Additive composite of delta into res=225 (wrv_glass_rtv0_res_id_) before draw 356.
      if (auto it = resources_.find(static_cast<uint32_t>(wrv_glass_rtv0_res_id_));
          it != resources_.end() && it->second.tex2d) {
        D3D11_TEXTURE2D_DESC lit_desc = {};
        it->second.tex2d->GetDesc(&lit_desc);
        if (lit_desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
          std::vector<float> scene_buf;
          if (read_rgba16f(it->second.tex2d.Get(), &scene_buf)) {
            std::vector<uint16_t> comp_half(px_count * 4u, 0u);
            std::vector<uint8_t> remote_pretaa_bgra(px_count * 4u, 0u);
            for (size_t i = 0u; i < px_count; ++i) {
              const float r = scene_buf[i * 4u + 0u] + delta_buf[i * 4u + 0u];
              const float g = scene_buf[i * 4u + 1u] + delta_buf[i * 4u + 1u];
              const float b = scene_buf[i * 4u + 2u] + delta_buf[i * 4u + 2u];
              const float a = scene_buf[i * 4u + 3u];
              comp_half[i * 4u + 0u] = FloatToHalf(r);
              comp_half[i * 4u + 1u] = FloatToHalf(g);
              comp_half[i * 4u + 2u] = FloatToHalf(b);
              comp_half[i * 4u + 3u] = FloatToHalf(a);
              remote_pretaa_bgra[i * 4u + 0u] = LinearToSrgb8Clamp(b);
              remote_pretaa_bgra[i * 4u + 1u] = LinearToSrgb8Clamp(g);
              remote_pretaa_bgra[i * 4u + 2u] = LinearToSrgb8Clamp(r);
              remote_pretaa_bgra[i * 4u + 3u] = 255u;
            }
            const fs::path rpretaa_path = out_dir / "remote_pretaa.png";
            if (SavePngBgra8(rpretaa_path, ww, wh, remote_pretaa_bgra)) {
              std::cout << "Saved " << rpretaa_path.string() << "\n";
            }
            D3D11_TEXTURE2D_DESC cd = lit_desc;
            cd.Width = ww;
            cd.Height = wh;
            cd.MipLevels = 1u;
            cd.ArraySize = 1u;
            cd.SampleDesc.Count = 1u;
            cd.SampleDesc.Quality = 0u;
            cd.Usage = D3D11_USAGE_DEFAULT;
            cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            cd.CPUAccessFlags = 0u;
            cd.MiscFlags = 0u;
            D3D11_SUBRESOURCE_DATA init = {comp_half.data(), ww * 8u, 0u};
            ComPtr<ID3D11Texture2D> comp_tex;
            if (SUCCEEDED(device_->CreateTexture2D(&cd, &init, &comp_tex))) {
              D3D11_BOX box = {0u, 0u, 0u, std::min(ww, lit_desc.Width), std::min(wh, lit_desc.Height), 1u};
              context_->CopySubresourceRegion(it->second.tex2d.Get(), 0u, 0u, 0u, 0u, comp_tex.Get(), 0u, &box);
              std::cout << std::format("Composited additive glass_delta into res={} ({}x{}).\n",
                                       wrv_glass_rtv0_res_id_, lit_desc.Width, lit_desc.Height);
            }
          }
        } else {
          std::cout << std::format("Skipped additive composite into res={}: unsupported fmt={}.\n",
                                   wrv_glass_rtv0_res_id_, static_cast<uint32_t>(lit_desc.Format));
        }
      }
    }
    if (mag_srv && read_rgba16f(replay1_mag_tex.Get(), &r1_mag_buf)) {
      log_buf_stats("glass_replay1_magenta", r1_mag_buf);
      log_delta_stats("glass_delta_magenta(mag-r0)", r0_buf, r1_mag_buf, true, out_dir / "glass_delta_magenta.png");
      SaveTexture2DPng(device_.Get(), context_.Get(), replay1_mag_tex.Get(), 0u, out_dir / "glass_replay1_magenta.png");
    }
    std::vector<float> r0_op_buf, r1_mag_op_buf;
    if (read_rgba16f(r0_op_tex.Get(), &r0_op_buf)) {
      log_buf_stats("glass_replay0_opaque", r0_op_buf);
    }
    if (mag_srv && read_rgba16f(r1_mag_op_tex.Get(), &r1_mag_op_buf)) {
      log_buf_stats("glass_replay1_magenta_opaque", r1_mag_op_buf);
      log_delta_stats("glass_delta_magenta_opaque(mag-r0)", r0_op_buf, r1_mag_op_buf, true,
                      out_dir / "glass_delta_magenta_opaque.png");
    }
  }

  void SaveProbePanoramas(const fs::path& out_dir) {
    SaveProbePanoramasEx(out_dir, probe_depth_u32_.Get(), probe_colour_.Get(),
                         "probe_panorama_clean.png", "probe_colour_clean.png");
  }

  void SaveProbePanoramasEx(const fs::path& out_dir, ID3D11Texture2D* depth_tex, ID3D11Texture2D* colour_tex,
                            const char* depth_name, const char* colour_name) {
    UnbindRenderTargets();
    UnbindAllSrvs();
    UnbindComputeUavs();
    context_->Flush();

    constexpr uint32_t kPanoW = 1024u;
    constexpr uint32_t kPanoH = 512u;
    constexpr float kPi = 3.14159265358979323846f;

    auto sample_cube_face = [](float dx, float dy, float dz, uint32_t* out_face, uint32_t* out_x, uint32_t* out_y) {
      const float ax = std::abs(dx), ay = std::abs(dy), az = std::abs(dz);
      uint32_t face = 0u;
      float fwd = 1.0f, u = 0.0f, v = 0.0f;
      if (ax >= ay && ax >= az) {
        face = dx >= 0.0f ? 0u : 1u;
        fwd = ax;
        u = dx >= 0.0f ? -dz : dz;
        v = -dy;
      } else if (ay >= az) {
        face = dy >= 0.0f ? 2u : 3u;
        fwd = ay;
        u = dx;
        v = dy >= 0.0f ? dz : -dz;
      } else {
        face = dz >= 0.0f ? 4u : 5u;
        fwd = az;
        u = dz >= 0.0f ? dx : -dx;
        v = -dy;
      }
      const float inv = 1.0f / std::max(fwd, 1e-6f);
      const float px = (u * inv * 0.5f + 0.5f) * static_cast<float>(kProbeRes);
      const float py = (v * inv * 0.5f + 0.5f) * static_cast<float>(kProbeRes);
      *out_face = face;
      *out_x = static_cast<uint32_t>(std::clamp(static_cast<int>(std::floor(px)), 0, static_cast<int>(kProbeRes) - 1));
      *out_y = static_cast<uint32_t>(std::clamp(static_cast<int>(std::floor(py)), 0, static_cast<int>(kProbeRes) - 1));
    };

    // Depth/normal panorama from R32_UINT probe.
    {
      D3D11_TEXTURE2D_DESC sd = {};
      sd.Width = kProbeRes;
      sd.Height = kProbeRes;
      sd.MipLevels = 1u;
      sd.ArraySize = 6u;
      sd.Format = DXGI_FORMAT_R32_UINT;
      sd.SampleDesc.Count = 1u;
      sd.Usage = D3D11_USAGE_STAGING;
      sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      if (SUCCEEDED(device_->CreateTexture2D(&sd, nullptr, &staging))) {
        context_->CopyResource(staging.Get(), depth_tex);
        std::vector<uint32_t> faces(static_cast<size_t>(6u) * kProbeRes * kProbeRes, 0xFFFFFFFFu);
        uint32_t non_empty = 0u;
        for (uint32_t f = 0u; f < 6u; ++f) {
          D3D11_MAPPED_SUBRESOURCE m = {};
          if (SUCCEEDED(context_->Map(staging.Get(), f, D3D11_MAP_READ, 0u, &m))) {
            for (uint32_t y = 0u; y < kProbeRes; ++y) {
              uint32_t* dst = &faces[(static_cast<size_t>(f) * kProbeRes + y) * kProbeRes];
              std::memcpy(dst,
                          static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch,
                          kProbeRes * 4u);
              for (uint32_t x = 0u; x < kProbeRes; ++x) {
                if (dst[x] != 0xFFFFFFFFu) ++non_empty;
              }
            }
            context_->Unmap(staging.Get(), f);
          }
        }
        std::cout << std::format("Probe depth R32_UINT non-empty texels: {} / {}\n",
                                 non_empty, 6u * kProbeRes * kProbeRes);
        std::vector<uint8_t> bgra(static_cast<size_t>(kPanoW) * kPanoH * 4u, 0u);
        for (uint32_t y = 0u; y < kPanoH; ++y) {
          const float theta = ((static_cast<float>(y) + 0.5f) / kPanoH) * kPi;
          const float st = std::sin(theta), ct = std::cos(theta);
          for (uint32_t x = 0u; x < kPanoW; ++x) {
            const float phi = ((static_cast<float>(x) + 0.5f) / kPanoW) * 2.0f * kPi - kPi;
            uint32_t f = 0u, fx = 0u, fy = 0u;
            sample_cube_face(st * std::sin(phi), ct, st * std::cos(phi), &f, &fx, &fy);
            const uint32_t word = faces[(static_cast<size_t>(f) * kProbeRes + fy) * kProbeRes + fx];
            uint8_t r = 0u, g = 0u, b = 0u;
            if (word != 0xFFFFFFFFu) {
              const float dist = static_cast<float>((word & 0x7FFFFFFFu) >> 12u) * (kProbeRange / 524287.0f);
              const float vis = std::clamp(1.0f - std::log2(1.0f + dist) / std::log2(1.0f + kProbeRange), 0.0f, 1.0f);
              const uint8_t v = ClampUnorm8(vis);
              r = g = b = v;
            }
            const size_t idx = (static_cast<size_t>(y) * kPanoW + x) * 4u;
            bgra[idx + 0u] = b;
            bgra[idx + 1u] = g;
            bgra[idx + 2u] = r;
            bgra[idx + 3u] = 255u;
          }
        }
        const fs::path p = out_dir / depth_name;
        if (SavePngBgra8(p, kPanoW, kPanoH, bgra)) {
          std::cout << "Saved " << p.string() << "\n";
        }
      }
    }

    // Colour panorama from RGBA16F probe colour cube mip 0.
    {
      D3D11_TEXTURE2D_DESC sd = {};
      sd.Width = kProbeRes;
      sd.Height = kProbeRes;
      sd.MipLevels = kProbeMips;
      sd.ArraySize = 6u;
      sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      sd.SampleDesc.Count = 1u;
      sd.Usage = D3D11_USAGE_STAGING;
      sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      if (SUCCEEDED(device_->CreateTexture2D(&sd, nullptr, &staging))) {
        context_->CopyResource(staging.Get(), colour_tex);
        std::vector<uint16_t> faces(static_cast<size_t>(6u) * kProbeRes * kProbeRes * 4u, 0u);
        for (uint32_t f = 0u; f < 6u; ++f) {
          const UINT sub = D3D11CalcSubresource(0u, f, kProbeMips);
          D3D11_MAPPED_SUBRESOURCE m = {};
          if (SUCCEEDED(context_->Map(staging.Get(), sub, D3D11_MAP_READ, 0u, &m))) {
            for (uint32_t y = 0u; y < kProbeRes; ++y) {
              std::memcpy(&faces[((static_cast<size_t>(f) * kProbeRes + y) * kProbeRes) * 4u],
                          static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch,
                          kProbeRes * 8u);
            }
            context_->Unmap(staging.Get(), sub);
          }
        }
        std::vector<uint8_t> bgra(static_cast<size_t>(kPanoW) * kPanoH * 4u, 0u);
        uint32_t col_nz = 0u;
        for (uint32_t y = 0u; y < kPanoH; ++y) {
          const float theta = ((static_cast<float>(y) + 0.5f) / kPanoH) * kPi;
          const float st = std::sin(theta), ct = std::cos(theta);
          for (uint32_t x = 0u; x < kPanoW; ++x) {
            const float phi = ((static_cast<float>(x) + 0.5f) / kPanoW) * 2.0f * kPi - kPi;
            uint32_t f = 0u, fx = 0u, fy = 0u;
            sample_cube_face(st * std::sin(phi), ct, st * std::cos(phi), &f, &fx, &fy);
            const uint16_t* px = &faces[((static_cast<size_t>(f) * kProbeRes + fy) * kProbeRes + fx) * 4u];
            const float a = HalfToFloat(px[3]);
            if (a > 0.0f) ++col_nz;
            const float inv_a = a > 1e-4f ? (1.0f / a) : 1.0f;
            const size_t idx = (static_cast<size_t>(y) * kPanoW + x) * 4u;
            bgra[idx + 0u] = LinearToSrgb8Clamp(HalfToFloat(px[2]) * inv_a);
            bgra[idx + 1u] = LinearToSrgb8Clamp(HalfToFloat(px[1]) * inv_a);
            bgra[idx + 2u] = LinearToSrgb8Clamp(HalfToFloat(px[0]) * inv_a);
            bgra[idx + 3u] = 255u;
          }
        }
        std::cout << std::format("Probe colour pano alpha>0 pixels: {} / {}\n", col_nz, kPanoW * kPanoH);
        const fs::path p = out_dir / colour_name;
        if (SavePngBgra8(p, kPanoW, kPanoH, bgra)) {
          std::cout << "Saved " << p.string() << "\n";
        }
      }
    }
  }

  fs::path frame_dir_;
  Manifest manifest_;
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<ID3D11DeviceContext1> context1_;

  bool wrv_enabled_ = false;
  bool wrv_forward_glass_enabled_ = false;
  bool wrv_remote_probe_enabled_ = false;
  bool wrv_planar_ref_enabled_ = false;
  float wrv_planar_ref_y_ = 0.0f;
  bool wrv_has_lighting_ = false;
  bool wrv_has_water_ = false;
  bool wrv_probe_cleared_ = false;
  bool wrv_colour_done_ = false;
  bool wrv_water_done_ = false;
  bool wrv_glass_done_ = false;
  uint32_t wrv_lighting_draw_index_ = 0u;
  CmdDraw wrv_lighting_cmd_ = {};
  int32_t wrv_lighting_lights_srv_id_ = kInvalidId;
  uint32_t wrv_lamp_count_ = 0u;
  uint32_t wrv_uv_gs_draws_ = 0u;
  uint32_t wrv_non_uv_gs_draws_ = 0u;
  uint32_t wrv_lighting_w_ = 1505u;
  uint32_t wrv_lighting_h_ = 847u;
  uint32_t wrv_water_draw_index_ = 0u;
  int32_t wrv_glass_rtv0_res_id_ = kInvalidId;
  std::vector<CmdDraw> wrv_glass_draws_;
  std::vector<CmdDraw> wrv_post_lighting_draws_;
  uint32_t wrv_depth_inverted_ = 1u;
  uint32_t wrv_probe_draws_ = 0u;
  uint32_t wrv_skipped_billboards_ = 0u;
  float wrv_cam_pos_[3] = {};
  float wrv_cam_back_[3] = {};
  float wrv_view_proj_[16] = {};
  bool wrv_view_proj_valid_ = false;
  float wrv_sun_dir_[3] = {0.0f, 1.0f, 0.0f};
  float wrv_sun_color_[3] = {1.0f, 1.0f, 1.0f};
  CbBinding wrv_lighting_cb_scene_ = {};
  ID3D11ShaderResourceView* wrv_lighting_depth_srv_ = nullptr;
  ID3D11ShaderResourceView* wrv_lighting_mrt0_srv_ = nullptr;

  ComPtr<ID3D11GeometryShader> wrv_gs_;
  std::array<ComPtr<ID3D11GeometryShader>, 6> wrv_uv_gs_;
  ComPtr<ID3D11Buffer> lamp_buffer_;
  ComPtr<ID3D11ShaderResourceView> lamp_srv_;
  ComPtr<ID3D11PixelShader> wrv_probe_ps_;
  ComPtr<ID3D11ComputeShader> wrv_probe_col_cs_;
  ComPtr<ID3D11ComputeShader> wrv_probe_mips_cs_;
  ComPtr<ID3D11ComputeShader> wrv_water_cs_;
  fs::path wrv_shaders_dir_;
  ComPtr<ID3D11ComputeShader> wrv_glass_trace_cs_;
  ComPtr<ID3D11ComputeShader> wrv_glass_filter_cs_;
  ComPtr<ID3D11DepthStencilState> wrv_glass_ds_ge_;
  ComPtr<ID3D11DepthStencilState> wrv_glass_ds_le_;
  ComPtr<ID3D11Texture2D> probe_depth_u32_;
  ComPtr<ID3D11ShaderResourceView> probe_depth_u32_srv_;
  ComPtr<ID3D11UnorderedAccessView> probe_depth_u32_uav_;
  ComPtr<ID3D11Texture2D> probe_colour_;
  ComPtr<ID3D11ShaderResourceView> probe_colour_srv_;
  ComPtr<ID3D11RenderTargetView> probe_colour_rtv_;
  std::vector<ComPtr<ID3D11ShaderResourceView>> probe_colour_mip_srvs_;
  std::vector<ComPtr<ID3D11UnorderedAccessView>> probe_colour_mip_uavs_;
  ComPtr<ID3D11Texture2D> probe_dsv_tex_;
  ComPtr<ID3D11DepthStencilView> probe_dsv_;
  ComPtr<ID3D11ComputeShader> wrv_remote_target_cs_;
  std::vector<CmdDraw> wrv_probe_draw_cmds_;
  ComPtr<ID3D11Texture2D> remote_probe_depth_u32_;
  ComPtr<ID3D11ShaderResourceView> remote_probe_depth_u32_srv_;
  ComPtr<ID3D11UnorderedAccessView> remote_probe_depth_u32_uav_;
  ComPtr<ID3D11Texture2D> remote_probe_colour_;
  ComPtr<ID3D11ShaderResourceView> remote_probe_colour_srv_;
  ComPtr<ID3D11RenderTargetView> remote_probe_colour_rtv_;
  std::vector<ComPtr<ID3D11ShaderResourceView>> remote_probe_colour_mip_srvs_;
  std::vector<ComPtr<ID3D11UnorderedAccessView>> remote_probe_colour_mip_uavs_;
  ComPtr<ID3D11Texture2D> remote_probe_dsv_tex_;
  ComPtr<ID3D11DepthStencilView> remote_probe_dsv_;
  ComPtr<ID3D11Texture2D> multi_probe_depth_;
  ComPtr<ID3D11ShaderResourceView> multi_probe_depth_srv_;
  ComPtr<ID3D11Texture2D> multi_probe_colour_;
  ComPtr<ID3D11ShaderResourceView> multi_probe_colour_srv_;
  ComPtr<ID3D11Buffer> cb_probe_;
  ComPtr<ID3D11Buffer> cb_clipmap_;
  ComPtr<ID3D11Buffer> cb_pass_;
  ComPtr<ID3D11Buffer> cb_refl_;
  ComPtr<ID3D11RasterizerState> wrv_rs_;
  ComPtr<ID3D11RasterizerState> wrv_planar_rs_;
  ComPtr<ID3D11DepthStencilState> wrv_ds_;
  ComPtr<ID3D11BlendState> wrv_bs_;
  ComPtr<ID3D11SamplerState> wrv_linear_samp_;
  ComPtr<ID3D11SamplerState> wrv_point_samp_;
  ComPtr<ID3D11Texture3D> default_t20_3d_tex_;
  ComPtr<ID3D11ShaderResourceView> default_t20_3d_srv_;
  ComPtr<ID3D11Texture3D> default_t26_3d_tex_;
  ComPtr<ID3D11ShaderResourceView> default_t26_3d_srv_;

  std::unordered_map<uint32_t, ShaderEntry> shaders_;
  std::unordered_map<uint32_t, std::vector<InputElementRecord>> input_layout_descs_;
  std::unordered_map<std::pair<int32_t, int32_t>, ComPtr<ID3D11InputLayout>, PairHash> input_layout_cache_;
  std::unordered_map<uint32_t, ResourceEntry> resources_;
  std::unordered_map<uint32_t, ViewEntry> views_;
  std::unordered_map<uint32_t, ComPtr<ID3D11SamplerState>> samplers_;
  std::unordered_map<uint32_t, ComPtr<ID3D11BlendState>> blend_states_;
  std::unordered_map<uint32_t, ComPtr<ID3D11DepthStencilState>> ds_states_;
  std::unordered_map<uint32_t, ComPtr<ID3D11RasterizerState>> rs_states_;

  std::unordered_map<uint32_t, std::string> blob_map_;
  std::vector<uint8_t> cb_data_;
  std::vector<uint8_t> dynamic_data_;
  std::vector<uint8_t> commands_data_;
  std::vector<uint8_t> cb_upload_scratch_;

  bool live_cam_move_active_ = false;
  float live_cam_offset_[3] = {};
  double last_seq_avg_cpu_ms_ = 0.0;
  double last_seq_avg_gpu_ms_ = 0.0;
  std::array<std::array<DynamicBuffer, kMaxCbs>, 4u> cb_pool_ = {};
  DynamicBuffer dyn_ib_;
  std::array<DynamicBuffer, kMaxVbs> dyn_vbs_ = {};
};

}  // namespace

int main(int argc, char** argv) {
  CliOptions opts;
  if (!ParseCli(argc, argv, &opts)) {
    PrintUsage();
    return 1;
  }
  if (opts.show_help) {
    PrintUsage();
    return 0;
  }

  const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(hr_co) && hr_co != RPC_E_CHANGED_MODE) {
    std::cerr << std::format("CoInitializeEx failed: 0x{:08X}\n", static_cast<uint32_t>(hr_co));
    return 1;
  }

  int exit_code = 0;
  {
    FrameReplayer replayer;
    if (!replayer.InitDevice()) {
      exit_code = 1;
    } else if (!opts.sequence_dir.empty()) {
      if (!replayer.ExecuteSequence(opts)) {
        exit_code = 1;
      }
    } else if (!replayer.LoadFrame(opts.frame_dir) || !replayer.Execute(opts)) {
      exit_code = 1;
    }
  }

  if (SUCCEEDED(hr_co)) {
    CoUninitialize();
  }
  return exit_code;
}
