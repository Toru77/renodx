#pragma once

// Shared binary contract between the in-game 1:1 D3D11 frame capturer (wrv_frame_capture.hpp)
// and the standalone 1:1 D3D11 frame replayer (tools/wrv_replay/main.cpp).
// Pure POD structs with fixed-width fields so both sides agree byte-for-byte.

#include <d3d11.h>

#include <cstdint>

namespace wrv_frame {

inline constexpr uint32_t kFormatVersion = 1u;
inline constexpr uint32_t kMaxVbs = 8u;
inline constexpr uint32_t kMaxCbs = 14u;
inline constexpr uint32_t kMaxSrvs = 16u;
inline constexpr uint32_t kMaxUavs = 8u;
inline constexpr uint32_t kMaxSamplers = 16u;
inline constexpr uint32_t kMaxRtvs = 8u;
inline constexpr uint32_t kMaxViewports = 8u;
inline constexpr uint32_t kMaxScissors = 8u;
inline constexpr int32_t kInvalidId = -1;

enum class ShaderStage : uint32_t {
  VS = 0u,
  PS = 1u,
  GS = 2u,
  CS = 3u,
};

enum class ResourceKind : uint32_t {
  Buffer = 1u,
  Texture1D = 2u,
  Texture2D = 3u,
  Texture3D = 4u,
};

enum class ViewKind : uint32_t {
  SRV = 0u,
  RTV = 1u,
  DSV = 2u,
  UAV = 3u,
};

enum class CommandKind : uint32_t {
  ClearRtv = 1u,
  ClearDsv = 2u,
  CopyResource = 3u,
  Draw = 4u,
  Dispatch = 5u,
};

enum class DrawKind : uint32_t {
  Draw = 0u,
  DrawIndexed = 1u,
  DrawInstanced = 2u,
  DrawIndexedInstanced = 3u,
};

struct InputElementRecord {
  char semantic[32];
  uint32_t semantic_index;
  uint32_t dxgi_format;
  uint32_t input_slot;
  uint32_t aligned_byte_offset;
  uint32_t input_slot_class;
  uint32_t instance_data_step_rate;
};
static_assert(sizeof(InputElementRecord) == 56u);

struct ResourceMeta {
  uint32_t id;
  uint32_t kind;  // ResourceKind
  uint32_t has_initial_data;
  uint32_t is_backbuffer;
  uint32_t width;
  uint32_t height;
  uint32_t depth_or_array;
  uint32_t mip_levels;
  uint32_t dxgi_format;
  uint32_t sample_count;
  uint32_t sample_quality;
  uint32_t usage;
  uint32_t bind_flags;
  uint32_t cpu_access_flags;
  uint32_t misc_flags;
  uint32_t byte_stride;
  uint64_t data_bytes;
};
static_assert(sizeof(ResourceMeta) == 72u);

struct SubresourceChunkHeader {
  uint32_t subresource_index;
  uint32_t row_pitch;
  uint32_t slice_pitch;
  uint32_t byte_size;
};
static_assert(sizeof(SubresourceChunkHeader) == 16u);

struct ViewRecord {
  uint32_t id;
  uint32_t kind;  // ViewKind
  int32_t resource_id;
  uint32_t reserved;
  union {
    D3D11_SHADER_RESOURCE_VIEW_DESC srv;
    D3D11_RENDER_TARGET_VIEW_DESC rtv;
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uav;
    uint8_t raw[48];
  } desc;
};

struct CbBinding {
  uint64_t data_offset;
  uint32_t data_size;
  uint32_t first_constant;
  uint32_t num_constants;
  uint32_t valid;
};
static_assert(sizeof(CbBinding) == 24u);

struct VbBinding {
  int32_t resource_id;
  uint32_t stride;
  uint32_t offset;
  uint32_t dyn_size;
  uint64_t dyn_offset;
};
static_assert(sizeof(VbBinding) == 24u);

struct CommandHeader {
  uint32_t kind;  // CommandKind
  uint32_t payload_bytes;
};
static_assert(sizeof(CommandHeader) == 8u);

struct CmdClearRtv {
  int32_t rtv_id;
  float color[4];
};

struct CmdClearDsv {
  int32_t dsv_id;
  uint32_t clear_flags;
  float depth;
  uint32_t stencil;
};

struct CmdCopyResource {
  int32_t src_resource_id;
  int32_t dst_resource_id;
};

struct CmdDraw {
  uint32_t draw_index;
  uint32_t draw_kind;  // DrawKind
  uint32_t count;
  uint32_t instance_count;
  uint32_t first;
  int32_t vertex_offset;
  uint32_t first_instance;
  uint32_t topology;

  int32_t input_layout_id;
  int32_t ib_resource_id;
  uint32_t ib_format;
  uint32_t ib_offset;
  uint64_t ib_dyn_offset;
  uint32_t ib_dyn_size;
  uint32_t vb_count;
  VbBinding vbs[kMaxVbs];

  int32_t vs_id;
  int32_t ps_id;
  int32_t gs_id;
  int32_t blend_state_id;
  float blend_factor[4];
  uint32_t sample_mask;
  int32_t ds_state_id;
  uint32_t stencil_ref;
  int32_t rs_state_id;

  uint32_t viewport_count;
  D3D11_VIEWPORT viewports[kMaxViewports];
  uint32_t scissor_count;
  D3D11_RECT scissors[kMaxScissors];

  uint32_t rtv_count;
  int32_t rtvs[kMaxRtvs];
  int32_t dsv_id;

  CbBinding vs_cbs[kMaxCbs];
  CbBinding ps_cbs[kMaxCbs];
  CbBinding gs_cbs[kMaxCbs];
  int32_t vs_srvs[kMaxSrvs];
  int32_t ps_srvs[kMaxSrvs];
  int32_t vs_samplers[kMaxSamplers];
  int32_t ps_samplers[kMaxSamplers];
};

struct CmdDispatch {
  uint32_t dispatch_index;
  int32_t cs_id;
  uint32_t gx;
  uint32_t gy;
  uint32_t gz;
  CbBinding cs_cbs[kMaxCbs];
  int32_t cs_srvs[kMaxSrvs];
  int32_t cs_uavs[kMaxUavs];
  uint32_t cs_uav_counts[kMaxUavs];
  int32_t cs_samplers[kMaxSamplers];
};

}  // namespace wrv_frame
