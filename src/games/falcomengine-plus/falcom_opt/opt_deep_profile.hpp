#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/hash.hpp"
#include "../../../utils/pipeline.hpp"
#include "../world/contract/dxbc_patch.hpp"
#include "../world/contract/dxbc_reflect.hpp"

namespace falcom_opt::deep_profile {

inline constexpr uint32_t MAX_PASSES = 384u;
inline constexpr uint32_t HARVEST_TIMEOUT_FRAMES = 15u;
inline constexpr size_t TOP_SHADER_COUNT = 20u;
inline constexpr uint32_t GROUP_HASH_GBUFFER = 0xFFFFFFFEu;
inline constexpr uint32_t GROUP_HASH_SHADOW = 0xFFFFFFFFu;

inline constexpr uint32_t OPCODE_DISCARD = 0x0Du;
inline constexpr uint32_t OPCODE_EXP = 0x19u;
inline constexpr uint32_t OPCODE_LD = 0x2Du;
inline constexpr uint32_t OPCODE_LOG = 0x2Fu;
inline constexpr uint32_t OPCODE_LOOP = 0x30u;
inline constexpr uint32_t OPCODE_RSQ = 0x44u;
inline constexpr uint32_t OPCODE_SAMPLE = 0x45u;
inline constexpr uint32_t OPCODE_SAMPLE_C = 0x46u;
inline constexpr uint32_t OPCODE_SAMPLE_C_LZ = 0x47u;
inline constexpr uint32_t OPCODE_SAMPLE_L = 0x48u;
inline constexpr uint32_t OPCODE_SAMPLE_D = 0x49u;
inline constexpr uint32_t OPCODE_SAMPLE_B = 0x4Au;
inline constexpr uint32_t OPCODE_SINCOS = 0x4Du;
inline constexpr uint32_t OPCODE_SQRT = 0x4Eu;
inline constexpr uint32_t OPCODE_DCL_RESOURCE = 0x58u;
inline constexpr uint32_t OPCODE_DCL_CONSTANT_BUFFER = 0x59u;
inline constexpr uint32_t OPCODE_DCL_OUTPUT = 0x65u;
inline constexpr uint32_t OPCODE_DCL_TEMPS = 0x68u;
inline constexpr uint32_t OPCODE_GATHER4 = 0x6Du;
inline constexpr uint32_t OPCODE_DCL_RESOURCE_RAW = 0xA1u;
inline constexpr uint32_t OPCODE_DCL_RESOURCE_STRUCTURED = 0xA2u;
inline constexpr uint32_t OPCODE_LD_STRUCTURED = 0xA3u;
inline constexpr uint32_t OPCODE_LD_RAW = 0xA5u;

enum class Phase : uint8_t {
  IDLE = 0u,
  ARMED = 1u,
  CAPTURING = 2u,
  HARVESTING = 3u,
};

inline std::atomic<uint8_t> g_phase{static_cast<uint8_t>(Phase::IDLE)};

struct ShaderDxbcStats {
  bool valid = false;
  bool is_compute = false;
  uint32_t crc32 = 0u;
  uint32_t total_insts = 0u;
  uint32_t dcl_temps = 0u;
  uint32_t tex_ops = 0u;
  uint32_t transcendental_ops = 0u;
  uint32_t discard_ops = 0u;
  uint32_t loop_ops = 0u;
  uint32_t srv_count = 0u;
  uint32_t cbv_count = 0u;
  uint32_t rtv_count = 0u;
};

struct PipelineRegistry {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, ShaderDxbcStats> by_pipeline;
  std::unordered_map<uint32_t, ShaderDxbcStats> by_hash;
};

inline PipelineRegistry g_registry;

struct ActiveShaders {
  uint64_t ps_pipeline = 0u;
  uint64_t cs_pipeline = 0u;
  uint32_t ps_hash = 0u;
  uint32_t cs_hash = 0u;
};

struct ActiveState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, ActiveShaders> by_cmd_list;
};

inline ActiveState g_active;

struct ApiCounters {
  uint64_t draws = 0u;
  uint64_t indexed = 0u;
  uint64_t indirect = 0u;
  uint64_t dispatches = 0u;
  uint64_t clears_rtv = 0u;
  uint64_t clears_dsv = 0u;
  uint64_t copies_resource = 0u;
  uint64_t copies_texture_region = 0u;
  uint64_t maps_discard = 0u;
  uint64_t maps_read = 0u;
  uint64_t maps_other = 0u;
  uint64_t updates = 0u;
  uint64_t bind_pipeline_total = 0u;
  uint64_t bind_pipeline_redundant = 0u;
  uint64_t pass_overflow = 0u;
};

struct PassKey {
  bool is_compute = false;
  uint32_t shader_hash = 0u;
  uint32_t rtv_count = 0u;
  DXGI_FORMAT primary_rtv_format = DXGI_FORMAT_UNKNOWN;
  bool has_dsv = false;
  uint16_t vp_w = 0u;
  uint16_t vp_h = 0u;

  bool operator==(const PassKey& other) const {
    return is_compute == other.is_compute && shader_hash == other.shader_hash
        && rtv_count == other.rtv_count && primary_rtv_format == other.primary_rtv_format
        && has_dsv == other.has_dsv && vp_w == other.vp_w && vp_h == other.vp_h;
  }
};

struct PassRecord {
  bool is_compute = false;
  uint32_t shader_hash = 0u;
  uint32_t rtv_count = 0u;
  DXGI_FORMAT primary_rtv_format = DXGI_FORMAT_UNKNOWN;
  bool has_dsv = false;
  uint16_t vp_w = 0u;
  uint16_t vp_h = 0u;
  uint32_t draws = 0u;
  double cpu_ms = 0.0;
  double gpu_ms = 0.0;
  uint64_t ps_invocations = 0u;
  uint64_t vs_invocations = 0u;
  uint64_t primitives = 0u;
  uint64_t cs_invocations = 0u;
  LARGE_INTEGER cpu_start_qpc = {};
};

struct QueryPool {
  ID3D11Query* disjoint = nullptr;
  ID3D11Query* frame_start = nullptr;
  ID3D11Query* frame_end = nullptr;
  std::array<ID3D11Query*, MAX_PASSES> pass_timestamps = {};
  std::array<ID3D11Query*, MAX_PASSES> pass_statistics = {};
};

struct MapReadEvent {
  uint32_t pass_index = 0u;
  uint64_t size = 0u;
};

struct CaptureState {
  mutable std::shared_mutex mutex;
  std::string status = "Ready";
  std::string game_tag;
  ApiCounters counters;
  std::vector<PassRecord> passes;
  std::vector<MapReadEvent> map_reads;
  PassKey current_key;
  bool has_current_key = false;
  double frame_gpu_ms = 0.0;
  double frame_cpu_ms = 0.0;
  QueryPool pool;
  LARGE_INTEGER capture_start_qpc = {};
  uint32_t harvest_frames = 0u;
};

inline CaptureState g_state;

inline double QpcDeltaMs(const LARGE_INTEGER& start, const LARGE_INTEGER& end, int64_t frequency) {
  if (frequency <= 0 || end.QuadPart < start.QuadPart) return 0.0;
  return static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(frequency);
}

inline void SetStatus(std::string text) {
  const std::unique_lock lock(g_state.mutex);
  g_state.status = std::move(text);
}

inline void ReleaseQueryPool(QueryPool* pool) {
  if (pool == nullptr) return;
  if (pool->disjoint != nullptr) {
    pool->disjoint->Release();
  }
  if (pool->frame_start != nullptr) {
    pool->frame_start->Release();
  }
  if (pool->frame_end != nullptr) {
    pool->frame_end->Release();
  }
  for (auto* query : pool->pass_timestamps) {
    if (query != nullptr) {
      query->Release();
    }
  }
  for (auto* query : pool->pass_statistics) {
    if (query != nullptr) {
      query->Release();
    }
  }
  *pool = QueryPool{};
}

inline void RequestCapture(std::string_view game_tag) {
  uint8_t expected = static_cast<uint8_t>(Phase::IDLE);
  if (!g_phase.compare_exchange_strong(expected, static_cast<uint8_t>(Phase::ARMED),
                                       std::memory_order_acq_rel)) {
    return;
  }
  const std::unique_lock lock(g_state.mutex);
  g_state.game_tag.assign(game_tag);
  g_state.status = "Armed: waiting for present...";
}

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  namespace dxbc = falcom_world::dxbc;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const auto& subobject = subobjects[index];
    const bool is_pixel = subobject.type == reshade::api::pipeline_subobject_type::pixel_shader;
    const bool is_compute = subobject.type == reshade::api::pipeline_subobject_type::compute_shader;
    if ((!is_pixel && !is_compute) || subobject.count == 0u || subobject.data == nullptr) continue;
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;
    const auto* code = static_cast<const uint8_t*>(desc->code);
    dxbc::internal::Span program_span;
    if (!dxbc::internal::ProgramChunk(code, desc->code_size, &program_span)) continue;
    const auto program = dxbc::Decode(program_span);
    if (!program.valid) continue;
    ShaderDxbcStats stats{};
    stats.valid = true;
    stats.is_compute = is_compute;
    stats.crc32 = renodx::utils::hash::ComputeCRC32(code, desc->code_size);
    stats.total_insts = static_cast<uint32_t>(program.instructions.size());
    for (const auto& instruction : program.instructions) {
      const uint32_t opcode = instruction.Opcode();
      if (instruction.declaration) {
        switch (opcode) {
          case OPCODE_DCL_TEMPS:
            if (!instruction.declaration_tokens.empty()) {
              stats.dcl_temps = instruction.declaration_tokens[0];
            }
            break;
          case OPCODE_DCL_RESOURCE:
          case OPCODE_DCL_RESOURCE_RAW:
          case OPCODE_DCL_RESOURCE_STRUCTURED:
            stats.srv_count += 1u;
            break;
          case OPCODE_DCL_CONSTANT_BUFFER:
            stats.cbv_count += 1u;
            break;
          case OPCODE_DCL_OUTPUT:
            if (!instruction.declaration_tokens.empty()
                && ((instruction.declaration_tokens[0] >> 12u) & 0xFFu) == dxbc::OPERAND_TYPE_OUTPUT) {
              stats.rtv_count += 1u;
            }
            break;
          default:
            break;
        }
        continue;
      }
      switch (opcode) {
        case OPCODE_LD:
        case OPCODE_SAMPLE:
        case OPCODE_SAMPLE_C:
        case OPCODE_SAMPLE_C_LZ:
        case OPCODE_SAMPLE_L:
        case OPCODE_SAMPLE_D:
        case OPCODE_SAMPLE_B:
        case OPCODE_GATHER4:
        case OPCODE_LD_STRUCTURED:
        case OPCODE_LD_RAW:
          stats.tex_ops += 1u;
          break;
        case OPCODE_EXP:
        case OPCODE_LOG:
        case OPCODE_RSQ:
        case OPCODE_SINCOS:
        case OPCODE_SQRT:
          stats.transcendental_ops += 1u;
          break;
        case OPCODE_DISCARD:
          stats.discard_ops += 1u;
          break;
        case OPCODE_LOOP:
          stats.loop_ops += 1u;
          break;
        default:
          break;
      }
    }
    const std::unique_lock lock(g_registry.mutex);
    g_registry.by_pipeline.insert_or_assign(info->pipeline.handle, stats);
    g_registry.by_hash.insert_or_assign(stats.crc32, stats);
    break;
  }
}

inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0u) return;
  const std::unique_lock lock(g_registry.mutex);
  g_registry.by_pipeline.erase(pipeline.handle);
}

inline void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  const uint8_t phase = g_phase.load(std::memory_order_relaxed);
  if (phase != static_cast<uint8_t>(Phase::ARMED)
      && phase != static_cast<uint8_t>(Phase::CAPTURING)) {
    return;
  }
  if (cmd_list == nullptr) return;
  const bool bind_pixel = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) != 0u;
  const bool bind_compute = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::compute_shader) != 0u;
  if (!bind_pixel && !bind_compute) return;
  uint32_t shader_hash = 0u;
  if (pipeline.handle != 0u) {
    const std::shared_lock lock(g_registry.mutex);
    if (const auto it = g_registry.by_pipeline.find(pipeline.handle); it != g_registry.by_pipeline.end()) {
      shader_hash = it->second.crc32;
    }
  }
  const uint64_t native_key = cmd_list->get_native();
  uint32_t bound_stages = 0u;
  uint32_t redundant_binds = 0u;
  {
    const std::unique_lock lock(g_active.mutex);
    auto& active = g_active.by_cmd_list[native_key];
    if (bind_pixel) {
      if (active.ps_pipeline == pipeline.handle) {
        redundant_binds += 1u;
      }
      active.ps_pipeline = pipeline.handle;
      active.ps_hash = shader_hash;
      bound_stages += 1u;
    }
    if (bind_compute) {
      if (active.cs_pipeline == pipeline.handle) {
        redundant_binds += 1u;
      }
      active.cs_pipeline = pipeline.handle;
      active.cs_hash = shader_hash;
      bound_stages += 1u;
    }
  }
  if (phase == static_cast<uint8_t>(Phase::CAPTURING)) {
    const std::unique_lock lock(g_state.mutex);
    g_state.counters.bind_pipeline_total += bound_stages;
    g_state.counters.bind_pipeline_redundant += redundant_binds;
  }
}

inline void ObserveCommand(reshade::api::command_list* cmd_list, bool is_compute, bool is_indexed,
                           bool is_indirect) {
  if (cmd_list == nullptr) return;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  const uint64_t native_key = cmd_list->get_native();
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(native_key));  // NOLINT(performance-no-int-to-ptr)
  if (ctx == nullptr) return;

  uint32_t shader_hash = 0u;
  {
    const std::shared_lock lock(g_active.mutex);
    if (const auto it = g_active.by_cmd_list.find(native_key); it != g_active.by_cmd_list.end()) {
      shader_hash = (is_compute ? it->second.cs_hash : it->second.ps_hash);
    }
  }

  PassKey key{};
  key.is_compute = is_compute;
  key.shader_hash = shader_hash;
  if (!is_compute) {
    ID3D11RenderTargetView* rtvs[8] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    ctx->OMGetRenderTargets(8u, rtvs, &dsv);
    uint32_t rtv_count = 0u;
    for (auto* rtv : rtvs) {
      if (rtv == nullptr) continue;
      rtv_count += 1u;
      if (rtv_count == 1u) {
        D3D11_RENDER_TARGET_VIEW_DESC rtv_desc = {};
        rtv->GetDesc(&rtv_desc);
        key.primary_rtv_format = rtv_desc.Format;
      }
    }
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) {
        rtv->Release();
      }
    }
    key.rtv_count = rtv_count;
    key.has_dsv = dsv != nullptr;
    if (dsv != nullptr) {
      dsv->Release();
    }
    UINT viewport_count = 1u;
    D3D11_VIEWPORT viewport = {};
    ctx->RSGetViewports(&viewport_count, &viewport);
    if (viewport_count >= 1u && viewport.Width > 0.f && viewport.Height > 0.f) {
      key.vp_w = static_cast<uint16_t>(std::min(viewport.Width, 65535.f));
      key.vp_h = static_cast<uint16_t>(std::min(viewport.Height, 65535.f));
    }
    const bool is_shadow_target = (key.has_dsv && key.vp_w == key.vp_h && key.vp_w >= 1024u);
    const bool is_gbuffer_target = (key.has_dsv && key.rtv_count >= 3u);
    if (is_gbuffer_target) {
      key.shader_hash = GROUP_HASH_GBUFFER;
    } else if (is_shadow_target) {
      bool is_depth_copy_ps = false;
      if (shader_hash != 0u) {
        const std::shared_lock lock(g_registry.mutex);
        if (const auto it = g_registry.by_hash.find(shader_hash); it != g_registry.by_hash.end()) {
          is_depth_copy_ps = (it->second.total_insts <= 30u && it->second.tex_ops == 1u
                              && it->second.discard_ops == 0u);
        }
      }
      if (!is_depth_copy_ps) {
        key.shader_hash = GROUP_HASH_SHADOW;
      }
    }
  }

  LARGE_INTEGER qpc_now = {};
  LARGE_INTEGER qpc_frequency = {};
  QueryPerformanceCounter(&qpc_now);
  QueryPerformanceFrequency(&qpc_frequency);

  ID3D11Query* end_previous_stats = nullptr;
  ID3D11Query* end_new_timestamp = nullptr;
  ID3D11Query* begin_new_stats = nullptr;
  {
    const std::unique_lock lock(g_state.mutex);
    auto& counters = g_state.counters;
    if (is_compute) {
      counters.dispatches += 1u;
    } else {
      counters.draws += 1u;
      if (is_indexed) {
        counters.indexed += 1u;
      }
    }
    if (is_indirect) {
      counters.indirect += 1u;
    }
    const bool pass_changed = !g_state.has_current_key || !(g_state.current_key == key);
    if (pass_changed && g_state.passes.size() < MAX_PASSES) {
      const uint32_t pass_index = static_cast<uint32_t>(g_state.passes.size());
      if (!g_state.passes.empty()) {
        auto& previous = g_state.passes.back();
        previous.cpu_ms = QpcDeltaMs(previous.cpu_start_qpc, qpc_now, qpc_frequency.QuadPart);
        end_previous_stats = g_state.pool.pass_statistics[pass_index - 1u];
      }
      g_state.passes.push_back(PassRecord{
          .is_compute = key.is_compute,
          .shader_hash = key.shader_hash,
          .rtv_count = key.rtv_count,
          .primary_rtv_format = key.primary_rtv_format,
          .has_dsv = key.has_dsv,
          .vp_w = key.vp_w,
          .vp_h = key.vp_h,
          .draws = 1u,
          .cpu_start_qpc = qpc_now,
      });
      end_new_timestamp = g_state.pool.pass_timestamps[pass_index];
      begin_new_stats = g_state.pool.pass_statistics[pass_index];
      g_state.current_key = key;
      g_state.has_current_key = true;
    } else if (pass_changed) {
      g_state.counters.pass_overflow += 1u;
      g_state.current_key = key;
      g_state.has_current_key = true;
      g_state.passes.back().draws += 1u;
    } else {
      g_state.passes.back().draws += 1u;
    }
  }
  if (end_previous_stats != nullptr) {
    ctx->End(end_previous_stats);
  }
  if (end_new_timestamp != nullptr) {
    ctx->End(end_new_timestamp);
  }
  if (begin_new_stats != nullptr) {
    ctx->Begin(begin_new_stats);
  }
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t /*vertex_count*/,
                   uint32_t /*instance_count*/, uint32_t /*first_vertex*/, uint32_t /*first_instance*/) {
  if (g_phase.load(std::memory_order_relaxed) != static_cast<uint8_t>(Phase::CAPTURING)) return false;
  ObserveCommand(cmd_list, false, false, false);
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t /*index_count*/,
                          uint32_t /*instance_count*/, uint32_t /*first_index*/, int32_t /*vertex_offset*/,
                          uint32_t /*first_instance*/) {
  if (g_phase.load(std::memory_order_relaxed) != static_cast<uint8_t>(Phase::CAPTURING)) return false;
  ObserveCommand(cmd_list, false, true, false);
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource /*buffer*/, uint64_t /*offset*/,
                                     uint32_t /*draw_count*/, uint32_t /*stride*/) {
  if (g_phase.load(std::memory_order_relaxed) != static_cast<uint8_t>(Phase::CAPTURING)) return false;
  if (type == reshade::api::indirect_command::draw) {
    ObserveCommand(cmd_list, false, false, true);
  } else if (type == reshade::api::indirect_command::draw_indexed) {
    ObserveCommand(cmd_list, false, true, true);
  } else if (type == reshade::api::indirect_command::dispatch) {
    ObserveCommand(cmd_list, true, false, true);
  }
  return false;
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t /*group_count_x*/,
                       uint32_t /*group_count_y*/, uint32_t /*group_count_z*/) {
  if (g_phase.load(std::memory_order_relaxed) != static_cast<uint8_t>(Phase::CAPTURING)) return false;
  ObserveCommand(cmd_list, true, false, false);
  return false;
}

inline bool OnClearRenderTargetView(reshade::api::command_list* /*cmd_list*/, reshade::api::resource_view /*rtv*/,
                                    const float* /*color*/, uint32_t /*rect_count*/,
                                    const reshade::api::rect* /*rects*/) {
  if (g_phase.load(std::memory_order_relaxed) != static_cast<uint8_t>(Phase::CAPTURING)) return false;
  const std::unique_lock lock(g_state.mutex);
  g_state.counters.clears_rtv += 1u;
  return false;
}

inline bool OnClearDepthStencilView(reshade::api::command_list* /*cmd_list*/, reshade::api::resource_view /*dsv*/,
                                    const float* /*depth*/, const uint8_t* /*stencil*/, uint32_t /*rect_count*/,
                                    const reshade::api::rect* /*rects*/) {
  if (g_phase.load(std::memory_order_relaxed) != static_cast<uint8_t>(Phase::CAPTURING)) return false;
  const std::unique_lock lock(g_state.mutex);
  g_state.counters.clears_dsv += 1u;
  return false;
}

inline bool OnCopyResource(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/,
                           reshade::api::resource /*dest*/) {
  if (g_phase.load(std::memory_order_relaxed) != static_cast<uint8_t>(Phase::CAPTURING)) return false;
  const std::unique_lock lock(g_state.mutex);
  g_state.counters.copies_resource += 1u;
  return false;
}

inline bool OnCopyTextureRegion(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/,
                                uint32_t /*source_subresource*/, const reshade::api::subresource_box* /*source_box*/,
                                reshade::api::resource /*dest*/, uint32_t /*dest_subresource*/,
                                const reshade::api::subresource_box* /*dest_box*/, reshade::api::filter_mode /*filter*/) {
  if (g_phase.load(std::memory_order_relaxed) != static_cast<uint8_t>(Phase::CAPTURING)) return false;
  const std::unique_lock lock(g_state.mutex);
  g_state.counters.copies_texture_region += 1u;
  return false;
}

inline void OnMapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource /*resource*/,
                              uint64_t /*offset*/, uint64_t size, reshade::api::map_access access,
                              void** /*data*/) {
  if (g_phase.load(std::memory_order_relaxed) != static_cast<uint8_t>(Phase::CAPTURING)) return;
  const std::unique_lock lock(g_state.mutex);
  if (access == reshade::api::map_access::write_discard) {
    g_state.counters.maps_discard += 1u;
  } else if (access == reshade::api::map_access::read_only) {
    g_state.counters.maps_read += 1u;
    if (g_state.map_reads.size() < 32u) {
      const uint32_t current_pass =
          g_state.passes.empty() ? 0u : static_cast<uint32_t>(g_state.passes.size() - 1u);
      g_state.map_reads.push_back(MapReadEvent{.pass_index = current_pass, .size = size});
    }
  } else {
    g_state.counters.maps_other += 1u;
  }
}

inline bool OnUpdateBufferRegion(reshade::api::device* /*device*/, const void* /*data*/,
                                 reshade::api::resource /*dest*/, uint64_t /*dest_offset*/, uint64_t /*size*/) {
  if (g_phase.load(std::memory_order_relaxed) != static_cast<uint8_t>(Phase::CAPTURING)) return false;
  const std::unique_lock lock(g_state.mutex);
  g_state.counters.updates += 1u;
  return false;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  const uint8_t phase = g_phase.load(std::memory_order_relaxed);
  if (phase == static_cast<uint8_t>(Phase::IDLE)) return;
  const auto resolve_context = [](reshade::api::command_queue* command_queue) -> ID3D11DeviceContext* {
    if (command_queue == nullptr) return nullptr;
    auto* device = command_queue->get_device();
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return nullptr;
    auto* immediate = command_queue->get_immediate_command_list();
    if (immediate == nullptr) return nullptr;
    return reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
  };

  if (phase == static_cast<uint8_t>(Phase::ARMED)) {
    auto* device = (queue != nullptr ? queue->get_device() : nullptr);
    auto* ctx = resolve_context(queue);
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11 || ctx == nullptr) {
      g_phase.store(static_cast<uint8_t>(Phase::IDLE), std::memory_order_relaxed);
      SetStatus("Capture failed: no D3D11 immediate context.");
      return;
    }
    auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
    if (native_device == nullptr) {
      g_phase.store(static_cast<uint8_t>(Phase::IDLE), std::memory_order_relaxed);
      SetStatus("Capture failed: D3D11 device unavailable.");
      return;
    }
    QueryPool pool{};
    const D3D11_QUERY_DESC disjoint_desc = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0u};
    const D3D11_QUERY_DESC timestamp_desc = {.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0u};
    const D3D11_QUERY_DESC stats_desc = {.Query = D3D11_QUERY_PIPELINE_STATISTICS, .MiscFlags = 0u};
    bool created = SUCCEEDED(native_device->CreateQuery(&disjoint_desc, &pool.disjoint));
    if (created) {
      created = SUCCEEDED(native_device->CreateQuery(&timestamp_desc, &pool.frame_start));
    }
    if (created) {
      created = SUCCEEDED(native_device->CreateQuery(&timestamp_desc, &pool.frame_end));
    }
    for (uint32_t index = 0u; created && index < MAX_PASSES; ++index) {
      if (FAILED(native_device->CreateQuery(&timestamp_desc, &pool.pass_timestamps[index]))
          || FAILED(native_device->CreateQuery(&stats_desc, &pool.pass_statistics[index]))) {
        created = false;
      }
    }
    if (!created) {
      ReleaseQueryPool(&pool);
      g_phase.store(static_cast<uint8_t>(Phase::IDLE), std::memory_order_relaxed);
      SetStatus("Capture failed: could not create GPU queries.");
      return;
    }
    ctx->Begin(pool.disjoint);
    ctx->End(pool.frame_start);
    LARGE_INTEGER start_qpc = {};
    QueryPerformanceCounter(&start_qpc);
    {
      const std::unique_lock lock(g_state.mutex);
      g_state.counters = ApiCounters{};
      g_state.passes.clear();
      g_state.map_reads.clear();
      g_state.current_key = PassKey{};
      g_state.has_current_key = false;
      g_state.frame_gpu_ms = 0.0;
      g_state.frame_cpu_ms = 0.0;
      g_state.harvest_frames = 0u;
      g_state.pool = pool;
      g_state.capture_start_qpc = start_qpc;
      g_state.status = "Capturing frame...";
    }
    g_phase.store(static_cast<uint8_t>(Phase::CAPTURING), std::memory_order_relaxed);
    return;
  }

  if (phase == static_cast<uint8_t>(Phase::CAPTURING)) {
    auto* ctx = resolve_context(queue);
    g_phase.store(static_cast<uint8_t>(Phase::HARVESTING), std::memory_order_relaxed);
    LARGE_INTEGER now_qpc = {};
    LARGE_INTEGER frequency = {};
    QueryPerformanceCounter(&now_qpc);
    QueryPerformanceFrequency(&frequency);
    ID3D11Query* last_stats = nullptr;
    ID3D11Query* frame_end_query = nullptr;
    ID3D11Query* disjoint_query = nullptr;
    {
      const std::unique_lock lock(g_state.mutex);
      if (!g_state.passes.empty()) {
        auto& last_pass = g_state.passes.back();
        last_pass.cpu_ms = QpcDeltaMs(last_pass.cpu_start_qpc, now_qpc, frequency.QuadPart);
        const size_t last_index = g_state.passes.size() - 1u;
        if (last_index < MAX_PASSES) {
          last_stats = g_state.pool.pass_statistics[last_index];
        }
      }
      g_state.frame_cpu_ms = QpcDeltaMs(g_state.capture_start_qpc, now_qpc, frequency.QuadPart);
      frame_end_query = g_state.pool.frame_end;
      disjoint_query = g_state.pool.disjoint;
      g_state.status = "Harvesting GPU queries...";
    }
    if (ctx == nullptr) {
      QueryPool released = {};
      {
        const std::unique_lock lock(g_state.mutex);
        released = g_state.pool;
        g_state.pool = QueryPool{};
        g_state.passes.clear();
        g_state.status = "Capture failed: D3D11 context lost at frame end.";
      }
      ReleaseQueryPool(&released);
      g_phase.store(static_cast<uint8_t>(Phase::IDLE), std::memory_order_relaxed);
      return;
    }
    if (last_stats != nullptr) {
      ctx->End(last_stats);
    }
    if (frame_end_query != nullptr) {
      ctx->End(frame_end_query);
    }
    if (disjoint_query != nullptr) {
      ctx->End(disjoint_query);
    }
    return;
  }

  if (phase != static_cast<uint8_t>(Phase::HARVESTING)) return;
  auto* device = (queue != nullptr ? queue->get_device() : nullptr);
  auto* ctx = resolve_context(queue);
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11 || ctx == nullptr) {
    QueryPool released = {};
    {
      const std::unique_lock lock(g_state.mutex);
      released = g_state.pool;
      g_state.pool = QueryPool{};
      g_state.passes.clear();
      g_state.status = "Capture failed: D3D11 context lost during harvest.";
    }
    ReleaseQueryPool(&released);
    g_phase.store(static_cast<uint8_t>(Phase::IDLE), std::memory_order_relaxed);
    return;
  }

  QueryPool pool{};
  std::vector<PassRecord> passes;
  std::vector<MapReadEvent> map_reads;
  ApiCounters counters{};
  std::string game_tag;
  double frame_cpu_ms = 0.0;
  uint32_t harvest_frames = 0u;
  {
    const std::shared_lock lock(g_state.mutex);
    pool = g_state.pool;
    passes = g_state.passes;
    map_reads = g_state.map_reads;
    counters = g_state.counters;
    game_tag = g_state.game_tag;
    frame_cpu_ms = g_state.frame_cpu_ms;
    harvest_frames = g_state.harvest_frames;
  }
  const auto fail_harvest = [&](std::string message) {
    QueryPool released = {};
    {
      const std::unique_lock lock(g_state.mutex);
      released = g_state.pool;
      g_state.pool = QueryPool{};
      g_state.passes.clear();
      g_state.status = std::move(message);
    }
    ReleaseQueryPool(&released);
    g_phase.store(static_cast<uint8_t>(Phase::IDLE), std::memory_order_relaxed);
  };
  const auto wait_more = [&]() -> bool {
    harvest_frames += 1u;
    if (harvest_frames >= HARVEST_TIMEOUT_FRAMES) {
      fail_harvest("Deep profile timed out waiting for GPU results.");
      return false;
    }
    const std::unique_lock lock(g_state.mutex);
    g_state.harvest_frames = harvest_frames;
    return true;
  };
  if (pool.disjoint == nullptr || pool.frame_start == nullptr || pool.frame_end == nullptr) {
    fail_harvest("Deep profile failed: GPU queries missing.");
    return;
  }
  D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint_data = {};
  const HRESULT disjoint_result = ctx->GetData(pool.disjoint, &disjoint_data, sizeof(disjoint_data),
                                               D3D11_ASYNC_GETDATA_DONOTFLUSH);
  if (disjoint_result == S_FALSE) {
    wait_more();
    return;
  }
  if (disjoint_result != S_OK || disjoint_data.Disjoint != FALSE || disjoint_data.Frequency == 0u) {
    fail_harvest("Deep profile failed: GPU timestamps disjoint.");
    return;
  }
  UINT64 frame_start_ts = 0u;
  UINT64 frame_end_ts = 0u;
  const HRESULT frame_start_result = ctx->GetData(pool.frame_start, &frame_start_ts, sizeof(frame_start_ts),
                                                  D3D11_ASYNC_GETDATA_DONOTFLUSH);
  const HRESULT frame_end_result = ctx->GetData(pool.frame_end, &frame_end_ts, sizeof(frame_end_ts),
                                                D3D11_ASYNC_GETDATA_DONOTFLUSH);
  if (frame_start_result == S_FALSE || frame_end_result == S_FALSE) {
    wait_more();
    return;
  }
  if (frame_start_result != S_OK || frame_end_result != S_OK) {
    fail_harvest("Deep profile failed: could not read frame timestamps.");
    return;
  }
  const uint32_t pass_count = static_cast<uint32_t>(std::min<size_t>(passes.size(), MAX_PASSES));
  std::vector<UINT64> pass_start_ts(pass_count, 0u);
  std::vector<D3D11_QUERY_DATA_PIPELINE_STATISTICS> pass_stats(pass_count);
  bool pending = false;
  bool read_failed = false;
  for (uint32_t index = 0u; index < pass_count; ++index) {
    const HRESULT timestamp_result = ctx->GetData(pool.pass_timestamps[index], &pass_start_ts[index],
                                                  sizeof(pass_start_ts[index]), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (timestamp_result == S_FALSE) {
      pending = true;
      break;
    }
    if (timestamp_result != S_OK) {
      read_failed = true;
      break;
    }
    const HRESULT stats_result = ctx->GetData(pool.pass_statistics[index], &pass_stats[index],
                                              sizeof(pass_stats[index]), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (stats_result == S_FALSE) {
      pending = true;
      break;
    }
    if (stats_result != S_OK) {
      read_failed = true;
      break;
    }
  }
  if (pending) {
    wait_more();
    return;
  }
  if (read_failed) {
    fail_harvest("Deep profile failed: could not read pass queries.");
    return;
  }
  const double timestamp_frequency = static_cast<double>(disjoint_data.Frequency);
  double frame_gpu_ms = 0.0;
  if (frame_end_ts >= frame_start_ts) {
    frame_gpu_ms = static_cast<double>(frame_end_ts - frame_start_ts) * 1000.0 / timestamp_frequency;
  }
  for (uint32_t index = 0u; index < pass_count; ++index) {
    const UINT64 next_ts = ((index + 1u < pass_count) ? pass_start_ts[index + 1u] : frame_end_ts);
    auto& pass = passes[index];
    if (next_ts >= pass_start_ts[index]) {
      pass.gpu_ms = static_cast<double>(next_ts - pass_start_ts[index]) * 1000.0 / timestamp_frequency;
    }
    pass.vs_invocations = pass_stats[index].VSInvocations;
    pass.primitives = pass_stats[index].IAPrimitives;
    pass.ps_invocations = pass_stats[index].PSInvocations;
    pass.cs_invocations = pass_stats[index].CSInvocations;
  }

  const auto format_name = [](DXGI_FORMAT format) -> std::string {
    switch (format) {
      case DXGI_FORMAT_UNKNOWN:
        return "UNKNOWN";
      case DXGI_FORMAT_R8G8B8A8_UNORM:
        return "R8G8B8A8_UNORM";
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return "R8G8B8A8_UNORM_SRGB";
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return "R16G16B16A16_FLOAT";
      case DXGI_FORMAT_R16G16B16A16_UNORM:
        return "R16G16B16A16_UNORM";
      case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return "R32G32B32A32_FLOAT";
      case DXGI_FORMAT_R11G11B10_FLOAT:
        return "R11G11B10_FLOAT";
      case DXGI_FORMAT_R10G10B10A2_UNORM:
        return "R10G10B10A2_UNORM";
      case DXGI_FORMAT_R8_UNORM:
        return "R8_UNORM";
      case DXGI_FORMAT_R8G8_UNORM:
        return "R8G8_UNORM";
      case DXGI_FORMAT_R16_UNORM:
        return "R16_UNORM";
      case DXGI_FORMAT_R16_FLOAT:
        return "R16_FLOAT";
      case DXGI_FORMAT_R16G16_FLOAT:
        return "R16G16_FLOAT";
      case DXGI_FORMAT_R16G16_UNORM:
        return "R16G16_UNORM";
      case DXGI_FORMAT_R32_FLOAT:
        return "R32_FLOAT";
      case DXGI_FORMAT_R32_UINT:
        return "R32_UINT";
      case DXGI_FORMAT_R32G32_FLOAT:
        return "R32G32_FLOAT";
      case DXGI_FORMAT_D32_FLOAT:
        return "D32_FLOAT";
      case DXGI_FORMAT_D24_UNORM_S8_UINT:
        return "D24_UNORM_S8_UINT";
      case DXGI_FORMAT_D16_UNORM:
        return "D16_UNORM";
      default:
        return std::format("DXGI_FORMAT_{}", static_cast<uint32_t>(format));
    }
  };
  struct ShaderSummary {
    bool is_compute = false;
    uint32_t hash = 0u;
    uint32_t spans = 0u;
    uint32_t draws = 0u;
    double gpu_ms = 0.0;
    double cpu_ms = 0.0;
    uint64_t ps_invocations = 0u;
    uint64_t vs_invocations = 0u;
    uint64_t primitives = 0u;
    uint64_t pixel_area = 0u;
  };
  std::unordered_map<uint64_t, ShaderSummary> summaries_by_key;
  summaries_by_key.reserve(pass_count);
  for (const auto& pass : passes) {
    uint64_t key = pass.shader_hash;
    if (pass.is_compute) {
      key |= (1ull << 63u);
    }
    auto& summary = summaries_by_key[key];
    summary.is_compute = pass.is_compute;
    summary.hash = pass.shader_hash;
    summary.spans += 1u;
    summary.draws += pass.draws;
    summary.gpu_ms += pass.gpu_ms;
    summary.cpu_ms += pass.cpu_ms;
    summary.ps_invocations += pass.ps_invocations;
    summary.vs_invocations += pass.vs_invocations;
    summary.primitives += pass.primitives;
    summary.pixel_area += static_cast<uint64_t>(pass.vp_w) * static_cast<uint64_t>(pass.vp_h);
  }
  std::vector<ShaderSummary> summaries;
  summaries.reserve(summaries_by_key.size());
  for (const auto& [key, summary] : summaries_by_key) {
    (void)key;
    summaries.push_back(summary);
  }
  std::sort(summaries.begin(), summaries.end(), [](const ShaderSummary& left, const ShaderSummary& right) {
    return left.gpu_ms > right.gpu_ms;
  });
  if (summaries.size() > TOP_SHADER_COUNT) {
    summaries.resize(TOP_SHADER_COUNT);
  }

  const uint64_t clears = counters.clears_rtv + counters.clears_dsv;
  const uint64_t copies = counters.copies_resource + counters.copies_texture_region;
  const uint64_t maps = counters.maps_discard + counters.maps_read + counters.maps_other;
  std::string report = std::format(
      "=== Falcom Engine+ Deep Frame Profile ===\n"
      "game: {}\n"
      "frame_gpu_ms: {:.3f}  frame_cpu_ms: {:.3f}  passes: {} (overflow={})\n"
      "api: draws={} indexed={} indirect={} dispatches={} clears={} copies={} maps={} (discard={} read={} other={}) updates={} bind_pipeline={} (redundant={})\n",
      game_tag, frame_gpu_ms, frame_cpu_ms, pass_count, counters.pass_overflow, counters.draws,
      counters.indexed, counters.indirect, counters.dispatches, clears, copies, maps, counters.maps_discard,
      counters.maps_read, counters.maps_other, counters.updates, counters.bind_pipeline_total,
      counters.bind_pipeline_redundant);
  if (!map_reads.empty()) {
    report += "map_reads:";
    for (const auto& ev : map_reads) {
      report += std::format(" [pass=#{} size={}]", ev.pass_index, ev.size);
    }
    report += "\n";
  }
  report += std::format("\nTop {} Slowest Shaders:\n", summaries.size());
  const auto format_hash = [](uint32_t hash) -> std::string {
    if (hash == GROUP_HASH_GBUFFER) return "GBUFFER_GP";
    if (hash == GROUP_HASH_SHADOW) return "SHADOW_GRP";
    return std::format("0x{:08X}", hash);
  };
  for (size_t index = 0u; index < summaries.size(); ++index) {
    const auto& summary = summaries[index];
    ShaderDxbcStats stats{};
    {
      const std::shared_lock lock(g_registry.mutex);
      if (const auto it = g_registry.by_hash.find(summary.hash); it != g_registry.by_hash.end()) {
        stats = it->second;
      }
    }
    const double overdraw = (summary.pixel_area > 0u
        ? static_cast<double>(summary.ps_invocations) / static_cast<double>(summary.pixel_area)
        : 0.0);
    report += std::format(
        "  {:>2}. {} {} spans={} draws={} gpu_ms={:.3f} cpu_ms={:.3f} PS_invoc={} overdraw_x={:.2f} VS_invoc={} prims={} dcl_temps={} insts={} tex={} trans={} disc={} loop={} srvs={} cbvs={}\n",
        index + 1u, (summary.is_compute ? "CS" : "PS"), format_hash(summary.hash), summary.spans, summary.draws,
        summary.gpu_ms, summary.cpu_ms, summary.ps_invocations, overdraw, summary.vs_invocations,
        summary.primitives, stats.dcl_temps, stats.total_insts, stats.tex_ops, stats.transcendental_ops,
        stats.discard_ops, stats.loop_ops, stats.srv_count, stats.cbv_count);
  }
  report += std::format("\nPass Timeline ({} passes):\n", pass_count);
  for (uint32_t index = 0u; index < pass_count; ++index) {
    const auto& pass = passes[index];
    const double overdraw = ((pass.vp_w > 0u && pass.vp_h > 0u)
        ? static_cast<double>(pass.ps_invocations)
              / (static_cast<double>(pass.vp_w) * static_cast<double>(pass.vp_h))
        : 0.0);
    const std::string rtv_format = (pass.rtv_count > 0u ? format_name(pass.primary_rtv_format)
                                                        : std::string("-"));
    report += std::format(
        "  #{:>3} | {} {} | {}x{} | RTV={}({}) DSV={} | draws={} | gpu_ms={:.3f} | cpu_ms={:.3f} | PS_invoc={} ({:.2f}x) | VS_invoc={} | prims={}\n",
        index, (pass.is_compute ? "CS" : "PS"), format_hash(pass.shader_hash), pass.vp_w, pass.vp_h, pass.rtv_count,
        rtv_format, (pass.has_dsv ? "Y" : "N"), pass.draws, pass.gpu_ms, pass.cpu_ms,
        pass.ps_invocations, overdraw, pass.vs_invocations, pass.primitives);
  }
  bool copied = false;
  if (OpenClipboard(nullptr) != FALSE) {
    if (EmptyClipboard() != FALSE) {
      HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, report.size() + 1u);
      if (memory != nullptr) {
        auto* data = static_cast<char*>(GlobalLock(memory));
        if (data != nullptr) {
          std::memcpy(data, report.c_str(), report.size() + 1u);
          GlobalUnlock(memory);
          copied = SetClipboardData(CF_TEXT, memory) != nullptr;
        }
        if (!copied) {
          GlobalFree(memory);
        }
      }
    }
    CloseClipboard();
  }
  std::string status_text;
  if (copied) {
    status_text = std::format("Copied ({} passes, {:.2f} ms, {} chars)", pass_count, frame_gpu_ms,
                              report.size());
  } else {
    status_text = std::format("Report built ({} passes, {:.2f} ms); clipboard unavailable", pass_count,
                              frame_gpu_ms);
  }
  QueryPool released = {};
  {
    const std::unique_lock lock(g_state.mutex);
    released = g_state.pool;
    g_state.pool = QueryPool{};
    g_state.passes.clear();
    g_state.frame_gpu_ms = frame_gpu_ms;
    g_state.frame_cpu_ms = frame_cpu_ms;
    g_state.status = status_text;
  }
  ReleaseQueryPool(&released);
  g_phase.store(static_cast<uint8_t>(Phase::IDLE), std::memory_order_relaxed);
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  g_phase.store(static_cast<uint8_t>(Phase::IDLE), std::memory_order_relaxed);
  QueryPool released = {};
  {
    const std::unique_lock lock(g_state.mutex);
    released = g_state.pool;
    g_state.pool = QueryPool{};
    g_state.passes.clear();
    g_state.counters = ApiCounters{};
    g_state.current_key = PassKey{};
    g_state.has_current_key = false;
    g_state.harvest_frames = 0u;
    g_state.frame_gpu_ms = 0.0;
    g_state.frame_cpu_ms = 0.0;
    g_state.status = "Ready";
    g_state.game_tag.clear();
  }
  {
    const std::unique_lock lock(g_active.mutex);
    g_active.by_cmd_list.clear();
  }
  {
    const std::unique_lock lock(g_registry.mutex);
    g_registry.by_pipeline.clear();
  }
  ReleaseQueryPool(&released);
}

}  // namespace falcom_opt::deep_profile
