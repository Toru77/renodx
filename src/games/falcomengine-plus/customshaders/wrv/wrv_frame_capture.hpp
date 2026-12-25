#pragma once

// In-game 1:1 D3D11 frame capturer (mini-RenderDoc inside ReShade) using the shared binary contract in
// wrv_frame_format.hpp. Captures every native game draw, dispatch, clear, copy, shader DXBC, input layout, resource
// initial contents, dynamic VB/IB snapshots, deduplicated CB blobs, views, pipeline states, and the final swapchain
// backbuffer to <game_dir>/renodx-dev/falcomengine-plus/wrv_frame/.

#include <d3d11.h>
#include <d3d11_1.h>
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
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../../../utils/path.hpp"
#include "./wrv_frame_format.hpp"

namespace falcom_wrv::frame_capture {

inline constexpr uint32_t MAX_DYNAMIC_SNAPSHOT_BYTES = 4u * 1024u * 1024u;
inline constexpr uint32_t SEQ_FRAME_COUNT = 6u;
inline constexpr double SEQ_MIN_INTERVAL_S = 0.70;
inline constexpr double SEQ_MAX_INTERVAL_S = 1.60;
inline constexpr float SEQ_MIN_MOVE_DIST = 1.0f;
inline constexpr float SEQ_MIN_ROT_COS = 0.9396926f;  // cos(20 deg)

enum class SeqPhase : uint32_t {
  Idle = 0u,
  Active = 1u,
  Done = 2u,
  Failed = 3u,
};

struct SeqStatus {
  SeqPhase phase = SeqPhase::Idle;
  uint32_t captured_count = 0u;
  uint32_t target_count = SEQ_FRAME_COUNT;
  bool capturing_now = false;
  std::string output_directory = {};
  std::string error = {};
};

enum class Phase : uint32_t {
  Idle = 0u,
  Armed = 1u,
  Capturing = 2u,
  Done = 3u,
  Failed = 4u,
};

inline bool IsBusy(Phase phase) {
  return phase == Phase::Armed || phase == Phase::Capturing;
}

struct ShaderBlob {
  wrv_frame::ShaderStage stage = wrv_frame::ShaderStage::VS;
  std::vector<uint8_t> bytes = {};
};

struct PipelineRegistry {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, ShaderBlob> shader_blobs = {};
  std::unordered_map<uint64_t, std::vector<wrv_frame::InputElementRecord>> input_layouts = {};
};

inline PipelineRegistry g_registry;

struct StatusPublication {
  mutable std::shared_mutex mutex;
  uint32_t command_count = 0u;
  uint32_t draw_count = 0u;
  uint32_t dispatch_count = 0u;
  uint32_t resource_count = 0u;
  std::string output_directory = {};
  std::string error = {};
};

inline StatusPublication g_publication;

struct CaptureStatus {
  Phase phase = Phase::Idle;
  uint32_t command_count = 0u;
  uint32_t draw_count = 0u;
  uint32_t dispatch_count = 0u;
  uint32_t resource_count = 0u;
  std::string output_directory = {};
  std::string error = {};
};

using SettingsDumpFn = std::string (*)();
using CameraPoseFn = bool (*)(float out_pos[3], float out_fwd[3]);

namespace internal {
inline SettingsDumpFn g_settings_dump_fn = nullptr;
inline CameraPoseFn g_camera_pose_fn = nullptr;
}  // namespace internal

inline void SetSettingsDumpCallback(SettingsDumpFn callback) {
  internal::g_settings_dump_fn = callback;
}

inline void SetCameraPoseCallback(CameraPoseFn callback) {
  internal::g_camera_pose_fn = callback;
}

struct BlobKey {
  uint64_t hash = 0u;
  uint32_t size = 0u;

  bool operator==(const BlobKey& other) const {
    return hash == other.hash && size == other.size;
  }
};

struct BlobKeyHash {
  size_t operator()(const BlobKey& key) const {
    return static_cast<size_t>(key.hash ^ (static_cast<uint64_t>(key.size) * 0x9E3779B97F4A7C15ULL));
  }
};

struct BlobEntry {
  uint64_t offset = 0u;
  uint32_t size = 0u;
};

struct ResourceEntry {
  int32_t id = wrv_frame::kInvalidId;
  bool written_this_frame = false;
  bool initial_data_checked = false;
};

struct ShaderEntry {
  int32_t id = wrv_frame::kInvalidId;
  wrv_frame::ShaderStage stage = wrv_frame::ShaderStage::VS;
  std::vector<uint8_t> bytes = {};
};

struct CaptureSession {
  std::filesystem::path directory = {};
  std::filesystem::path shaders_directory = {};
  std::filesystem::path resources_directory = {};
  std::string game_name = "falcomengine-plus";

  std::ofstream commands_file = {};
  std::ofstream cb_data_file = {};
  std::ofstream dynamic_data_file = {};

  uint64_t cb_blob_bytes = 0u;
  uint64_t dynamic_blob_bytes = 0u;
  uint32_t command_count = 0u;
  uint32_t draw_count = 0u;
  uint32_t dispatch_count = 0u;

  uint32_t swapchain_w = 0u;
  uint32_t swapchain_h = 0u;
  uint32_t swapchain_fmt = 0u;
  int32_t backbuffer_res_id = wrv_frame::kInvalidId;

  std::unordered_map<ID3D11Resource*, ResourceEntry> resource_map = {};
  std::vector<wrv_frame::ResourceMeta> resources = {};

  std::unordered_map<uint64_t, int32_t> shader_map = {};
  std::vector<ShaderEntry> shaders = {};

  std::unordered_map<uint64_t, int32_t> input_layout_map = {};
  std::vector<std::vector<wrv_frame::InputElementRecord>> input_layouts = {};

  std::unordered_map<ID3D11View*, int32_t> view_map = {};
  std::vector<wrv_frame::ViewRecord> views = {};

  std::unordered_map<ID3D11SamplerState*, int32_t> sampler_map = {};
  std::vector<D3D11_SAMPLER_DESC> samplers = {};

  std::unordered_map<ID3D11BlendState*, int32_t> blend_state_map = {};
  std::vector<D3D11_BLEND_DESC> blend_states = {};

  std::unordered_map<ID3D11DepthStencilState*, int32_t> ds_state_map = {};
  std::vector<D3D11_DEPTH_STENCIL_DESC> ds_states = {};

  std::unordered_map<ID3D11RasterizerState*, int32_t> rs_state_map = {};
  std::vector<D3D11_RASTERIZER_DESC> rs_states = {};

  std::unordered_map<BlobKey, BlobEntry, BlobKeyHash> cb_dedup_map = {};
  std::unordered_map<BlobKey, BlobEntry, BlobKeyHash> dynamic_dedup_map = {};

  ID3D11Buffer* staging_buffer = nullptr;
  uint32_t staging_buffer_bytes = 0u;
  std::vector<uint8_t> scratch_bytes = {};
};

inline CaptureSession g_session;
inline std::atomic<uint32_t> g_phase{static_cast<uint32_t>(Phase::Idle)};
inline std::atomic<bool> g_requested{false};

struct SeqPublication {
  mutable std::shared_mutex mutex;
  std::string output_directory = {};
  std::string error = {};
};

inline SeqPublication g_seq_publication;

struct SeqState {
  std::atomic<uint32_t> phase{static_cast<uint32_t>(SeqPhase::Idle)};
  std::atomic<bool> requested{false};
  std::atomic<uint32_t> captured_count{0u};
  std::atomic<bool> capturing_now{false};

  bool active = false;
  uint32_t keyframe_index = 0u;
  std::filesystem::path root_dir = {};
  std::filesystem::path shared_dir = {};
  std::unordered_set<uint64_t> written_blobs = {};
  std::vector<std::pair<uint32_t, uint64_t>> current_blob_map = {};
  std::ofstream sequence_file = {};
  std::chrono::steady_clock::time_point last_capture_done_time = {};
  float last_pos[3] = {};
  float last_fwd[3] = {};
  bool last_pose_valid = false;
};

inline SeqState g_seq;

inline Phase CurrentPhase() {
  return static_cast<Phase>(g_phase.load(std::memory_order_relaxed));
}

inline void SetGameName(std::string_view name) {
  g_session.game_name.assign(name);
}

inline void RequestCapture() {
  g_requested.store(true, std::memory_order_relaxed);
}

inline void PublishSeqStatus(SeqPhase phase, uint32_t captured_count, std::string_view directory,
                             std::string_view error) {
  {
    const std::unique_lock lock(g_seq_publication.mutex);
    g_seq_publication.output_directory.assign(directory);
    g_seq_publication.error.assign(error);
  }
  g_seq.captured_count.store(captured_count, std::memory_order_relaxed);
  g_seq.phase.store(static_cast<uint32_t>(phase), std::memory_order_relaxed);
}

inline void RequestSequenceCapture() {
  g_seq.requested.store(true, std::memory_order_relaxed);
}

inline SeqStatus GetSequenceStatus() {
  SeqStatus status = {};
  status.phase = static_cast<SeqPhase>(g_seq.phase.load(std::memory_order_relaxed));
  status.captured_count = g_seq.captured_count.load(std::memory_order_relaxed);
  status.target_count = SEQ_FRAME_COUNT;
  status.capturing_now = g_seq.capturing_now.load(std::memory_order_relaxed);
  {
    const std::shared_lock lock(g_seq_publication.mutex);
    status.output_directory = g_seq_publication.output_directory;
    status.error = g_seq_publication.error;
  }
  return status;
}

inline void PublishStatus(Phase phase, uint32_t command_count, uint32_t draw_count, uint32_t dispatch_count,
                          uint32_t resource_count, std::string_view directory, std::string_view error) {
  {
    const std::unique_lock lock(g_publication.mutex);
    g_publication.command_count = command_count;
    g_publication.draw_count = draw_count;
    g_publication.dispatch_count = dispatch_count;
    g_publication.resource_count = resource_count;
    g_publication.output_directory.assign(directory);
    g_publication.error.assign(error);
  }
  g_phase.store(static_cast<uint32_t>(phase), std::memory_order_relaxed);
}

inline CaptureStatus GetStatus() {
  CaptureStatus status = {};
  status.phase = CurrentPhase();
  {
    const std::shared_lock lock(g_publication.mutex);
    status.command_count = g_publication.command_count;
    status.draw_count = g_publication.draw_count;
    status.dispatch_count = g_publication.dispatch_count;
    status.resource_count = g_publication.resource_count;
    status.output_directory = g_publication.output_directory;
    status.error = g_publication.error;
  }
  return status;
}

inline uint64_t ComputeFnv1a64(const void* data, size_t size) {
  uint64_t hash = 14695981039346656037ULL;
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < size; ++i) {
    hash ^= static_cast<uint64_t>(bytes[i]);
    hash *= 1099511628211ULL;
  }
  return hash;
}

inline bool ComputeSubresourceLayout(DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t* out_row_bytes,
                                     uint32_t* out_row_count) {
  const uint32_t w = std::max(1u, width);
  const uint32_t h = std::max(1u, height);
  uint32_t block_bytes = 0u;
  bool is_bc = false;

  switch (format) {
    case DXGI_FORMAT_BC1_TYPELESS:
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC4_TYPELESS:
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
      block_bytes = 8u;
      is_bc = true;
      break;
    case DXGI_FORMAT_BC2_TYPELESS:
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC5_TYPELESS:
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_TYPELESS:
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_TYPELESS:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
      block_bytes = 16u;
      is_bc = true;
      break;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
      block_bytes = 16u;
      break;
    case DXGI_FORMAT_R32G32B32_TYPELESS:
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_UINT:
    case DXGI_FORMAT_R32G32B32_SINT:
      block_bytes = 12u;
      break;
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
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
      block_bytes = 8u;
      break;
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
    case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SNORM:
    case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
    case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
      block_bytes = 4u;
      break;
    case DXGI_FORMAT_R8G8_TYPELESS:
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SNORM:
    case DXGI_FORMAT_R8G8_SINT:
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SNORM:
    case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_B5G6R5_UNORM:
    case DXGI_FORMAT_B5G5R5A1_UNORM:
    case DXGI_FORMAT_B4G4R4A4_UNORM:
      block_bytes = 2u;
      break;
    case DXGI_FORMAT_R8_TYPELESS:
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SNORM:
    case DXGI_FORMAT_R8_SINT:
    case DXGI_FORMAT_A8_UNORM:
      block_bytes = 1u;
      break;
    default:
      return false;
  }

  if (is_bc) {
    *out_row_bytes = std::max(1u, (w + 3u) / 4u) * block_bytes;
    *out_row_count = std::max(1u, (h + 3u) / 4u);
  } else {
    *out_row_bytes = w * block_bytes;
    *out_row_count = h;
  }
  return true;
}

inline void CloseSession() {
  if (g_session.commands_file.is_open()) {
    g_session.commands_file.close();
  }
  if (g_session.cb_data_file.is_open()) {
    g_session.cb_data_file.close();
  }
  if (g_session.dynamic_data_file.is_open()) {
    g_session.dynamic_data_file.close();
  }
  if (g_session.staging_buffer != nullptr) {
    g_session.staging_buffer->Release();
    g_session.staging_buffer = nullptr;
  }
  g_session.staging_buffer_bytes = 0u;
  g_session.resource_map.clear();
  g_session.resources.clear();
  g_session.shader_map.clear();
  g_session.shaders.clear();
  g_session.input_layout_map.clear();
  g_session.input_layouts.clear();
  g_session.view_map.clear();
  g_session.views.clear();
  g_session.sampler_map.clear();
  g_session.samplers.clear();
  g_session.blend_state_map.clear();
  g_session.blend_states.clear();
  g_session.ds_state_map.clear();
  g_session.ds_states.clear();
  g_session.rs_state_map.clear();
  g_session.rs_states.clear();
  g_session.cb_dedup_map.clear();
  g_session.dynamic_dedup_map.clear();
  g_session.scratch_bytes.clear();
  g_session.cb_blob_bytes = 0u;
  g_session.dynamic_blob_bytes = 0u;
  g_session.command_count = 0u;
  g_session.draw_count = 0u;
  g_session.dispatch_count = 0u;
  g_session.swapchain_w = 0u;
  g_session.swapchain_h = 0u;
  g_session.swapchain_fmt = 0u;
  g_session.backbuffer_res_id = wrv_frame::kInvalidId;
}

inline void OnInitPipeline(reshade::api::device* /*device*/, reshade::api::pipeline_layout /*layout*/,
                           uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects,
                           reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0u || subobjects == nullptr || subobject_count == 0u) return;

  bool has_shader = false;
  wrv_frame::ShaderStage stage = wrv_frame::ShaderStage::VS;
  std::vector<uint8_t> shader_bytes = {};
  bool has_input_layout = false;
  std::vector<wrv_frame::InputElementRecord> elements = {};

  for (uint32_t i = 0u; i < subobject_count; ++i) {
    const reshade::api::pipeline_subobject& sub = subobjects[i];
    if (sub.data == nullptr) continue;

    switch (sub.type) {
      case reshade::api::pipeline_subobject_type::vertex_shader:
        stage = wrv_frame::ShaderStage::VS;
        has_shader = true;
        break;
      case reshade::api::pipeline_subobject_type::pixel_shader:
        stage = wrv_frame::ShaderStage::PS;
        has_shader = true;
        break;
      case reshade::api::pipeline_subobject_type::geometry_shader:
        stage = wrv_frame::ShaderStage::GS;
        has_shader = true;
        break;
      case reshade::api::pipeline_subobject_type::compute_shader:
        stage = wrv_frame::ShaderStage::CS;
        has_shader = true;
        break;
      case reshade::api::pipeline_subobject_type::input_layout: {
        const auto* src_elements = static_cast<const reshade::api::input_element*>(sub.data);
        elements.reserve(sub.count);
        for (uint32_t e = 0u; e < sub.count; ++e) {
          const reshade::api::input_element& src = src_elements[e];
          wrv_frame::InputElementRecord rec = {};
          if (src.semantic != nullptr) {
            std::strncpy(rec.semantic, src.semantic, sizeof(rec.semantic) - 1u);
          }
          rec.semantic_index = src.semantic_index;
          rec.dxgi_format = static_cast<uint32_t>(src.format);
          rec.input_slot = src.buffer_binding;
          rec.aligned_byte_offset = src.offset;
          rec.input_slot_class = (src.instance_step_rate > 0u) ? D3D11_INPUT_PER_INSTANCE_DATA
                                                               : D3D11_INPUT_PER_VERTEX_DATA;
          rec.instance_data_step_rate = src.instance_step_rate;
          elements.push_back(rec);
        }
        has_input_layout = true;
        continue;
      }
      default:
        continue;
    }

    const auto* shader_desc = static_cast<const reshade::api::shader_desc*>(sub.data);
    if (shader_desc->code != nullptr && shader_desc->code_size > 0u) {
      const auto* code_bytes = static_cast<const uint8_t*>(shader_desc->code);
      shader_bytes.assign(code_bytes, code_bytes + shader_desc->code_size);
    } else {
      has_shader = false;
    }
  }

  if (!has_shader && !has_input_layout) return;

  const std::unique_lock lock(g_registry.mutex);
  if (has_shader) {
    g_registry.shader_blobs[pipeline.handle] = ShaderBlob{
        .stage = stage,
        .bytes = std::move(shader_bytes),
    };
  }
  if (has_input_layout) {
    g_registry.input_layouts[pipeline.handle] = std::move(elements);
  }
}

inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0u) return;
  const std::unique_lock lock(g_registry.mutex);
  g_registry.shader_blobs.erase(pipeline.handle);
  g_registry.input_layouts.erase(pipeline.handle);
}

inline bool EnsureStagingBuffer(ID3D11Device* device, uint32_t required_bytes) {
  if (g_session.staging_buffer != nullptr && g_session.staging_buffer_bytes >= required_bytes) {
    return true;
  }
  if (g_session.staging_buffer != nullptr) {
    g_session.staging_buffer->Release();
    g_session.staging_buffer = nullptr;
    g_session.staging_buffer_bytes = 0u;
  }
  const uint32_t alloc_bytes = std::max(required_bytes, 65536u);
  const D3D11_BUFFER_DESC desc = {
      .ByteWidth = alloc_bytes,
      .Usage = D3D11_USAGE_STAGING,
      .BindFlags = 0u,
      .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
      .MiscFlags = 0u,
      .StructureByteStride = 0u,
  };
  if (FAILED(device->CreateBuffer(&desc, nullptr, &g_session.staging_buffer))) {
    return false;
  }
  g_session.staging_buffer_bytes = alloc_bytes;
  return true;
}

inline bool CopyBufferRegionBytes(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Buffer* buffer, uint32_t offset,
                                  uint32_t byte_count, std::vector<uint8_t>* out_bytes) {
  if (buffer == nullptr || byte_count == 0u) return false;
  if (!EnsureStagingBuffer(device, byte_count)) return false;

  const D3D11_BOX src_box = {
      .left = offset,
      .top = 0u,
      .front = 0u,
      .right = offset + byte_count,
      .bottom = 1u,
      .back = 1u,
  };
  ctx->CopySubresourceRegion(g_session.staging_buffer, 0u, 0u, 0u, 0u, buffer, 0u, &src_box);

  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (FAILED(ctx->Map(g_session.staging_buffer, 0u, D3D11_MAP_READ, 0u, &mapped))) {
    return false;
  }
  out_bytes->resize(byte_count);
  std::memcpy(out_bytes->data(), mapped.pData, byte_count);
  ctx->Unmap(g_session.staging_buffer, 0u);
  return true;
}

inline void WriteTextureSubresources(std::ostream* out_file, ID3D11Device* device, ID3D11DeviceContext* ctx,
                                     ID3D11Resource* res, D3D11_RESOURCE_DIMENSION dim, uint64_t* out_data_bytes) {
  *out_data_bytes = 0u;
  if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE1D) {
    auto* tex = static_cast<ID3D11Texture1D*>(res);
    D3D11_TEXTURE1D_DESC desc = {};
    tex->GetDesc(&desc);
    D3D11_TEXTURE1D_DESC staging_desc = desc;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.BindFlags = 0u;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_desc.MiscFlags = 0u;
    ID3D11Texture1D* staging = nullptr;
    if (FAILED(device->CreateTexture1D(&staging_desc, nullptr, &staging))) return;
    ctx->CopyResource(staging, tex);
    for (uint32_t slice = 0u; slice < desc.ArraySize; ++slice) {
      for (uint32_t mip = 0u; mip < desc.MipLevels; ++mip) {
        const uint32_t sub = D3D11CalcSubresource(mip, slice, desc.MipLevels);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(ctx->Map(staging, sub, D3D11_MAP_READ, 0u, &mapped))) continue;
        uint32_t row_bytes = 0u;
        uint32_t row_count = 0u;
        const uint32_t mip_w = std::max(1u, desc.Width >> mip);
        if (!ComputeSubresourceLayout(desc.Format, mip_w, 1u, &row_bytes, &row_count)) {
          row_bytes = mapped.RowPitch;
        }
        const uint32_t copy_bytes = std::min(row_bytes, mapped.RowPitch);
        const wrv_frame::SubresourceChunkHeader header = {
            .subresource_index = sub,
            .row_pitch = copy_bytes,
            .slice_pitch = copy_bytes,
            .byte_size = copy_bytes,
        };
        out_file->write(reinterpret_cast<const char*>(&header), sizeof(header));
        out_file->write(static_cast<const char*>(mapped.pData), copy_bytes);
        *out_data_bytes += sizeof(header) + copy_bytes;
        ctx->Unmap(staging, sub);
      }
    }
    staging->Release();
  } else if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    auto* tex = static_cast<ID3D11Texture2D*>(res);
    D3D11_TEXTURE2D_DESC desc = {};
    tex->GetDesc(&desc);
    if (desc.SampleDesc.Count > 1u) return;
    D3D11_TEXTURE2D_DESC staging_desc = desc;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.BindFlags = 0u;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_desc.MiscFlags = 0u;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(device->CreateTexture2D(&staging_desc, nullptr, &staging))) return;
    ctx->CopyResource(staging, tex);
    for (uint32_t slice = 0u; slice < desc.ArraySize; ++slice) {
      for (uint32_t mip = 0u; mip < desc.MipLevels; ++mip) {
        const uint32_t sub = D3D11CalcSubresource(mip, slice, desc.MipLevels);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(ctx->Map(staging, sub, D3D11_MAP_READ, 0u, &mapped))) continue;
        uint32_t row_bytes = 0u;
        uint32_t row_count = 0u;
        const uint32_t mip_w = std::max(1u, desc.Width >> mip);
        const uint32_t mip_h = std::max(1u, desc.Height >> mip);
        if (!ComputeSubresourceLayout(desc.Format, mip_w, mip_h, &row_bytes, &row_count)) {
          row_bytes = mapped.RowPitch;
          row_count = mip_h;
        }
        const uint32_t copy_row = std::min(row_bytes, mapped.RowPitch);
        const uint32_t byte_size = copy_row * row_count;
        const wrv_frame::SubresourceChunkHeader header = {
            .subresource_index = sub,
            .row_pitch = copy_row,
            .slice_pitch = byte_size,
            .byte_size = byte_size,
        };
        out_file->write(reinterpret_cast<const char*>(&header), sizeof(header));
        const auto* src_rows = static_cast<const uint8_t*>(mapped.pData);
        for (uint32_t y = 0u; y < row_count; ++y) {
          out_file->write(reinterpret_cast<const char*>(src_rows + (static_cast<size_t>(y) * mapped.RowPitch)),
                          copy_row);
        }
        *out_data_bytes += sizeof(header) + byte_size;
        ctx->Unmap(staging, sub);
      }
    }
    staging->Release();
  } else if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE3D) {
    auto* tex = static_cast<ID3D11Texture3D*>(res);
    D3D11_TEXTURE3D_DESC desc = {};
    tex->GetDesc(&desc);
    D3D11_TEXTURE3D_DESC staging_desc = desc;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.BindFlags = 0u;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_desc.MiscFlags = 0u;
    ID3D11Texture3D* staging = nullptr;
    if (FAILED(device->CreateTexture3D(&staging_desc, nullptr, &staging))) return;
    ctx->CopyResource(staging, tex);
    for (uint32_t mip = 0u; mip < desc.MipLevels; ++mip) {
      const uint32_t sub = D3D11CalcSubresource(mip, 0u, desc.MipLevels);
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (FAILED(ctx->Map(staging, sub, D3D11_MAP_READ, 0u, &mapped))) continue;
      uint32_t row_bytes = 0u;
      uint32_t row_count = 0u;
      const uint32_t mip_w = std::max(1u, desc.Width >> mip);
      const uint32_t mip_h = std::max(1u, desc.Height >> mip);
      const uint32_t mip_d = std::max(1u, desc.Depth >> mip);
      if (!ComputeSubresourceLayout(desc.Format, mip_w, mip_h, &row_bytes, &row_count)) {
        row_bytes = mapped.RowPitch;
        row_count = mip_h;
      }
      const uint32_t copy_row = std::min(row_bytes, mapped.RowPitch);
      const uint32_t slice_pitch = copy_row * row_count;
      const uint32_t byte_size = slice_pitch * mip_d;
      const wrv_frame::SubresourceChunkHeader header = {
          .subresource_index = sub,
          .row_pitch = copy_row,
          .slice_pitch = slice_pitch,
          .byte_size = byte_size,
      };
      out_file->write(reinterpret_cast<const char*>(&header), sizeof(header));
      const auto* src_base = static_cast<const uint8_t*>(mapped.pData);
      for (uint32_t z = 0u; z < mip_d; ++z) {
        const uint8_t* src_slice = src_base + (static_cast<size_t>(z) * mapped.DepthPitch);
        for (uint32_t y = 0u; y < row_count; ++y) {
          out_file->write(reinterpret_cast<const char*>(src_slice + (static_cast<size_t>(y) * mapped.RowPitch)),
                          copy_row);
        }
      }
      *out_data_bytes += sizeof(header) + byte_size;
      ctx->Unmap(staging, sub);
    }
    staging->Release();
  }
}

inline int32_t RegisterResource(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Resource* res,
                                bool dump_initial_data, bool mark_written, bool is_backbuffer = false) {
  if (res == nullptr) return wrv_frame::kInvalidId;

  auto it = g_session.resource_map.find(res);
  if (it != g_session.resource_map.end()) {
    ResourceEntry& existing = it->second;
    if (is_backbuffer) {
      g_session.resources[static_cast<size_t>(existing.id)].is_backbuffer = 1u;
    }
    if (mark_written) {
      existing.written_this_frame = true;
    }
    return existing.id;
  }

  D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  res->GetType(&dim);

  const int32_t id = static_cast<int32_t>(g_session.resources.size());
  wrv_frame::ResourceMeta meta = {
      .id = static_cast<uint32_t>(id),
      .is_backbuffer = is_backbuffer ? 1u : 0u,
  };

  bool is_msaa = false;
  switch (dim) {
    case D3D11_RESOURCE_DIMENSION_BUFFER: {
      D3D11_BUFFER_DESC desc = {};
      static_cast<ID3D11Buffer*>(res)->GetDesc(&desc);
      meta.kind = static_cast<uint32_t>(wrv_frame::ResourceKind::Buffer);
      meta.width = desc.ByteWidth;
      meta.height = 1u;
      meta.depth_or_array = 1u;
      meta.mip_levels = 1u;
      meta.usage = static_cast<uint32_t>(desc.Usage);
      meta.bind_flags = desc.BindFlags;
      meta.cpu_access_flags = desc.CPUAccessFlags;
      meta.misc_flags = desc.MiscFlags;
      meta.byte_stride = desc.StructureByteStride;
      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE1D: {
      D3D11_TEXTURE1D_DESC desc = {};
      static_cast<ID3D11Texture1D*>(res)->GetDesc(&desc);
      meta.kind = static_cast<uint32_t>(wrv_frame::ResourceKind::Texture1D);
      meta.width = desc.Width;
      meta.height = 1u;
      meta.depth_or_array = desc.ArraySize;
      meta.mip_levels = desc.MipLevels;
      meta.dxgi_format = static_cast<uint32_t>(desc.Format);
      meta.sample_count = 1u;
      meta.usage = static_cast<uint32_t>(desc.Usage);
      meta.bind_flags = desc.BindFlags;
      meta.cpu_access_flags = desc.CPUAccessFlags;
      meta.misc_flags = desc.MiscFlags;
      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE2D: {
      D3D11_TEXTURE2D_DESC desc = {};
      static_cast<ID3D11Texture2D*>(res)->GetDesc(&desc);
      meta.kind = static_cast<uint32_t>(wrv_frame::ResourceKind::Texture2D);
      meta.width = desc.Width;
      meta.height = desc.Height;
      meta.depth_or_array = desc.ArraySize;
      meta.mip_levels = desc.MipLevels;
      meta.dxgi_format = static_cast<uint32_t>(desc.Format);
      meta.sample_count = desc.SampleDesc.Count;
      meta.sample_quality = desc.SampleDesc.Quality;
      meta.usage = static_cast<uint32_t>(desc.Usage);
      meta.bind_flags = desc.BindFlags;
      meta.cpu_access_flags = desc.CPUAccessFlags;
      meta.misc_flags = desc.MiscFlags;
      is_msaa = (desc.SampleDesc.Count > 1u);
      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE3D: {
      D3D11_TEXTURE3D_DESC desc = {};
      static_cast<ID3D11Texture3D*>(res)->GetDesc(&desc);
      meta.kind = static_cast<uint32_t>(wrv_frame::ResourceKind::Texture3D);
      meta.width = desc.Width;
      meta.height = desc.Height;
      meta.depth_or_array = desc.Depth;
      meta.mip_levels = desc.MipLevels;
      meta.dxgi_format = static_cast<uint32_t>(desc.Format);
      meta.sample_count = 1u;
      meta.usage = static_cast<uint32_t>(desc.Usage);
      meta.bind_flags = desc.BindFlags;
      meta.cpu_access_flags = desc.CPUAccessFlags;
      meta.misc_flags = desc.MiscFlags;
      break;
    }
    default:
      return wrv_frame::kInvalidId;
  }

  const bool should_dump = dump_initial_data && !mark_written && !is_msaa && device != nullptr && ctx != nullptr;
  if (should_dump) {
    if (g_seq.active) {
      const void* payload_ptr = nullptr;
      size_t payload_size = 0u;
      std::string tex_bytes;
      if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
        if (CopyBufferRegionBytes(device, ctx, static_cast<ID3D11Buffer*>(res), 0u, meta.width,
                                  &g_session.scratch_bytes)) {
          payload_ptr = g_session.scratch_bytes.data();
          payload_size = g_session.scratch_bytes.size();
        }
      } else {
        std::ostringstream oss(std::ios::binary);
        uint64_t written = 0u;
        WriteTextureSubresources(&oss, device, ctx, res, dim, &written);
        if (written > 0u) {
          tex_bytes = oss.str();
          payload_ptr = tex_bytes.data();
          payload_size = tex_bytes.size();
        }
      }

      if (payload_ptr != nullptr && payload_size > 0u) {
        const uint64_t blob_hash = ComputeFnv1a64(payload_ptr, payload_size);
        if (g_seq.written_blobs.insert(blob_hash).second) {
          const std::filesystem::path blob_path = g_seq.shared_dir / std::format("blob_{:016x}.bin", blob_hash);
          if (!std::filesystem::exists(blob_path)) {
            std::ofstream blob_file(blob_path, std::ios::binary | std::ios::trunc);
            if (blob_file.is_open()) {
              blob_file.write(static_cast<const char*>(payload_ptr), static_cast<std::streamsize>(payload_size));
            }
          }
        }
        g_seq.current_blob_map.emplace_back(static_cast<uint32_t>(id), blob_hash);
        meta.data_bytes = payload_size;
        meta.has_initial_data = 1u;
      }
    } else {
      const std::filesystem::path file_path = g_session.resources_directory / std::format("res_{}.bin", id);
      std::ofstream out_file(file_path, std::ios::binary | std::ios::trunc);
      if (out_file.is_open()) {
        if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
          if (CopyBufferRegionBytes(device, ctx, static_cast<ID3D11Buffer*>(res), 0u, meta.width,
                                    &g_session.scratch_bytes)) {
            out_file.write(reinterpret_cast<const char*>(g_session.scratch_bytes.data()),
                           static_cast<std::streamsize>(g_session.scratch_bytes.size()));
            meta.data_bytes = g_session.scratch_bytes.size();
            meta.has_initial_data = 1u;
          }
        } else {
          uint64_t written = 0u;
          WriteTextureSubresources(&out_file, device, ctx, res, dim, &written);
          if (written > 0u) {
            meta.data_bytes = written;
            meta.has_initial_data = 1u;
          }
        }
      }
    }
  }

  g_session.resources.push_back(meta);
  g_session.resource_map.emplace(res, ResourceEntry{
                                          .id = id,
                                          .written_this_frame = mark_written,
                                          .initial_data_checked = true,
                                      });
  return id;
}

inline int32_t RegisterView(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11View* view,
                            wrv_frame::ViewKind kind, bool dump_initial_data, bool mark_written) {
  if (view == nullptr) return wrv_frame::kInvalidId;
  if (const auto it = g_session.view_map.find(view); it != g_session.view_map.end()) {
    const int32_t view_id = it->second;
    if (mark_written) {
      ID3D11Resource* res = nullptr;
      view->GetResource(&res);
      if (res != nullptr) {
        RegisterResource(device, ctx, res, false, true);
        res->Release();
      }
    }
    return view_id;
  }

  ID3D11Resource* res = nullptr;
  view->GetResource(&res);
  const int32_t res_id = RegisterResource(device, ctx, res, dump_initial_data, mark_written);
  if (res != nullptr) {
    res->Release();
  }

  wrv_frame::ViewRecord record = {
      .id = static_cast<uint32_t>(g_session.views.size()),
      .kind = static_cast<uint32_t>(kind),
      .resource_id = res_id,
      .reserved = 0u,
  };
  std::memset(record.desc.raw, 0, sizeof(record.desc.raw));

  switch (kind) {
    case wrv_frame::ViewKind::SRV:
      static_cast<ID3D11ShaderResourceView*>(view)->GetDesc(&record.desc.srv);
      break;
    case wrv_frame::ViewKind::RTV:
      static_cast<ID3D11RenderTargetView*>(view)->GetDesc(&record.desc.rtv);
      break;
    case wrv_frame::ViewKind::DSV:
      static_cast<ID3D11DepthStencilView*>(view)->GetDesc(&record.desc.dsv);
      break;
    case wrv_frame::ViewKind::UAV:
      static_cast<ID3D11UnorderedAccessView*>(view)->GetDesc(&record.desc.uav);
      break;
  }

  const int32_t view_id = static_cast<int32_t>(record.id);
  g_session.views.push_back(record);
  g_session.view_map.emplace(view, view_id);
  return view_id;
}

inline int32_t RegisterShader(ID3D11DeviceChild* shader) {
  if (shader == nullptr) return wrv_frame::kInvalidId;
  const uint64_t handle = reinterpret_cast<uintptr_t>(shader);
  if (const auto it = g_session.shader_map.find(handle); it != g_session.shader_map.end()) {
    return it->second;
  }

  wrv_frame::ShaderStage stage = wrv_frame::ShaderStage::VS;
  std::vector<uint8_t> bytes = {};
  {
    const std::shared_lock lock(g_registry.mutex);
    const auto it = g_registry.shader_blobs.find(handle);
    if (it == g_registry.shader_blobs.end()) {
      return wrv_frame::kInvalidId;
    }
    stage = it->second.stage;
    bytes = it->second.bytes;
  }

  const int32_t id = static_cast<int32_t>(g_session.shaders.size());
  g_session.shaders.push_back(ShaderEntry{
      .id = id,
      .stage = stage,
      .bytes = std::move(bytes),
  });
  g_session.shader_map.emplace(handle, id);
  return id;
}

inline bool IsRegisteredShader(const void* shader) {
  if (shader == nullptr) return false;
  const uint64_t handle = reinterpret_cast<uintptr_t>(shader);
  const std::shared_lock lock(g_registry.mutex);
  return g_registry.shader_blobs.contains(handle);
}

inline int32_t RegisterInputLayout(ID3D11InputLayout* layout) {
  if (layout == nullptr) return wrv_frame::kInvalidId;
  const uint64_t handle = reinterpret_cast<uintptr_t>(layout);
  if (const auto it = g_session.input_layout_map.find(handle); it != g_session.input_layout_map.end()) {
    return it->second;
  }

  std::vector<wrv_frame::InputElementRecord> elems = {};
  {
    const std::shared_lock lock(g_registry.mutex);
    const auto it = g_registry.input_layouts.find(handle);
    if (it == g_registry.input_layouts.end()) {
      return wrv_frame::kInvalidId;
    }
    elems = it->second;
  }

  const int32_t id = static_cast<int32_t>(g_session.input_layouts.size());
  g_session.input_layouts.push_back(std::move(elems));
  g_session.input_layout_map.emplace(handle, id);
  return id;
}

inline int32_t RegisterSampler(ID3D11SamplerState* sampler) {
  if (sampler == nullptr) return wrv_frame::kInvalidId;
  if (const auto it = g_session.sampler_map.find(sampler); it != g_session.sampler_map.end()) {
    return it->second;
  }
  D3D11_SAMPLER_DESC desc = {};
  sampler->GetDesc(&desc);
  const int32_t id = static_cast<int32_t>(g_session.samplers.size());
  g_session.samplers.push_back(desc);
  g_session.sampler_map.emplace(sampler, id);
  return id;
}

inline int32_t RegisterBlendState(ID3D11BlendState* state) {
  if (state == nullptr) return wrv_frame::kInvalidId;
  if (const auto it = g_session.blend_state_map.find(state); it != g_session.blend_state_map.end()) {
    return it->second;
  }
  D3D11_BLEND_DESC desc = {};
  state->GetDesc(&desc);
  const int32_t id = static_cast<int32_t>(g_session.blend_states.size());
  g_session.blend_states.push_back(desc);
  g_session.blend_state_map.emplace(state, id);
  return id;
}

inline int32_t RegisterDepthStencilState(ID3D11DepthStencilState* state) {
  if (state == nullptr) return wrv_frame::kInvalidId;
  if (const auto it = g_session.ds_state_map.find(state); it != g_session.ds_state_map.end()) {
    return it->second;
  }
  D3D11_DEPTH_STENCIL_DESC desc = {};
  state->GetDesc(&desc);
  const int32_t id = static_cast<int32_t>(g_session.ds_states.size());
  g_session.ds_states.push_back(desc);
  g_session.ds_state_map.emplace(state, id);
  return id;
}

inline int32_t RegisterRasterizerState(ID3D11RasterizerState* state) {
  if (state == nullptr) return wrv_frame::kInvalidId;
  if (const auto it = g_session.rs_state_map.find(state); it != g_session.rs_state_map.end()) {
    return it->second;
  }
  D3D11_RASTERIZER_DESC desc = {};
  state->GetDesc(&desc);
  const int32_t id = static_cast<int32_t>(g_session.rs_states.size());
  g_session.rs_states.push_back(desc);
  g_session.rs_state_map.emplace(state, id);
  return id;
}

inline BlobEntry AppendDedupBlob(const std::vector<uint8_t>& bytes, std::ofstream* out_file, uint64_t* out_cursor,
                                 std::unordered_map<BlobKey, BlobEntry, BlobKeyHash>* dedup_map) {
  const uint32_t size = static_cast<uint32_t>(bytes.size());
  if (size == 0u) return {};
  const BlobKey key = {
      .hash = ComputeFnv1a64(bytes.data(), bytes.size()),
      .size = size,
  };
  if (const auto it = dedup_map->find(key); it != dedup_map->end()) {
    return it->second;
  }
  const BlobEntry entry = {
      .offset = *out_cursor,
      .size = size,
  };
  out_file->write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  *out_cursor += size;
  dedup_map->emplace(key, entry);
  return entry;
}

inline wrv_frame::CbBinding SnapshotConstantBuffer(ID3D11Device* device, ID3D11DeviceContext* ctx,
                                                   ID3D11Buffer* buffer, uint32_t first_constant,
                                                   uint32_t num_constants) {
  if (buffer == nullptr) return {};
  D3D11_BUFFER_DESC desc = {};
  buffer->GetDesc(&desc);
  uint32_t offset = first_constant * 16u;
  if (offset >= desc.ByteWidth) {
    offset = 0u;
  }
  uint32_t byte_count = desc.ByteWidth - offset;
  if (num_constants > 0u) {
    byte_count = std::min(byte_count, num_constants * 16u);
  }
  if (byte_count == 0u) return {};
  if (!CopyBufferRegionBytes(device, ctx, buffer, offset, byte_count, &g_session.scratch_bytes)) {
    return {};
  }
  const BlobEntry entry = AppendDedupBlob(g_session.scratch_bytes, &g_session.cb_data_file, &g_session.cb_blob_bytes,
                                          &g_session.cb_dedup_map);
  return wrv_frame::CbBinding{
      .data_offset = entry.offset,
      .data_size = entry.size,
      .first_constant = first_constant,
      .num_constants = num_constants,
      .valid = (entry.size > 0u) ? 1u : 0u,
  };
}

inline void WriteCommand(wrv_frame::CommandKind kind, const void* payload, uint32_t payload_bytes) {
  const wrv_frame::CommandHeader header = {
      .kind = static_cast<uint32_t>(kind),
      .payload_bytes = payload_bytes,
  };
  g_session.commands_file.write(reinterpret_cast<const char*>(&header), sizeof(header));
  g_session.commands_file.write(static_cast<const char*>(payload), payload_bytes);
  ++g_session.command_count;
}

inline bool OnClearRtv(reshade::api::command_list* cmd_list, reshade::api::resource_view rtv, const float color[4],
                       uint32_t /*rect_count*/, const reshade::api::rect* /*rects*/) {
  if (CurrentPhase() != Phase::Capturing) return false;
  if (cmd_list == nullptr || rtv.handle == 0u) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (ctx == nullptr) return false;
  ID3D11Device* device = nullptr;
  ctx->GetDevice(&device);
  if (device == nullptr) return false;

  auto* d3d_rtv = reinterpret_cast<ID3D11RenderTargetView*>(rtv.handle);
  wrv_frame::CmdClearRtv cmd = {
      .rtv_id = RegisterView(device, ctx, d3d_rtv, wrv_frame::ViewKind::RTV, false, true),
  };
  if (color != nullptr) {
    cmd.color[0] = color[0];
    cmd.color[1] = color[1];
    cmd.color[2] = color[2];
    cmd.color[3] = color[3];
  }
  WriteCommand(wrv_frame::CommandKind::ClearRtv, &cmd, sizeof(cmd));
  device->Release();
  return false;
}

inline bool OnClearDsv(reshade::api::command_list* cmd_list, reshade::api::resource_view dsv, const float* depth,
                       const uint8_t* stencil, uint32_t /*rect_count*/, const reshade::api::rect* /*rects*/) {
  if (CurrentPhase() != Phase::Capturing) return false;
  if (cmd_list == nullptr || dsv.handle == 0u) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (ctx == nullptr) return false;
  ID3D11Device* device = nullptr;
  ctx->GetDevice(&device);
  if (device == nullptr) return false;

  auto* d3d_dsv = reinterpret_cast<ID3D11DepthStencilView*>(dsv.handle);
  uint32_t flags = 0u;
  if (depth != nullptr) {
    flags |= D3D11_CLEAR_DEPTH;
  }
  if (stencil != nullptr) {
    flags |= D3D11_CLEAR_STENCIL;
  }
  const wrv_frame::CmdClearDsv cmd = {
      .dsv_id = RegisterView(device, ctx, d3d_dsv, wrv_frame::ViewKind::DSV, false, true),
      .clear_flags = flags,
      .depth = (depth != nullptr) ? *depth : 0.f,
      .stencil = (stencil != nullptr) ? static_cast<uint32_t>(*stencil) : 0u,
  };
  WriteCommand(wrv_frame::CommandKind::ClearDsv, &cmd, sizeof(cmd));
  device->Release();
  return false;
}

inline bool OnCopyResource(reshade::api::command_list* cmd_list, reshade::api::resource source,
                           reshade::api::resource dest) {
  if (CurrentPhase() != Phase::Capturing) return false;
  if (cmd_list == nullptr || source.handle == 0u || dest.handle == 0u) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (ctx == nullptr) return false;
  ID3D11Device* device = nullptr;
  ctx->GetDevice(&device);
  if (device == nullptr) return false;

  const wrv_frame::CmdCopyResource cmd = {
      .src_resource_id = RegisterResource(device, ctx, reinterpret_cast<ID3D11Resource*>(source.handle), true, false),
      .dst_resource_id = RegisterResource(device, ctx, reinterpret_cast<ID3D11Resource*>(dest.handle), false, true),
  };
  WriteCommand(wrv_frame::CommandKind::CopyResource, &cmd, sizeof(cmd));
  device->Release();
  return false;
}

inline void RecordDraw(reshade::api::command_list* cmd_list, wrv_frame::DrawKind draw_kind, uint32_t count,
                       uint32_t instance_count, uint32_t first, int32_t vertex_offset, uint32_t first_instance) {
  if (cmd_list == nullptr) return;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (ctx == nullptr) return;

  ID3D11VertexShader* vs = nullptr;
  ID3D11PixelShader* ps = nullptr;
  ID3D11GeometryShader* gs = nullptr;
  ctx->VSGetShader(&vs, nullptr, nullptr);
  ctx->PSGetShader(&ps, nullptr, nullptr);
  ctx->GSGetShader(&gs, nullptr, nullptr);

  const bool vs_known = IsRegisteredShader(vs);
  const bool ps_ok = (ps == nullptr) || IsRegisteredShader(ps);
  if (!vs_known || !ps_ok) {
    if (vs != nullptr) vs->Release();
    if (ps != nullptr) ps->Release();
    if (gs != nullptr) gs->Release();
    return;
  }

  ID3D11Device* device = nullptr;
  ctx->GetDevice(&device);
  if (device == nullptr) {
    if (vs != nullptr) vs->Release();
    if (ps != nullptr) ps->Release();
    if (gs != nullptr) gs->Release();
    return;
  }

  wrv_frame::CmdDraw cmd = {};
  cmd.draw_index = g_session.draw_count;
  cmd.draw_kind = static_cast<uint32_t>(draw_kind);
  cmd.count = count;
  cmd.instance_count = instance_count;
  cmd.first = first;
  cmd.vertex_offset = vertex_offset;
  cmd.first_instance = first_instance;
  cmd.input_layout_id = wrv_frame::kInvalidId;
  cmd.ib_resource_id = wrv_frame::kInvalidId;
  cmd.vs_id = RegisterShader(vs);
  cmd.ps_id = RegisterShader(ps);
  cmd.gs_id = IsRegisteredShader(gs) ? RegisterShader(gs) : wrv_frame::kInvalidId;
  cmd.dsv_id = wrv_frame::kInvalidId;
  std::fill(std::begin(cmd.rtvs), std::end(cmd.rtvs), wrv_frame::kInvalidId);
  std::fill(std::begin(cmd.vs_srvs), std::end(cmd.vs_srvs), wrv_frame::kInvalidId);
  std::fill(std::begin(cmd.ps_srvs), std::end(cmd.ps_srvs), wrv_frame::kInvalidId);
  std::fill(std::begin(cmd.vs_samplers), std::end(cmd.vs_samplers), wrv_frame::kInvalidId);
  std::fill(std::begin(cmd.ps_samplers), std::end(cmd.ps_samplers), wrv_frame::kInvalidId);
  for (uint32_t i = 0u; i < wrv_frame::kMaxVbs; ++i) {
    cmd.vbs[i].resource_id = wrv_frame::kInvalidId;
  }

  D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  ctx->IAGetPrimitiveTopology(&topology);
  cmd.topology = static_cast<uint32_t>(topology);

  ID3D11InputLayout* input_layout = nullptr;
  ctx->IAGetInputLayout(&input_layout);
  if (input_layout != nullptr) {
    cmd.input_layout_id = RegisterInputLayout(input_layout);
    input_layout->Release();
  }

  ID3D11Buffer* ib = nullptr;
  DXGI_FORMAT ib_format = DXGI_FORMAT_UNKNOWN;
  UINT ib_offset = 0u;
  ctx->IAGetIndexBuffer(&ib, &ib_format, &ib_offset);
  if (ib != nullptr) {
    cmd.ib_resource_id = RegisterResource(device, ctx, ib, true, false);
    cmd.ib_format = static_cast<uint32_t>(ib_format);
    cmd.ib_offset = ib_offset;
    D3D11_BUFFER_DESC ib_desc = {};
    ib->GetDesc(&ib_desc);
    if (ib_desc.Usage == D3D11_USAGE_DYNAMIC && ib_desc.ByteWidth <= MAX_DYNAMIC_SNAPSHOT_BYTES) {
      if (CopyBufferRegionBytes(device, ctx, ib, 0u, ib_desc.ByteWidth, &g_session.scratch_bytes)) {
        const BlobEntry entry = AppendDedupBlob(g_session.scratch_bytes, &g_session.dynamic_data_file,
                                                &g_session.dynamic_blob_bytes, &g_session.dynamic_dedup_map);
        cmd.ib_dyn_offset = entry.offset;
        cmd.ib_dyn_size = entry.size;
      }
    }
    ib->Release();
  }

  ID3D11Buffer* vbs[wrv_frame::kMaxVbs] = {};
  UINT vb_strides[wrv_frame::kMaxVbs] = {};
  UINT vb_offsets[wrv_frame::kMaxVbs] = {};
  ctx->IAGetVertexBuffers(0u, wrv_frame::kMaxVbs, vbs, vb_strides, vb_offsets);
  uint32_t vb_count = 0u;
  for (uint32_t i = 0u; i < wrv_frame::kMaxVbs; ++i) {
    if (vbs[i] == nullptr) continue;
    vb_count = i + 1u;
    cmd.vbs[i].resource_id = RegisterResource(device, ctx, vbs[i], true, false);
    cmd.vbs[i].stride = vb_strides[i];
    cmd.vbs[i].offset = vb_offsets[i];
    D3D11_BUFFER_DESC vb_desc = {};
    vbs[i]->GetDesc(&vb_desc);
    if (vb_desc.Usage == D3D11_USAGE_DYNAMIC && vb_desc.ByteWidth <= MAX_DYNAMIC_SNAPSHOT_BYTES) {
      if (CopyBufferRegionBytes(device, ctx, vbs[i], 0u, vb_desc.ByteWidth, &g_session.scratch_bytes)) {
        const BlobEntry entry = AppendDedupBlob(g_session.scratch_bytes, &g_session.dynamic_data_file,
                                                &g_session.dynamic_blob_bytes, &g_session.dynamic_dedup_map);
        cmd.vbs[i].dyn_offset = entry.offset;
        cmd.vbs[i].dyn_size = entry.size;
      }
    }
    vbs[i]->Release();
  }
  cmd.vb_count = vb_count;

  ID3D11RenderTargetView* rtvs[wrv_frame::kMaxRtvs] = {};
  ID3D11DepthStencilView* dsv = nullptr;
  ctx->OMGetRenderTargets(wrv_frame::kMaxRtvs, rtvs, &dsv);
  uint32_t rtv_count = 0u;
  for (uint32_t i = 0u; i < wrv_frame::kMaxRtvs; ++i) {
    if (rtvs[i] == nullptr) continue;
    rtv_count = i + 1u;
    cmd.rtvs[i] = RegisterView(device, ctx, rtvs[i], wrv_frame::ViewKind::RTV, false, true);
    rtvs[i]->Release();
  }
  cmd.rtv_count = rtv_count;
  if (dsv != nullptr) {
    cmd.dsv_id = RegisterView(device, ctx, dsv, wrv_frame::ViewKind::DSV, false, true);
    dsv->Release();
  }

  ID3D11BlendState* blend_state = nullptr;
  UINT sample_mask = 0xFFFFFFFFu;
  ctx->OMGetBlendState(&blend_state, cmd.blend_factor, &sample_mask);
  cmd.blend_state_id = RegisterBlendState(blend_state);
  cmd.sample_mask = sample_mask;
  if (blend_state != nullptr) blend_state->Release();

  ID3D11DepthStencilState* ds_state = nullptr;
  UINT stencil_ref = 0u;
  ctx->OMGetDepthStencilState(&ds_state, &stencil_ref);
  cmd.ds_state_id = RegisterDepthStencilState(ds_state);
  cmd.stencil_ref = stencil_ref;
  if (ds_state != nullptr) ds_state->Release();

  ID3D11RasterizerState* rs_state = nullptr;
  ctx->RSGetState(&rs_state);
  cmd.rs_state_id = RegisterRasterizerState(rs_state);
  if (rs_state != nullptr) rs_state->Release();

  UINT vp_count = wrv_frame::kMaxViewports;
  ctx->RSGetViewports(&vp_count, cmd.viewports);
  cmd.viewport_count = vp_count;

  UINT sc_count = wrv_frame::kMaxScissors;
  ctx->RSGetScissorRects(&sc_count, cmd.scissors);
  cmd.scissor_count = sc_count;

  ID3D11DeviceContext1* ctx1 = nullptr;
  const bool has_ctx1 = SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)));

  ID3D11Buffer* vs_cbs[wrv_frame::kMaxCbs] = {};
  UINT vs_first[wrv_frame::kMaxCbs] = {};
  UINT vs_num[wrv_frame::kMaxCbs] = {};
  ID3D11Buffer* ps_cbs[wrv_frame::kMaxCbs] = {};
  UINT ps_first[wrv_frame::kMaxCbs] = {};
  UINT ps_num[wrv_frame::kMaxCbs] = {};
  ID3D11Buffer* gs_cbs[wrv_frame::kMaxCbs] = {};
  UINT gs_first[wrv_frame::kMaxCbs] = {};
  UINT gs_num[wrv_frame::kMaxCbs] = {};

  if (has_ctx1) {
    ctx1->VSGetConstantBuffers1(0u, wrv_frame::kMaxCbs, vs_cbs, vs_first, vs_num);
    ctx1->PSGetConstantBuffers1(0u, wrv_frame::kMaxCbs, ps_cbs, ps_first, ps_num);
    if (gs != nullptr) {
      ctx1->GSGetConstantBuffers1(0u, wrv_frame::kMaxCbs, gs_cbs, gs_first, gs_num);
    }
    ctx1->Release();
  } else {
    ctx->VSGetConstantBuffers(0u, wrv_frame::kMaxCbs, vs_cbs);
    ctx->PSGetConstantBuffers(0u, wrv_frame::kMaxCbs, ps_cbs);
    if (gs != nullptr) {
      ctx->GSGetConstantBuffers(0u, wrv_frame::kMaxCbs, gs_cbs);
    }
  }

  for (uint32_t i = 0u; i < wrv_frame::kMaxCbs; ++i) {
    if (vs_cbs[i] != nullptr) {
      cmd.vs_cbs[i] = SnapshotConstantBuffer(device, ctx, vs_cbs[i], vs_first[i], vs_num[i]);
      vs_cbs[i]->Release();
    }
    if (ps_cbs[i] != nullptr) {
      cmd.ps_cbs[i] = SnapshotConstantBuffer(device, ctx, ps_cbs[i], ps_first[i], ps_num[i]);
      ps_cbs[i]->Release();
    }
    if (gs_cbs[i] != nullptr) {
      cmd.gs_cbs[i] = SnapshotConstantBuffer(device, ctx, gs_cbs[i], gs_first[i], gs_num[i]);
      gs_cbs[i]->Release();
    }
  }

  ID3D11ShaderResourceView* vs_srvs[wrv_frame::kMaxSrvs] = {};
  ID3D11ShaderResourceView* ps_srvs[wrv_frame::kMaxSrvs] = {};
  ctx->VSGetShaderResources(0u, wrv_frame::kMaxSrvs, vs_srvs);
  ctx->PSGetShaderResources(0u, wrv_frame::kMaxSrvs, ps_srvs);
  for (uint32_t i = 0u; i < wrv_frame::kMaxSrvs; ++i) {
    if (vs_srvs[i] != nullptr) {
      cmd.vs_srvs[i] = RegisterView(device, ctx, vs_srvs[i], wrv_frame::ViewKind::SRV, true, false);
      vs_srvs[i]->Release();
    }
    if (ps_srvs[i] != nullptr) {
      cmd.ps_srvs[i] = RegisterView(device, ctx, ps_srvs[i], wrv_frame::ViewKind::SRV, true, false);
      ps_srvs[i]->Release();
    }
  }

  ID3D11SamplerState* vs_samplers[wrv_frame::kMaxSamplers] = {};
  ID3D11SamplerState* ps_samplers[wrv_frame::kMaxSamplers] = {};
  ctx->VSGetSamplers(0u, wrv_frame::kMaxSamplers, vs_samplers);
  ctx->PSGetSamplers(0u, wrv_frame::kMaxSamplers, ps_samplers);
  for (uint32_t i = 0u; i < wrv_frame::kMaxSamplers; ++i) {
    if (vs_samplers[i] != nullptr) {
      cmd.vs_samplers[i] = RegisterSampler(vs_samplers[i]);
      vs_samplers[i]->Release();
    }
    if (ps_samplers[i] != nullptr) {
      cmd.ps_samplers[i] = RegisterSampler(ps_samplers[i]);
      ps_samplers[i]->Release();
    }
  }

  WriteCommand(wrv_frame::CommandKind::Draw, &cmd, sizeof(cmd));
  ++g_session.draw_count;

  device->Release();
  if (vs != nullptr) vs->Release();
  if (ps != nullptr) ps->Release();
  if (gs != nullptr) gs->Release();
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                   uint32_t first_vertex, uint32_t first_instance) {
  if (CurrentPhase() != Phase::Capturing) return false;
  const wrv_frame::DrawKind kind = (instance_count > 1u || first_instance > 0u) ? wrv_frame::DrawKind::DrawInstanced
                                                                                  : wrv_frame::DrawKind::Draw;
  RecordDraw(cmd_list, kind, vertex_count, instance_count, first_vertex, 0, first_instance);
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  if (CurrentPhase() != Phase::Capturing) return false;
  const wrv_frame::DrawKind kind = (instance_count > 1u || first_instance > 0u)
                                       ? wrv_frame::DrawKind::DrawIndexedInstanced
                                       : wrv_frame::DrawKind::DrawIndexed;
  RecordDraw(cmd_list, kind, index_count, instance_count, first_index, vertex_offset, first_instance);
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource buffer, uint64_t offset, uint32_t draw_count,
                                     uint32_t /*stride*/) {
  if (CurrentPhase() != Phase::Capturing) return false;
  if (draw_count != 1u || cmd_list == nullptr || buffer.handle == 0u) return false;
  if (type != reshade::api::indirect_command::draw && type != reshade::api::indirect_command::draw_indexed) {
    return false;
  }

  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (ctx == nullptr) return false;
  ID3D11Device* device = nullptr;
  ctx->GetDevice(&device);
  if (device == nullptr) return false;

  const uint32_t arg_bytes = (type == reshade::api::indirect_command::draw_indexed) ? 20u : 16u;
  auto* d3d_buf = reinterpret_cast<ID3D11Buffer*>(buffer.handle);
  std::vector<uint8_t> args_raw = {};
  if (CopyBufferRegionBytes(device, ctx, d3d_buf, static_cast<uint32_t>(offset), arg_bytes, &args_raw)) {
    uint32_t args[5] = {};
    std::memcpy(args, args_raw.data(), arg_bytes);
    if (type == reshade::api::indirect_command::draw_indexed) {
      RecordDraw(cmd_list, wrv_frame::DrawKind::DrawIndexedInstanced, args[0], args[1], args[2],
                 static_cast<int32_t>(args[3]), args[4]);
    } else {
      RecordDraw(cmd_list, wrv_frame::DrawKind::DrawInstanced, args[0], args[1], args[2], 0, args[3]);
    }
  }
  device->Release();
  return false;
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t group_count_x, uint32_t group_count_y,
                       uint32_t group_count_z) {
  if (CurrentPhase() != Phase::Capturing) return false;
  if (cmd_list == nullptr) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (ctx == nullptr) return false;

  ID3D11ComputeShader* cs = nullptr;
  ctx->CSGetShader(&cs, nullptr, nullptr);
  if (!IsRegisteredShader(cs)) {
    if (cs != nullptr) cs->Release();
    return false;
  }

  ID3D11Device* device = nullptr;
  ctx->GetDevice(&device);
  if (device == nullptr) {
    cs->Release();
    return false;
  }

  wrv_frame::CmdDispatch cmd = {};
  cmd.dispatch_index = g_session.dispatch_count;
  cmd.cs_id = RegisterShader(cs);
  cmd.gx = group_count_x;
  cmd.gy = group_count_y;
  cmd.gz = group_count_z;
  std::fill(std::begin(cmd.cs_srvs), std::end(cmd.cs_srvs), wrv_frame::kInvalidId);
  std::fill(std::begin(cmd.cs_uavs), std::end(cmd.cs_uavs), wrv_frame::kInvalidId);
  std::fill(std::begin(cmd.cs_samplers), std::end(cmd.cs_samplers), wrv_frame::kInvalidId);

  ID3D11DeviceContext1* ctx1 = nullptr;
  const bool has_ctx1 = SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)));
  ID3D11Buffer* cs_cbs[wrv_frame::kMaxCbs] = {};
  UINT cs_first[wrv_frame::kMaxCbs] = {};
  UINT cs_num[wrv_frame::kMaxCbs] = {};
  if (has_ctx1) {
    ctx1->CSGetConstantBuffers1(0u, wrv_frame::kMaxCbs, cs_cbs, cs_first, cs_num);
    ctx1->Release();
  } else {
    ctx->CSGetConstantBuffers(0u, wrv_frame::kMaxCbs, cs_cbs);
  }
  for (uint32_t i = 0u; i < wrv_frame::kMaxCbs; ++i) {
    if (cs_cbs[i] != nullptr) {
      cmd.cs_cbs[i] = SnapshotConstantBuffer(device, ctx, cs_cbs[i], cs_first[i], cs_num[i]);
      cs_cbs[i]->Release();
    }
  }

  ID3D11ShaderResourceView* cs_srvs[wrv_frame::kMaxSrvs] = {};
  ctx->CSGetShaderResources(0u, wrv_frame::kMaxSrvs, cs_srvs);
  for (uint32_t i = 0u; i < wrv_frame::kMaxSrvs; ++i) {
    if (cs_srvs[i] != nullptr) {
      cmd.cs_srvs[i] = RegisterView(device, ctx, cs_srvs[i], wrv_frame::ViewKind::SRV, true, false);
      cs_srvs[i]->Release();
    }
  }

  ID3D11UnorderedAccessView* cs_uavs[wrv_frame::kMaxUavs] = {};
  ctx->CSGetUnorderedAccessViews(0u, wrv_frame::kMaxUavs, cs_uavs);
  for (uint32_t i = 0u; i < wrv_frame::kMaxUavs; ++i) {
    if (cs_uavs[i] != nullptr) {
      cmd.cs_uavs[i] = RegisterView(device, ctx, cs_uavs[i], wrv_frame::ViewKind::UAV, false, true);
      cs_uavs[i]->Release();
    }
  }

  ID3D11SamplerState* cs_samplers[wrv_frame::kMaxSamplers] = {};
  ctx->CSGetSamplers(0u, wrv_frame::kMaxSamplers, cs_samplers);
  for (uint32_t i = 0u; i < wrv_frame::kMaxSamplers; ++i) {
    if (cs_samplers[i] != nullptr) {
      cmd.cs_samplers[i] = RegisterSampler(cs_samplers[i]);
      cs_samplers[i]->Release();
    }
  }

  WriteCommand(wrv_frame::CommandKind::Dispatch, &cmd, sizeof(cmd));
  ++g_session.dispatch_count;

  device->Release();
  cs->Release();
  return false;
}

inline void DumpBackbuffer(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) {
  if (queue == nullptr || swapchain == nullptr) return;
  const reshade::api::resource backbuffer_res = swapchain->get_current_back_buffer();
  if (backbuffer_res.handle == 0u) return;

  auto* res = reinterpret_cast<ID3D11Resource*>(backbuffer_res.handle);
  ID3D11Texture2D* tex = nullptr;
  if (FAILED(res->QueryInterface(IID_PPV_ARGS(&tex)))) return;

  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(queue->get_native());
  if (ctx == nullptr) {
    tex->Release();
    return;
  }
  ID3D11Device* device = nullptr;
  ctx->GetDevice(&device);
  if (device == nullptr) {
    tex->Release();
    return;
  }

  D3D11_TEXTURE2D_DESC desc = {};
  tex->GetDesc(&desc);
  g_session.swapchain_w = desc.Width;
  g_session.swapchain_h = desc.Height;
  g_session.swapchain_fmt = static_cast<uint32_t>(desc.Format);
  g_session.backbuffer_res_id = RegisterResource(device, ctx, tex, false, true, true);

  D3D11_TEXTURE2D_DESC staging_desc = desc;
  staging_desc.Usage = D3D11_USAGE_STAGING;
  staging_desc.BindFlags = 0u;
  staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  staging_desc.MiscFlags = 0u;
  staging_desc.ArraySize = 1u;
  staging_desc.MipLevels = 1u;
  staging_desc.SampleDesc = {.Count = 1u, .Quality = 0u};

  ID3D11Texture2D* staging = nullptr;
  if (SUCCEEDED(device->CreateTexture2D(&staging_desc, nullptr, &staging))) {
    ctx->CopySubresourceRegion(staging, 0u, 0u, 0u, 0u, tex, 0u, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(ctx->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped))) {
      std::ofstream out_file(g_session.directory / "in_game_backbuffer.bin", std::ios::binary | std::ios::trunc);
      if (out_file.is_open()) {
        const uint32_t header[4] = {desc.Width, desc.Height, 1u, static_cast<uint32_t>(desc.Format)};
        out_file.write(reinterpret_cast<const char*>(header), sizeof(header));
        uint32_t row_bytes = 0u;
        uint32_t row_count = 0u;
        if (!ComputeSubresourceLayout(desc.Format, desc.Width, desc.Height, &row_bytes, &row_count)) {
          row_bytes = mapped.RowPitch;
          row_count = desc.Height;
        }
        const uint32_t copy_row = std::min(row_bytes, mapped.RowPitch);
        const auto* src_rows = static_cast<const uint8_t*>(mapped.pData);
        for (uint32_t y = 0u; y < row_count; ++y) {
          out_file.write(reinterpret_cast<const char*>(src_rows + (static_cast<size_t>(y) * mapped.RowPitch)),
                          copy_row);
        }
      }
      ctx->Unmap(staging, 0u);
    }
    staging->Release();
  }

  device->Release();
  tex->Release();
}

template <typename T>
inline void WriteCountedBinary(const std::filesystem::path& path, const std::vector<T>& items) {
  std::ofstream out_file(path, std::ios::binary | std::ios::trunc);
  if (!out_file.is_open()) return;
  const uint32_t count = static_cast<uint32_t>(items.size());
  out_file.write(reinterpret_cast<const char*>(&count), sizeof(count));
  if (!items.empty()) {
    out_file.write(reinterpret_cast<const char*>(items.data()),
                   static_cast<std::streamsize>(items.size() * sizeof(T)));
  }
}

inline bool BeginCaptureSession(const std::filesystem::path& target_dir) {
  CloseSession();
  g_session.directory = target_dir;
  g_session.shaders_directory = g_session.directory / "shaders";
  g_session.resources_directory = g_session.directory / "resources";

  std::error_code ec;
  std::filesystem::create_directories(g_session.shaders_directory, ec);
  if (ec) {
    PublishStatus(Phase::Failed, 0u, 0u, 0u, 0u, {}, "failed to create shaders directory");
    return false;
  }
  std::filesystem::create_directories(g_session.resources_directory, ec);
  if (ec) {
    PublishStatus(Phase::Failed, 0u, 0u, 0u, 0u, {}, "failed to create resources directory");
    return false;
  }

  g_session.commands_file.open(g_session.directory / "commands.bin", std::ios::binary | std::ios::trunc);
  g_session.cb_data_file.open(g_session.directory / "cb_data.bin", std::ios::binary | std::ios::trunc);
  g_session.dynamic_data_file.open(g_session.directory / "dynamic_data.bin", std::ios::binary | std::ios::trunc);
  if (!g_session.commands_file.is_open() || !g_session.cb_data_file.is_open()
      || !g_session.dynamic_data_file.is_open()) {
    CloseSession();
    PublishStatus(Phase::Failed, 0u, 0u, 0u, 0u, {}, "failed to open output binary streams");
    return false;
  }

  PublishStatus(Phase::Capturing, 0u, 0u, 0u, 0u, g_session.directory.string(), {});
  return true;
}

inline void CloseSequence(SeqPhase final_phase, std::string_view error) {
  if (g_seq.sequence_file.is_open()) {
    g_seq.sequence_file.flush();
    g_seq.sequence_file.close();
  }
  g_seq.active = false;
  g_seq.capturing_now.store(false, std::memory_order_relaxed);
  g_seq.written_blobs.clear();
  g_seq.current_blob_map.clear();
  PublishSeqStatus(final_phase, g_seq.keyframe_index, g_seq.root_dir.string(), error);
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  const Phase phase = CurrentPhase();
  if (phase != Phase::Capturing) {
    if (g_seq.requested.exchange(false, std::memory_order_relaxed)) {
      if (g_seq.active) {
        CloseSequence(SeqPhase::Failed, "restarted");
      }
      g_seq.root_dir = renodx::utils::path::GetOutputPath() / "falcomengine-plus" / "wrv_seq";
      g_seq.shared_dir = g_seq.root_dir / "shared";
      std::error_code ec;
      std::filesystem::create_directories(g_seq.shared_dir, ec);
      if (ec) {
        PublishSeqStatus(SeqPhase::Failed, 0u, g_seq.root_dir.string(), "failed to create wrv_seq/shared");
        return;
      }
      g_seq.sequence_file.open(g_seq.root_dir / "sequence.txt", std::ios::trunc);
      if (!g_seq.sequence_file.is_open()) {
        PublishSeqStatus(SeqPhase::Failed, 0u, g_seq.root_dir.string(), "failed to open sequence.txt");
        return;
      }
      g_seq.active = true;
      g_seq.keyframe_index = 0u;
      g_seq.written_blobs.clear();
      g_seq.current_blob_map.clear();
      g_seq.last_pose_valid = false;
      g_seq.capturing_now.store(true, std::memory_order_relaxed);
      PublishSeqStatus(SeqPhase::Active, 0u, g_seq.root_dir.string(), {});
      if (!BeginCaptureSession(g_seq.root_dir / "frame_00")) {
        CloseSequence(SeqPhase::Failed, "failed to start frame_00 capture");
      }
      return;
    }

    if (g_seq.active) {
      const auto now = std::chrono::steady_clock::now();
      const double elapsed_s = std::chrono::duration<double>(now - g_seq.last_capture_done_time).count();
      if (elapsed_s >= SEQ_MIN_INTERVAL_S) {
        bool trigger = (elapsed_s >= SEQ_MAX_INTERVAL_S);
        float cur_pos[3] = {};
        float cur_fwd[3] = {};
        if (!trigger && internal::g_camera_pose_fn != nullptr && internal::g_camera_pose_fn(cur_pos, cur_fwd)) {
          if (!g_seq.last_pose_valid) {
            trigger = true;
          } else {
            const float dx = cur_pos[0] - g_seq.last_pos[0];
            const float dy = cur_pos[1] - g_seq.last_pos[1];
            const float dz = cur_pos[2] - g_seq.last_pos[2];
            const float dist_sq = (dx * dx) + (dy * dy) + (dz * dz);
            const float dot_fwd = (cur_fwd[0] * g_seq.last_fwd[0]) + (cur_fwd[1] * g_seq.last_fwd[1])
                                  + (cur_fwd[2] * g_seq.last_fwd[2]);
            if (dist_sq >= (SEQ_MIN_MOVE_DIST * SEQ_MIN_MOVE_DIST) || dot_fwd <= SEQ_MIN_ROT_COS) {
              trigger = true;
            }
          }
        }
        if (trigger) {
          g_seq.current_blob_map.clear();
          g_seq.capturing_now.store(true, std::memory_order_relaxed);
          const std::string frame_name = std::format("frame_{:02d}", g_seq.keyframe_index);
          if (!BeginCaptureSession(g_seq.root_dir / frame_name)) {
            CloseSequence(SeqPhase::Failed, "failed to start keyframe capture");
          }
        }
      }
      return;
    }

    if (IsBusy(phase) || !g_requested.exchange(false, std::memory_order_relaxed)) {
      return;
    }

    BeginCaptureSession(renodx::utils::path::GetOutputPath() / "falcomengine-plus" / "wrv_frame");
    return;
  }

  DumpBackbuffer(queue, swapchain);

  if (g_session.commands_file.is_open()) {
    g_session.commands_file.flush();
    g_session.commands_file.close();
  }
  if (g_session.cb_data_file.is_open()) {
    g_session.cb_data_file.flush();
    g_session.cb_data_file.close();
  }
  if (g_session.dynamic_data_file.is_open()) {
    g_session.dynamic_data_file.flush();
    g_session.dynamic_data_file.close();
  }

  {
    std::ofstream shaders_csv(g_session.directory / "shaders.csv", std::ios::trunc);
    if (shaders_csv.is_open()) {
      shaders_csv << "id,stage,bytes\n";
      for (const ShaderEntry& entry : g_session.shaders) {
        shaders_csv << std::format("{},{},{}\n", entry.id, static_cast<uint32_t>(entry.stage), entry.bytes.size());
        std::ofstream dxbc_file(g_session.shaders_directory / std::format("sh_{}.dxbc", entry.id),
                                std::ios::binary | std::ios::trunc);
        if (dxbc_file.is_open() && !entry.bytes.empty()) {
          dxbc_file.write(reinterpret_cast<const char*>(entry.bytes.data()),
                          static_cast<std::streamsize>(entry.bytes.size()));
        }
      }
    }
  }

  {
    std::ofstream il_file(g_session.directory / "input_layouts.bin", std::ios::binary | std::ios::trunc);
    if (il_file.is_open()) {
      const uint32_t layout_count = static_cast<uint32_t>(g_session.input_layouts.size());
      il_file.write(reinterpret_cast<const char*>(&layout_count), sizeof(layout_count));
      for (const auto& layout : g_session.input_layouts) {
        const uint32_t elem_count = static_cast<uint32_t>(layout.size());
        il_file.write(reinterpret_cast<const char*>(&elem_count), sizeof(elem_count));
        if (!layout.empty()) {
          il_file.write(reinterpret_cast<const char*>(layout.data()),
                        static_cast<std::streamsize>(layout.size() * sizeof(wrv_frame::InputElementRecord)));
        }
      }
    }
  }

  WriteCountedBinary(g_session.directory / "resources.bin", g_session.resources);
  WriteCountedBinary(g_session.directory / "views.bin", g_session.views);
  WriteCountedBinary(g_session.directory / "samplers.bin", g_session.samplers);
  WriteCountedBinary(g_session.directory / "blend_states.bin", g_session.blend_states);
  WriteCountedBinary(g_session.directory / "ds_states.bin", g_session.ds_states);
  WriteCountedBinary(g_session.directory / "rs_states.bin", g_session.rs_states);

  {
    std::ofstream manifest_file(g_session.directory / "manifest.txt", std::ios::trunc);
    if (manifest_file.is_open()) {
      manifest_file << std::format(
          "version={}\n"
          "game={}\n"
          "swapchain_w={}\n"
          "swapchain_h={}\n"
          "swapchain_fmt={}\n"
          "backbuffer_res_id={}\n"
          "command_count={}\n"
          "draw_count={}\n"
          "dispatch_count={}\n"
          "resource_count={}\n"
          "shader_count={}\n"
          "input_layout_count={}\n"
          "view_count={}\n"
          "cb_blob_bytes={}\n"
          "dynamic_blob_bytes={}\n",
          wrv_frame::kFormatVersion, g_session.game_name, g_session.swapchain_w, g_session.swapchain_h,
          g_session.swapchain_fmt, g_session.backbuffer_res_id, g_session.command_count, g_session.draw_count,
          g_session.dispatch_count, static_cast<uint32_t>(g_session.resources.size()),
          static_cast<uint32_t>(g_session.shaders.size()), static_cast<uint32_t>(g_session.input_layouts.size()),
          static_cast<uint32_t>(g_session.views.size()), g_session.cb_blob_bytes, g_session.dynamic_blob_bytes);
    }
  }

  if (internal::g_settings_dump_fn != nullptr) {
    const std::string settings_text = internal::g_settings_dump_fn();
    std::ofstream settings_file(g_session.directory / "wrv_settings.txt", std::ios::trunc);
    if (settings_file.is_open()) {
      settings_file << settings_text;
    }
  }

  if (g_seq.active) {
    std::ofstream blob_map_file(g_session.directory / "blob_map.txt", std::ios::trunc);
    if (blob_map_file.is_open()) {
      for (const auto& [res_id, blob_hash] : g_seq.current_blob_map) {
        blob_map_file << std::format("{} {:016x}\n", res_id, blob_hash);
      }
    }
    g_seq.current_blob_map.clear();

    float cur_pos[3] = {};
    float cur_fwd[3] = {};
    const bool pose_ok = (internal::g_camera_pose_fn != nullptr) && internal::g_camera_pose_fn(cur_pos, cur_fwd);
    const std::string frame_name = std::format("frame_{:02d}", g_seq.keyframe_index);
    if (g_seq.sequence_file.is_open()) {
      g_seq.sequence_file << std::format(
          "{} pos=({:.4f},{:.4f},{:.4f}) fwd=({:.4f},{:.4f},{:.4f})\n",
          frame_name, cur_pos[0], cur_pos[1], cur_pos[2], cur_fwd[0], cur_fwd[1], cur_fwd[2]);
      g_seq.sequence_file.flush();
    }
    if (pose_ok) {
      std::memcpy(g_seq.last_pos, cur_pos, sizeof(cur_pos));
      std::memcpy(g_seq.last_fwd, cur_fwd, sizeof(cur_fwd));
      g_seq.last_pose_valid = true;
    }
    g_seq.last_capture_done_time = std::chrono::steady_clock::now();
    g_seq.capturing_now.store(false, std::memory_order_relaxed);
    ++g_seq.keyframe_index;
    if (g_seq.keyframe_index >= SEQ_FRAME_COUNT) {
      CloseSequence(SeqPhase::Done, {});
    } else {
      PublishSeqStatus(SeqPhase::Active, g_seq.keyframe_index, g_seq.root_dir.string(), {});
    }
  }

  const uint32_t cmd_count = g_session.command_count;
  const uint32_t draw_count = g_session.draw_count;
  const uint32_t dispatch_count = g_session.dispatch_count;
  const uint32_t res_count = static_cast<uint32_t>(g_session.resources.size());
  const std::string output_dir = g_session.directory.string();
  CloseSession();
  PublishStatus(Phase::Done, cmd_count, draw_count, dispatch_count, res_count, output_dir, {});
}

inline void OnDestroyDevice(reshade::api::device* /*device*/) {
  g_requested.store(false, std::memory_order_relaxed);
  g_seq.requested.store(false, std::memory_order_relaxed);
  const Phase phase = CurrentPhase();
  CloseSession();
  if (g_seq.active) {
    CloseSequence(SeqPhase::Failed, "device lost during sequence capture");
  }
  if (IsBusy(phase)) {
    PublishStatus(Phase::Failed, 0u, 0u, 0u, 0u, {}, "device lost during frame capture");
  }
}

}  // namespace falcom_wrv::frame_capture
