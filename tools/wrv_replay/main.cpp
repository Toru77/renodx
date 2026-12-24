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

struct CliOptions {
  fs::path frame_dir;
  fs::path out_dir;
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
    } else if (arg == "--frame" && i + 1 < argc) {
      out->frame_dir = argv[++i];
    } else if (arg == "--out" && i + 1 < argc) {
      out->out_dir = argv[++i];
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
  const float srgb = (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
  return ClampUnorm8(srgb);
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
      if (offset + sizeof(uint32_t) * 2u > data.size()) break;
      uint32_t layout_id = 0u;
      uint32_t elem_count = 0u;
      std::memcpy(&layout_id, data.data() + offset, sizeof(layout_id));
      offset += sizeof(layout_id);
      std::memcpy(&elem_count, data.data() + offset, sizeof(elem_count));
      offset += sizeof(elem_count);

      const size_t bytes = static_cast<size_t>(elem_count) * sizeof(InputElementRecord);
      if (offset + bytes > data.size()) break;

      std::vector<InputElementRecord> elems(elem_count);
      if (elem_count > 0u) {
        std::memcpy(elems.data(), data.data() + offset, bytes);
      }
      offset += bytes;
      input_layout_descs_[layout_id] = std::move(elems);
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

    if (opts.has_dump_draw && cmd.draw_index == opts.dump_draw && cmd.rtv_count > 0u) {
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
    const DXGI_FORMAT fmt = static_cast<DXGI_FORMAT>(vit->second.record.desc.rtv.Format);
    const bool ok = SaveTexture2DPng(device_.Get(), context_.Get(), rit->second.tex2d.Get(), 0u, out_path, fmt);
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
    const fs::path ingame_bin = frame_dir_ / "in_game_backbuffer.bin";
    if (fs::exists(ingame_bin) && manifest_.swapchain_w > 0u && manifest_.swapchain_h > 0u &&
        manifest_.swapchain_fmt != 0u) {
      std::vector<uint8_t> raw;
      if (ReadBinaryFile(ingame_bin, &raw) && !raw.empty()) {
        const DXGI_FORMAT fmt = static_cast<DXGI_FORMAT>(manifest_.swapchain_fmt);
        const uint32_t bpp = DxgiBytesPerPixel(fmt);
        const size_t tight_pitch = static_cast<size_t>(manifest_.swapchain_w) * bpp;
        const size_t tight_size = tight_pitch * manifest_.swapchain_h;
        const uint8_t* px_ptr = raw.data();
        size_t row_pitch = tight_pitch;
        if (raw.size() >= sizeof(SubresourceChunkHeader) + tight_size) {
          SubresourceChunkHeader ch = {};
          std::memcpy(&ch, raw.data(), sizeof(ch));
          if (ch.byte_size > 0u && sizeof(SubresourceChunkHeader) + ch.byte_size <= raw.size()) {
            px_ptr = raw.data() + sizeof(SubresourceChunkHeader);
            row_pitch = (ch.row_pitch > 0u) ? ch.row_pitch : tight_pitch;
          }
        }
        std::vector<uint8_t> bgra;
        if (bpp > 0u && raw.size() >= tight_size &&
            ConvertPixelsToBgra8(px_ptr, row_pitch, manifest_.swapchain_w, manifest_.swapchain_h, fmt, &bgra)) {
          const fs::path out_png = opts.out_dir / "in_game_backbuffer.png";
          if (SavePngBgra8(out_png, manifest_.swapchain_w, manifest_.swapchain_h, bgra)) {
            std::cout << "Saved " << out_png.string() << "\n";
          }
        }
      }
    }

    return ok;
  }

  fs::path frame_dir_;
  Manifest manifest_;
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<ID3D11DeviceContext1> context1_;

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
