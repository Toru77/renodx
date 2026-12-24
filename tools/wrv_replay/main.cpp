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

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

using namespace wrv_frame;

constexpr uint32_t kMaxCbBytes = 65536u;
constexpr uint32_t kLightingPsCrc = 0xCA3D8596u;
constexpr uint32_t kWaterSsrPsCrc = 0x17F931DEu;
constexpr uint32_t kBillboardPsCrc = 0x82E510D8u;
constexpr uint32_t kProbeRes = 512u;
constexpr uint32_t kProbeMips = 10u;
constexpr float kProbeRange = 1024.0f;

struct WrvProbeCb {
  float front_centre[4];
  float back_centre[4];
  float params[4];
  float trace[4];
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

void EmitProbeFace(float3 world[3], float2 uv[3], bool has_uv, uint face, inout TriangleStream<WrvProbeOutput> stream)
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
  float2 uv[3] = {float2(0.0, 0.0), float2(0.0, 0.0), float2(0.0, 0.0)};
  if (!WrvCameraWorldTriangle(clip, world)) return;
  EmitProbeFace(world, uv, false, instance, stream);
}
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
  fs::path out_dir;
  fs::path wrv_shaders_dir;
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
      << "Usage: wrv_replay.exe --frame <wrv_frame_dir> --out <out_dir> [options]\n"
      << "Options:\n"
      << "  --frame <dir>        Input WRV frame capture directory\n"
      << "  --out <dir>          Output directory for replayed PNGs\n"
      << "  --wrv-shaders <dir>  Run WRV probe capture, colour, mips, and water trace from <dir>\n"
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
    } else if (arg == "--keep-billboard") {
      out->keep_billboard = true;
    } else if (arg == "--frame" && i + 1 < argc) {
      out->frame_dir = argv[++i];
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
  if (!out->show_help && (out->frame_dir.empty() || out->out_dir.empty())) {
    std::cerr << "Error: --frame and --out are required.\n";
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
    return true;
  }

  bool LoadFrame(const fs::path& frame_dir) {
    frame_dir_ = frame_dir;
    if (!LoadManifest(frame_dir / "manifest.txt", &manifest_)) return false;
    if (manifest_.version != kFormatVersion) {
      std::cerr << "Warning: manifest version " << manifest_.version << " != expected " << kFormatVersion << "\n";
    }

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
    if (!opts.wrv_shaders_dir.empty()) {
      if (!InitWrv(opts.wrv_shaders_dir)) {
        return false;
      }
      PreScanWrvCommands();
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
    }

    if (opts.list_passes) {
      PrintPasses(passes);
    }

    return WriteOutputs(opts);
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
        const fs::path res_path = frame_dir_ / "resources" / std::format("res_{}.bin", meta.id);
        ReadBinaryFile(res_path, &init_blob);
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
    if (wrv_enabled_ && wrv_has_lighting_ && cmd.draw_index == wrv_water_draw_index_ && !wrv_water_done_) {
      RunWaterTrace(cmd, opts.out_dir);
      wrv_water_done_ = true;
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
      if (opts.has_dump_draw && cmd.draw_index == opts.dump_draw && cmd.rtv_count > 0u) {
        DumpRtvToPng(cmd.rtvs[0], opts.out_dir / std::format("draw_{}_rtv0.png", cmd.draw_index));
      }
      RunProbeColourAndMips(cmd, opts.out_dir);
      wrv_colour_done_ = true;
    } else if (opts.has_dump_draw && cmd.draw_index == opts.dump_draw && cmd.rtv_count > 0u) {
      DumpRtvToPng(cmd.rtvs[0], opts.out_dir / std::format("draw_{}_rtv0.png", cmd.draw_index));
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
        const fs::path out_png = opts.out_dir / "replayed_frame.png";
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

    // Convert optional in_game_backbuffer.bin -> in_game_backbuffer.png.
    // Format from wrv_frame_capture.hpp: 16-byte header {width, height, slices, dxgi_format} + tightly packed rows.
    const fs::path ingame_bin = frame_dir_ / "in_game_backbuffer.bin";
    if (fs::exists(ingame_bin)) {
      std::vector<uint8_t> raw;
      if (ReadBinaryFile(ingame_bin, &raw) && raw.size() >= 16u) {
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
          if (ConvertPixelsToBgra8(px_ptr, tight_pitch, img_w, img_h, fmt, &bgra)) {
            const fs::path out_png = opts.out_dir / "in_game_backbuffer.png";
            if (SavePngBgra8(out_png, img_w, img_h, bgra)) {
              std::cout << "Saved " << out_png.string() << "\n";
            }
          }
        } else if (bpp > 0u && manifest_.swapchain_w > 0u && manifest_.swapchain_h > 0u &&
                   raw.size() >= static_cast<size_t>(manifest_.swapchain_w) * manifest_.swapchain_h * bpp) {
          const size_t fallback_pitch = static_cast<size_t>(manifest_.swapchain_w) * bpp;
          std::vector<uint8_t> bgra;
          if (ConvertPixelsToBgra8(raw.data(), fallback_pitch, manifest_.swapchain_w, manifest_.swapchain_h,
                                   static_cast<DXGI_FORMAT>(manifest_.swapchain_fmt), &bgra)) {
            const fs::path out_png = opts.out_dir / "in_game_backbuffer.png";
            if (SavePngBgra8(out_png, manifest_.swapchain_w, manifest_.swapchain_h, bgra)) {
              std::cout << "Saved " << out_png.string() << "\n";
            }
          }
        }
      }
    }

    return ok;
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

    wrv_enabled_ = true;
    std::cout << "Initialized WRV replay pipeline from " << shader_dir.string() << "\n";
    return true;
  }

  void PreScanWrvCommands() {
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
        // Extract camera_pos, depth_inverted, sun_dir, sun_color matching wrv_report.hpp.
        float view_inv[12] = {};
        if (ReadCbFloats(wrv_lighting_cb_scene_, 16u, 12u, view_inv)) {
          wrv_cam_pos_[0] = view_inv[3];
          wrv_cam_pos_[1] = view_inv[7];
          wrv_cam_pos_[2] = view_inv[11];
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

    // Real VS stays bound; bind inline WrvProbeCameraGS and repo wrv_probe_capture.ps_5_0.hlsl.
    context_->GSSetShader(wrv_gs_.Get(), nullptr, 0u);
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

    // Bind PS t0/s0 only; leave VS t0..t15 untouched.
    ID3D11ShaderResourceView* null_ps_srvs[kMaxSrvs] = {};
    null_ps_srvs[0] = GetSrv(cmd.ps_srvs[0]);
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

  void SaveProbePanoramas(const fs::path& out_dir) {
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
        context_->CopyResource(staging.Get(), probe_depth_u32_.Get());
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
        const fs::path p = out_dir / "probe_panorama_clean.png";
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
        context_->CopyResource(staging.Get(), probe_colour_.Get());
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
        const fs::path p = out_dir / "probe_colour_clean.png";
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
  bool wrv_has_lighting_ = false;
  bool wrv_has_water_ = false;
  bool wrv_probe_cleared_ = false;
  bool wrv_colour_done_ = false;
  bool wrv_water_done_ = false;
  uint32_t wrv_lighting_draw_index_ = 0u;
  uint32_t wrv_water_draw_index_ = 0u;
  uint32_t wrv_depth_inverted_ = 1u;
  uint32_t wrv_probe_draws_ = 0u;
  uint32_t wrv_skipped_billboards_ = 0u;
  float wrv_cam_pos_[3] = {};
  float wrv_sun_dir_[3] = {0.0f, 1.0f, 0.0f};
  float wrv_sun_color_[3] = {1.0f, 1.0f, 1.0f};
  CbBinding wrv_lighting_cb_scene_ = {};
  ID3D11ShaderResourceView* wrv_lighting_depth_srv_ = nullptr;
  ID3D11ShaderResourceView* wrv_lighting_mrt0_srv_ = nullptr;

  ComPtr<ID3D11GeometryShader> wrv_gs_;
  ComPtr<ID3D11PixelShader> wrv_probe_ps_;
  ComPtr<ID3D11ComputeShader> wrv_probe_col_cs_;
  ComPtr<ID3D11ComputeShader> wrv_probe_mips_cs_;
  ComPtr<ID3D11ComputeShader> wrv_water_cs_;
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
  ComPtr<ID3D11Buffer> cb_probe_;
  ComPtr<ID3D11Buffer> cb_clipmap_;
  ComPtr<ID3D11Buffer> cb_pass_;
  ComPtr<ID3D11Buffer> cb_refl_;
  ComPtr<ID3D11RasterizerState> wrv_rs_;
  ComPtr<ID3D11DepthStencilState> wrv_ds_;
  ComPtr<ID3D11BlendState> wrv_bs_;
  ComPtr<ID3D11SamplerState> wrv_linear_samp_;
  ComPtr<ID3D11SamplerState> wrv_point_samp_;

  std::unordered_map<uint32_t, ShaderEntry> shaders_;
  std::unordered_map<uint32_t, std::vector<InputElementRecord>> input_layout_descs_;
  std::unordered_map<std::pair<int32_t, int32_t>, ComPtr<ID3D11InputLayout>, PairHash> input_layout_cache_;
  std::unordered_map<uint32_t, ResourceEntry> resources_;
  std::unordered_map<uint32_t, ViewEntry> views_;
  std::unordered_map<uint32_t, ComPtr<ID3D11SamplerState>> samplers_;
  std::unordered_map<uint32_t, ComPtr<ID3D11BlendState>> blend_states_;
  std::unordered_map<uint32_t, ComPtr<ID3D11DepthStencilState>> ds_states_;
  std::unordered_map<uint32_t, ComPtr<ID3D11RasterizerState>> rs_states_;

  std::vector<uint8_t> cb_data_;
  std::vector<uint8_t> dynamic_data_;
  std::vector<uint8_t> commands_data_;
  std::vector<uint8_t> cb_upload_scratch_;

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
    if (!replayer.InitDevice() || !replayer.LoadFrame(opts.frame_dir) || !replayer.Execute(opts)) {
      exit_code = 1;
    }
  }

  if (SUCCEEDED(hr_co)) {
    CoUninitialize();
  }
  return exit_code;
}
