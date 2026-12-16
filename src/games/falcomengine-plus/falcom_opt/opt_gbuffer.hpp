#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/pipeline.hpp"
#include "../world/contract/dxbc_patch.hpp"
#include "../world/contract/dxbc_reflect.hpp"
#include "../world/contract/shader_contract.hpp"
#include "./opt_report.hpp"

namespace falcom_opt::gbuffer {

inline constexpr uint32_t MAX_PREDICATE_KEYS = 512u;
inline constexpr uint64_t PRUNE_UNUSED_FRAMES = 60u;
inline constexpr uint32_t REFRESH_PERIOD = 8u;
inline constexpr uint32_t CAMERA_REFRESH_FRAMES = 2u;
inline constexpr size_t CAMERA_TRACKED_LIMIT = 8u;
inline constexpr size_t CAMERA_FLOAT_LIMIT = 128u;
inline constexpr float CAMERA_VIEW_PROJ_THRESHOLD = 0.005f;
inline constexpr uint32_t OPCODE_DISCARD = 0x0Du;
inline constexpr uint32_t OPCODE_NOP = 0x38u;
inline constexpr uint32_t DCL_GLOBAL_FLAG_FORCE_EARLY_DEPTH_STENCIL = 1u << 13u;

inline float g_earlyz_setting = 1.f;
inline std::atomic<bool> g_earlyz_enabled{true};
inline float g_predication_setting = 1.f;
inline std::atomic<bool> g_predication_enabled{true};

inline void SyncEnabled() {
  g_earlyz_enabled.store(g_earlyz_setting >= 0.5f, std::memory_order_relaxed);
  g_predication_enabled.store(g_predication_setting >= 0.5f, std::memory_order_relaxed);
}

struct PipelineEntry {
  bool skinned_vs = false;
  bool has_earlyz = false;
  bool creating = false;
  bool failed = false;
  std::vector<uint8_t> bytes;
  ID3D11PixelShader* shader = nullptr;
  uint64_t device_native = 0u;
};

struct ActiveStage {
  bool skinned_vs = false;
  bool ps_earlyz = false;
  uint64_t vs_pipeline = 0u;
  uint64_t ps_pipeline = 0u;
};

struct PredicateKey {
  uint64_t vs_handle = 0u;
  uint64_t ps_handle = 0u;
  uint32_t index_count = 0u;
  uint32_t first_index = 0u;
  int32_t vertex_offset = 0;
  uint32_t occurrence = 0u;

  bool operator==(const PredicateKey& other) const {
    return vs_handle == other.vs_handle && ps_handle == other.ps_handle && index_count == other.index_count
        && first_index == other.first_index && vertex_offset == other.vertex_offset
        && occurrence == other.occurrence;
  }
};

struct PredicateKeyHash {
  size_t operator()(const PredicateKey& key) const {
    uint64_t hash = key.vs_handle;
    const auto mix = [&hash](uint64_t value) {
      hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6u) + (hash >> 2u);
    };
    mix(key.ps_handle);
    mix((static_cast<uint64_t>(key.index_count) << 32u) | key.first_index);
    mix(static_cast<uint32_t>(key.vertex_offset));
    mix(key.occurrence);
    return static_cast<size_t>(hash);
  }
};

struct PredicateSlot {
  ID3D11Predicate* queries[2] = {nullptr, nullptr};
  bool creating = false;
  bool failed = false;
  uint64_t last_frame = std::numeric_limits<uint64_t>::max();
  bool has_query_result = false;
  uint64_t key_hash = 0u;
};

struct FrameCounters {
  uint64_t earlyz_draws = 0u;
  uint64_t predicated = 0u;
  uint64_t refreshed = 0u;
};

struct GbufferState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, PipelineEntry> pipelines;
  std::unordered_map<uint64_t, ActiveStage> active;
  std::unordered_map<PredicateKey, PredicateSlot, PredicateKeyHash> predicates;
  std::unordered_map<PredicateKey, uint32_t, PredicateKeyHash> occurrences;
  FrameCounters frame;
  FrameCounters last_frame;
  uint64_t frame_index = 0u;
  bool camera_probed = false;
  bool last_camera_valid = false;
  uint32_t camera_refresh_frames = 0u;
  bool has_prev_view = false;
  std::array<float, 16> prev_view = {};
};

inline GbufferState g_state;

struct CameraState {
  mutable std::shared_mutex mutex;
  std::array<uint64_t, CAMERA_TRACKED_LIMIT> tracked_buffers = {};
  std::array<size_t, CAMERA_TRACKED_LIMIT> tracked_floats = {};
  std::array<std::array<float, CAMERA_FLOAT_LIMIT>, CAMERA_TRACKED_LIMIT> contents = {};
  std::array<size_t, CAMERA_TRACKED_LIMIT> content_floats = {};
  uint64_t mapped_buffer = 0u;
  void* mapped_data = nullptr;
  size_t mapped_floats = 0u;
};

inline CameraState g_camera_state;
inline std::atomic<size_t> g_camera_tracked_count{0u};

inline size_t FindCameraBufferLocked(const CameraState& camera, uint64_t handle) {
  const size_t count = g_camera_tracked_count.load(std::memory_order_relaxed);
  for (size_t index = 0u; index < count; ++index) {
    if (camera.tracked_buffers[index] == handle) return index;
  }
  return CAMERA_TRACKED_LIMIT;
}

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  namespace dxbc = falcom_world::dxbc;
  namespace contract = falcom_world::contract;
  bool skinned_vs = false;
  bool has_earlyz = false;
  std::vector<uint8_t> companion_bytes;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const auto& subobject = subobjects[index];
    const bool is_vertex = subobject.type == reshade::api::pipeline_subobject_type::vertex_shader;
    const bool is_pixel = subobject.type == reshade::api::pipeline_subobject_type::pixel_shader;
    if ((!is_vertex && !is_pixel) || subobject.count == 0u || subobject.data == nullptr) continue;
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;
    const auto reflection = dxbc::Parse(desc->code, desc->code_size);
    if (!reflection.valid) continue;
    if (is_vertex) {
      const auto* instances = reflection.FindResource(dxbc::kInputStructured, contract::kInstanceSlot);
      if (instances == nullptr || !reflection.HasInput("POSITION", 0u)) continue;
      if (contract::ClassifyVertexShader(reflection) == contract::VsClass::Skinned
          || contract::ClassifyVertexMotion(reflection) == contract::VsClass::Skinned) {
        skinned_vs = true;
      }
      continue;
    }
    if (contract::ClassifyPixelShader(reflection) != contract::PsClass::Opaque || !reflection.has_discard
        || reflection.outputs.size() < 3u) {
      continue;
    }
    const auto* code = static_cast<const uint8_t*>(desc->code);
    dxbc::internal::Span program;
    if (!dxbc::internal::ProgramChunk(code, desc->code_size, &program)) continue;
    auto decoded = dxbc::Decode(program);
    if (!decoded.valid) continue;
    if (dxbc::FirstTokenMismatch(program, dxbc::Encode(decoded)) != dxbc::TOKENS_IDENTICAL) continue;
    bool global_flags_found = false;
    uint32_t discard_count = 0u;
    for (auto& instruction : decoded.instructions) {
      if (instruction.declaration) {
        if (instruction.Opcode() == dxbc::OPCODE_DCL_GLOBAL_FLAGS) {
          instruction.opcode_token |= DCL_GLOBAL_FLAG_FORCE_EARLY_DEPTH_STENCIL;
          global_flags_found = true;
        }
        continue;
      }
      if (instruction.Opcode() == OPCODE_DISCARD) {
        instruction.opcode_token = (1u << 24u) | OPCODE_NOP;
        instruction.extended_opcode_tokens.clear();
        instruction.operands.clear();
        instruction.declaration_tokens.clear();
        discard_count += 1u;
      }
    }
    if (discard_count == 0u) continue;
    if (!global_flags_found) {
      decoded.instructions.insert(
          decoded.instructions.begin(),
          dxbc::Instruction{.opcode_token =
                                (1u << 24u) | dxbc::OPCODE_DCL_GLOBAL_FLAGS
                                | DCL_GLOBAL_FLAG_FORCE_EARLY_DEPTH_STENCIL,
                            .declaration = true});
    }
    const auto tokens = dxbc::Encode(decoded);
    const size_t program_offset = static_cast<size_t>(program.data() - code);
    const size_t program_size = tokens.size() * 4u;
    const ptrdiff_t program_delta =
        static_cast<ptrdiff_t>(program_size) - static_cast<ptrdiff_t>(program.size());
    std::vector<uint8_t> patched(code, code + program_offset);
    const auto* token_bytes = reinterpret_cast<const uint8_t*>(tokens.data());
    patched.insert(patched.end(), token_bytes, token_bytes + program_size);
    patched.insert(patched.end(), code + program_offset + program.size(), code + desc->code_size);
    const auto write32 = [&patched](size_t offset, uint32_t value) {
      std::memcpy(patched.data() + offset, &value, 4u);
    };
    const dxbc::internal::Span container(code, desc->code_size);
    uint32_t chunk_count = 0u;
    if (!container.Read32(28u, &chunk_count) || chunk_count > 64u) continue;
    bool chunks_ok = true;
    for (uint32_t chunk = 0u; chunk < chunk_count; ++chunk) {
      uint32_t chunk_offset = 0u;
      if (!container.Read32(32u + 4u * chunk, &chunk_offset)) {
        chunks_ok = false;
        break;
      }
      if (chunk_offset > program_offset) {
        write32(32u + 4u * chunk,
                static_cast<uint32_t>(static_cast<ptrdiff_t>(chunk_offset) + program_delta));
      }
    }
    if (!chunks_ok) continue;
    write32(program_offset - 4u, static_cast<uint32_t>(program_size));
    write32(24u, static_cast<uint32_t>(patched.size()));
    std::array<uint8_t, dxbc::CHECKSUM_SIZE> checksum = {};
    if (!dxbc::ComputeHash(patched.data(), patched.size(), &checksum)) continue;
    std::memcpy(patched.data() + dxbc::CHECKSUM_OFFSET, checksum.data(), dxbc::CHECKSUM_SIZE);
    has_earlyz = true;
    companion_bytes = std::move(patched);
  }
  if (!skinned_vs && !has_earlyz) return;
  const std::unique_lock lock(g_state.mutex);
  auto& entry = g_state.pipelines[info->pipeline.handle];
  if (skinned_vs) {
    entry.skinned_vs = true;
  }
  if (has_earlyz && !entry.has_earlyz) {
    entry.has_earlyz = true;
    entry.bytes = std::move(companion_bytes);
    entry.creating = false;
    entry.failed = false;
  }
}

inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0u) return;
  ID3D11PixelShader* shader = nullptr;
  {
    const std::unique_lock lock(g_state.mutex);
    const auto it = g_state.pipelines.find(pipeline.handle);
    if (it == g_state.pipelines.end()) return;
    shader = it->second.shader;
    g_state.pipelines.erase(it);
    for (auto& [native_key, active] : g_state.active) {
      (void)native_key;
      if (active.vs_pipeline == pipeline.handle) {
        active.skinned_vs = false;
        active.vs_pipeline = 0u;
      }
      if (active.ps_pipeline == pipeline.handle) {
        active.ps_earlyz = false;
        active.ps_pipeline = 0u;
      }
    }
  }
  if (shader != nullptr) {
    shader->Release();
  }
}

inline void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if (cmd_list == nullptr) return;
  const bool bind_vertex = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::vertex_shader) != 0u;
  const bool bind_pixel = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) != 0u;
  if (!bind_vertex && !bind_pixel) return;
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_state.mutex);
  auto& active = g_state.active[native_key];
  bool skinned_vs = false;
  bool earlyz = false;
  if (pipeline.handle != 0u) {
    if (const auto it = g_state.pipelines.find(pipeline.handle); it != g_state.pipelines.end()) {
      skinned_vs = it->second.skinned_vs;
      earlyz = it->second.has_earlyz;
    }
  }
  if (bind_vertex) {
    active.skinned_vs = skinned_vs;
    active.vs_pipeline = pipeline.handle;
  }
  if (bind_pixel) {
    active.ps_earlyz = earlyz;
    active.ps_pipeline = pipeline.handle;
  }
}

inline void OnMapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource resource, uint64_t offset,
                              uint64_t size, reshade::api::map_access access, void** data) {
  if (g_camera_tracked_count.load(std::memory_order_relaxed) == 0u || offset != 0u || data == nullptr
      || *data == nullptr || access == reshade::api::map_access::read_only) {
    return;
  }
  const std::unique_lock lock(g_camera_state.mutex);
  const size_t index = FindCameraBufferLocked(g_camera_state, resource.handle);
  if (index == CAMERA_TRACKED_LIMIT) return;
  g_camera_state.mapped_buffer = resource.handle;
  g_camera_state.mapped_data = *data;
  g_camera_state.mapped_floats = std::min<size_t>(
      static_cast<size_t>(std::min<uint64_t>(size, std::numeric_limits<size_t>::max()) / sizeof(float)),
      g_camera_state.tracked_floats[index]);
}

inline void OnUnmapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource resource) {
  if (g_camera_tracked_count.load(std::memory_order_relaxed) == 0u) return;
  const std::unique_lock lock(g_camera_state.mutex);
  if (g_camera_state.mapped_data == nullptr || g_camera_state.mapped_buffer != resource.handle) return;
  const size_t index = FindCameraBufferLocked(g_camera_state, resource.handle);
  if (index != CAMERA_TRACKED_LIMIT) {
    std::memcpy(g_camera_state.contents[index].data(), g_camera_state.mapped_data,
                g_camera_state.mapped_floats * sizeof(float));
    g_camera_state.content_floats[index] = g_camera_state.mapped_floats;
  }
  g_camera_state.mapped_buffer = 0u;
  g_camera_state.mapped_data = nullptr;
  g_camera_state.mapped_floats = 0u;
}

inline bool OnUpdateBufferRegion(reshade::api::device* /*device*/, const void* data, reshade::api::resource dest,
                                 uint64_t dest_offset, uint64_t size) {
  if (g_camera_tracked_count.load(std::memory_order_relaxed) == 0u || dest_offset != 0u || data == nullptr) {
    return false;
  }
  const std::unique_lock lock(g_camera_state.mutex);
  const size_t index = FindCameraBufferLocked(g_camera_state, dest.handle);
  if (index == CAMERA_TRACKED_LIMIT) return false;
  const size_t floats = std::min<size_t>(
      static_cast<size_t>(std::min<uint64_t>(size, std::numeric_limits<size_t>::max()) / sizeof(float)),
      g_camera_state.tracked_floats[index]);
  std::memcpy(g_camera_state.contents[index].data(), data, floats * sizeof(float));
  g_camera_state.content_floats[index] = floats;
  return false;
}

inline ID3D11PixelShader* ResolveEarlyZCompanion(reshade::api::device* device, uint64_t pipeline_handle) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11 || pipeline_handle == 0u) {
    return nullptr;
  }
  const uint64_t device_native = device->get_native();
  std::vector<uint8_t> bytes;
  {
    const std::unique_lock lock(g_state.mutex);
    const auto it = g_state.pipelines.find(pipeline_handle);
    if (it == g_state.pipelines.end()) return nullptr;
    auto& entry = it->second;
    if (!entry.has_earlyz || entry.failed) return nullptr;
    if (entry.shader != nullptr) return entry.shader;
    if (entry.creating || entry.bytes.empty()) return nullptr;
    entry.creating = true;
    bytes = entry.bytes;
  }
  auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device_native));  // NOLINT(performance-no-int-to-ptr)
  ID3D11PixelShader* created = nullptr;
  const bool created_ok = native_device != nullptr
      && SUCCEEDED(native_device->CreatePixelShader(bytes.data(), bytes.size(), nullptr, &created));
  bool stored = false;
  {
    const std::unique_lock lock(g_state.mutex);
    const auto it = g_state.pipelines.find(pipeline_handle);
    if (it != g_state.pipelines.end()) {
      auto& entry = it->second;
      entry.creating = false;
      if (created_ok && created != nullptr) {
        entry.shader = created;
        entry.device_native = device_native;
        stored = true;
      } else {
        entry.failed = true;
        entry.bytes.clear();
      }
    }
  }
  if (!stored) {
    if (created != nullptr) {
      created->Release();
    }
    return nullptr;
  }
  return created;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  if (cmd_list == nullptr) return false;
  const uint64_t native_key = cmd_list->get_native();
  ActiveStage active{};
  {
    const std::shared_lock lock(g_state.mutex);
    if (const auto it = g_state.active.find(native_key); it != g_state.active.end()) {
      active = it->second;
    }
  }
  const bool earlyz_wanted = g_earlyz_enabled.load(std::memory_order_relaxed) && active.ps_earlyz;
  const bool pred_wanted = g_predication_enabled.load(std::memory_order_relaxed) && active.skinned_vs;
  if (!earlyz_wanted && !pred_wanted) return false;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(native_key));  // NOLINT(performance-no-int-to-ptr)
  if (ctx == nullptr) return false;
  ID3D11RenderTargetView* rtvs[4] = {};
  ID3D11DepthStencilView* dsv = nullptr;
  ctx->OMGetRenderTargets(4u, rtvs, &dsv);
  uint32_t rtv_count = 0u;
  for (auto* rtv : rtvs) {
    if (rtv != nullptr) {
      rtv_count += 1u;
    }
  }
  const bool gbuffer_target = rtv_count >= 3u && dsv != nullptr;
  for (auto* rtv : rtvs) {
    if (rtv != nullptr) {
      rtv->Release();
    }
  }
  if (dsv != nullptr) {
    dsv->Release();
  }
  if (!gbuffer_target) return false;

  ID3D11PixelShader* prev_ps = nullptr;
  bool earlyz_bound = false;
  if (earlyz_wanted) {
    if (ID3D11PixelShader* companion = ResolveEarlyZCompanion(device, active.ps_pipeline);
        companion != nullptr) {
      ctx->PSGetShader(&prev_ps, nullptr, nullptr);
      ctx->PSSetShader(companion, nullptr, 0u);
      earlyz_bound = true;
    }
  }

  ID3D11Predicate* cur_query = nullptr;
  ID3D11Predicate* prev_query = nullptr;
  bool can_predicate = false;
  bool use_prev = false;
  bool refreshed = false;
  if (pred_wanted && active.vs_pipeline != 0u) {
    bool probe_camera = false;
    {
      const std::shared_lock lock(g_state.mutex);
      probe_camera = !g_state.camera_probed;
    }
    if (probe_camera) {
      std::array<float, 16> view_mtx = {};
      bool camera_valid = false;
      ID3D11Buffer* scene_cb = nullptr;
      ctx->VSGetConstantBuffers(0u, 1u, &scene_cb);
      if (scene_cb != nullptr) {
        D3D11_BUFFER_DESC cb_desc = {};
        scene_cb->GetDesc(&cb_desc);
        const uint64_t handle = reinterpret_cast<uint64_t>(scene_cb);
        // cb_scene.view_g starts at offset 0 and has no TAA projection jitter.
        constexpr size_t VIEW_FLOAT_OFFSET = 0u;
        {
          const std::unique_lock camera_lock(g_camera_state.mutex);
          size_t camera_index = FindCameraBufferLocked(g_camera_state, handle);
          if (camera_index == CAMERA_TRACKED_LIMIT) {
            const size_t count = g_camera_tracked_count.load(std::memory_order_relaxed);
            if (count < CAMERA_TRACKED_LIMIT) {
              camera_index = count;
              g_camera_state.tracked_buffers[count] = handle;
              g_camera_state.tracked_floats[count] =
                  std::min<size_t>(static_cast<size_t>(cb_desc.ByteWidth) / sizeof(float), CAMERA_FLOAT_LIMIT);
              g_camera_state.content_floats[count] = 0u;
              g_camera_tracked_count.store(count + 1u, std::memory_order_relaxed);
            }
          }
          if (camera_index != CAMERA_TRACKED_LIMIT
              && g_camera_state.content_floats[camera_index] >= VIEW_FLOAT_OFFSET + 16u) {
            std::memcpy(view_mtx.data(), g_camera_state.contents[camera_index].data() + VIEW_FLOAT_OFFSET,
                        sizeof(float) * 16u);
            camera_valid = true;
          }
        }
        scene_cb->Release();
      }
      const std::unique_lock lock(g_state.mutex);
      g_state.camera_probed = true;
      g_state.last_camera_valid = camera_valid;
      if (!camera_valid) {
        g_state.camera_refresh_frames = CAMERA_REFRESH_FRAMES;
      } else {
        if (!g_state.has_prev_view) {
          g_state.camera_refresh_frames = CAMERA_REFRESH_FRAMES;
        } else {
          float delta = 0.f;
          bool finite = true;
          for (size_t element = 0u; element < view_mtx.size(); ++element) {
            const float diff = std::abs(view_mtx[element] - g_state.prev_view[element]);
            if (!std::isfinite(diff)) {
              finite = false;
            } else if (diff > delta) {
              delta = diff;
            }
          }
          if (!finite || delta > CAMERA_VIEW_PROJ_THRESHOLD) {
            g_state.camera_refresh_frames = CAMERA_REFRESH_FRAMES;
          }
        }
        g_state.prev_view = view_mtx;
        g_state.has_prev_view = true;
      }
    }

    PredicateKey key = {
        .vs_handle = active.vs_pipeline,
        .ps_handle = active.ps_pipeline,
        .index_count = index_count,
        .first_index = first_index,
        .vertex_offset = vertex_offset,
        .occurrence = 0u,
    };
    bool create_queries = false;
    {
      const std::unique_lock lock(g_state.mutex);
      auto& occurrence = g_state.occurrences[key];
      key.occurrence = occurrence;
      occurrence += 1u;
      auto it = g_state.predicates.find(key);
      if (it == g_state.predicates.end()) {
        if (g_state.predicates.size() < MAX_PREDICATE_KEYS) {
          PredicateSlot new_slot{};
          new_slot.key_hash = static_cast<uint64_t>(PredicateKeyHash{}(key));
          new_slot.creating = true;
          it = g_state.predicates.emplace(key, new_slot).first;
          create_queries = true;
        }
      } else {
        auto& slot = it->second;
        if (!slot.failed && slot.queries[0] != nullptr) {
          const uint64_t frame = g_state.frame_index;
          const bool cadence = ((frame + slot.key_hash) % REFRESH_PERIOD) == 0u;
          const bool refresh = !slot.has_query_result || cadence || g_state.camera_refresh_frames > 0u;
          cur_query = slot.queries[0];
          prev_query = slot.queries[0];
          use_prev = !refresh;
          refreshed = refresh;
          can_predicate = true;
          slot.last_frame = frame;
          if (refresh) {
            slot.has_query_result = true;
          }
        }
      }
    }
    if (create_queries) {
      auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
      const D3D11_QUERY_DESC query_desc = {
          .Query = D3D11_QUERY_OCCLUSION_PREDICATE,
          .MiscFlags = D3D11_QUERY_MISC_PREDICATEHINT,
      };
      ID3D11Predicate* created_queries[2] = {nullptr, nullptr};
      bool created_ok = native_device != nullptr;
      if (created_ok) {
        created_ok = SUCCEEDED(native_device->CreatePredicate(&query_desc, &created_queries[0]));
      }
      if (created_ok) {
        created_ok = SUCCEEDED(native_device->CreatePredicate(&query_desc, &created_queries[1]));
      }
      if (!created_ok) {
        if (created_queries[0] != nullptr) {
          created_queries[0]->Release();
        }
        if (created_queries[1] != nullptr) {
          created_queries[1]->Release();
        }
        created_queries[0] = nullptr;
        created_queries[1] = nullptr;
      }
      bool stored = false;
      {
        const std::unique_lock lock(g_state.mutex);
        const auto it = g_state.predicates.find(key);
        if (it != g_state.predicates.end()) {
          auto& slot = it->second;
          slot.creating = false;
          if (created_ok) {
            slot.queries[0] = created_queries[0];
            slot.queries[1] = created_queries[1];
            cur_query = slot.queries[0];
            prev_query = slot.queries[0];
            use_prev = false;
            refreshed = true;
            can_predicate = true;
            slot.last_frame = g_state.frame_index;
            slot.has_query_result = true;
            stored = true;
          } else {
            slot.failed = true;
          }
        }
      }
      if (created_ok && !stored) {
        if (created_queries[0] != nullptr) {
          created_queries[0]->Release();
        }
        if (created_queries[1] != nullptr) {
          created_queries[1]->Release();
        }
      }
    }
  }
  if (!earlyz_bound && !can_predicate) return false;
  bool predicated = false;
  if (can_predicate) {
    if (use_prev) {
      ctx->SetPredication(prev_query, FALSE);
      predicated = true;
    } else {
      ctx->Begin(cur_query);
    }
  }
  ctx->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
  if (can_predicate) {
    if (use_prev) {
      ctx->SetPredication(nullptr, FALSE);
    } else {
      ctx->End(cur_query);
    }
  }
  if (earlyz_bound) {
    ctx->PSSetShader(prev_ps, nullptr, 0u);
    if (prev_ps != nullptr) {
      prev_ps->Release();
    }
  }
  {
    const std::unique_lock lock(g_state.mutex);
    if (earlyz_bound) {
      g_state.frame.earlyz_draws += 1u;
    }
    if (predicated) {
      g_state.frame.predicated += 1u;
    }
    if (refreshed) {
      g_state.frame.refreshed += 1u;
    }
  }
  return true;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource buffer, uint64_t offset, uint32_t /*draw_count*/,
                                     uint32_t /*stride*/) {
  if (cmd_list == nullptr) return false;
  if (type != reshade::api::indirect_command::draw && type != reshade::api::indirect_command::draw_indexed) {
    return false;
  }
  if (!g_earlyz_enabled.load(std::memory_order_relaxed)) return false;
  const uint64_t native_key = cmd_list->get_native();
  ActiveStage active{};
  {
    const std::shared_lock lock(g_state.mutex);
    if (const auto it = g_state.active.find(native_key); it != g_state.active.end()) {
      active = it->second;
    }
  }
  if (!active.ps_earlyz) return false;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(native_key));  // NOLINT(performance-no-int-to-ptr)
  if (ctx == nullptr) return false;
  auto* native_buffer = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(buffer.handle));  // NOLINT(performance-no-int-to-ptr)
  if (native_buffer == nullptr) return false;
  ID3D11RenderTargetView* rtvs[4] = {};
  ID3D11DepthStencilView* dsv = nullptr;
  ctx->OMGetRenderTargets(4u, rtvs, &dsv);
  uint32_t rtv_count = 0u;
  for (auto* rtv : rtvs) {
    if (rtv != nullptr) {
      rtv_count += 1u;
    }
  }
  const bool gbuffer_target = rtv_count >= 3u && dsv != nullptr;
  for (auto* rtv : rtvs) {
    if (rtv != nullptr) {
      rtv->Release();
    }
  }
  if (dsv != nullptr) {
    dsv->Release();
  }
  if (!gbuffer_target) return false;
  ID3D11PixelShader* companion = ResolveEarlyZCompanion(device, active.ps_pipeline);
  if (companion == nullptr) return false;
  ID3D11PixelShader* prev_ps = nullptr;
  ctx->PSGetShader(&prev_ps, nullptr, nullptr);
  ctx->PSSetShader(companion, nullptr, 0u);
  if (type == reshade::api::indirect_command::draw_indexed) {
    ctx->DrawIndexedInstancedIndirect(native_buffer, static_cast<UINT>(offset));
  } else {
    ctx->DrawInstancedIndirect(native_buffer, static_cast<UINT>(offset));
  }
  ctx->PSSetShader(prev_ps, nullptr, 0u);
  if (prev_ps != nullptr) {
    prev_ps->Release();
  }
  {
    const std::unique_lock lock(g_state.mutex);
    g_state.frame.earlyz_draws += 1u;
  }
  return true;
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  SyncEnabled();
  std::vector<ID3D11Predicate*> queries_to_release;
  FrameCounters last;
  uint64_t active_keys = 0u;
  uint64_t classified_ps = 0u;
  bool cam_valid = false;
  uint32_t cam_refresh = 0u;
  {
    const std::unique_lock lock(g_state.mutex);
    g_state.last_frame = g_state.frame;
    g_state.frame = FrameCounters{};
    g_state.occurrences.clear();
    g_state.camera_probed = false;
    cam_valid = g_state.last_camera_valid;
    cam_refresh = g_state.camera_refresh_frames;
    if (g_state.camera_refresh_frames > 0u) {
      g_state.camera_refresh_frames -= 1u;
    }
    const uint64_t frame = g_state.frame_index;
    for (auto it = g_state.predicates.begin(); it != g_state.predicates.end();) {
      if (it->second.last_frame != std::numeric_limits<uint64_t>::max() && frame > it->second.last_frame
          && frame - it->second.last_frame > PRUNE_UNUSED_FRAMES) {
        if (it->second.queries[0] != nullptr) {
          queries_to_release.push_back(it->second.queries[0]);
        }
        if (it->second.queries[1] != nullptr) {
          queries_to_release.push_back(it->second.queries[1]);
        }
        it = g_state.predicates.erase(it);
      } else {
        ++it;
      }
    }
    g_state.frame_index += 1u;
    last = g_state.last_frame;
    active_keys = g_state.predicates.size();
    for (const auto& [pipeline_handle, entry] : g_state.pipelines) {
      (void)pipeline_handle;
      if (entry.has_earlyz) {
        classified_ps += 1u;
      }
    }
  }
  for (auto* query : queries_to_release) {
    if (query != nullptr) {
      query->Release();
    }
  }
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  const bool earlyz_on = g_earlyz_enabled.load(std::memory_order_relaxed);
  const bool pred_on = g_predication_enabled.load(std::memory_order_relaxed);
  const std::string section = std::format(
      "[gbuffer_opt]\n"
      "gbuffer_earlyz: {} | classified_ps={} | last_frame_draws={}\n"
      "skinned_predication: {} | active_keys={} | last_frame_predicated={} refreshed={} | cam_valid={} cam_refresh={}",
      (earlyz_on ? "on" : "off"), classified_ps, last.earlyz_draws, (pred_on ? "on" : "off"), active_keys,
      last.predicated, last.refreshed, (cam_valid ? 1 : 0), cam_refresh);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.gbuffer_opt_section = section;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  std::vector<ID3D11Predicate*> queries;
  std::vector<ID3D11PixelShader*> shaders;
  {
    const std::unique_lock lock(g_state.mutex);
    for (auto& [key, slot] : g_state.predicates) {
      (void)key;
      if (slot.queries[0] != nullptr) {
        queries.push_back(slot.queries[0]);
      }
      if (slot.queries[1] != nullptr) {
        queries.push_back(slot.queries[1]);
      }
    }
    g_state.predicates.clear();
    g_state.occurrences.clear();
    g_state.active.clear();
    for (auto& [pipeline_handle, entry] : g_state.pipelines) {
      (void)pipeline_handle;
      if (entry.shader != nullptr) {
        shaders.push_back(entry.shader);
      }
    }
    g_state.pipelines.clear();
    g_state.frame = FrameCounters{};
    g_state.last_frame = FrameCounters{};
    g_state.frame_index = 0u;
    g_state.camera_probed = false;
    g_state.last_camera_valid = false;
    g_state.camera_refresh_frames = 0u;
    g_state.has_prev_view = false;
  }
  for (auto* query : queries) {
    if (query != nullptr) {
      query->Release();
    }
  }
  for (auto* shader : shaders) {
    if (shader != nullptr) {
      shader->Release();
    }
  }
  {
    const std::unique_lock lock(g_camera_state.mutex);
    g_camera_state.tracked_buffers.fill(0u);
    g_camera_state.tracked_floats.fill(0u);
    for (auto& content : g_camera_state.contents) content.fill(0.f);
    g_camera_state.content_floats.fill(0u);
    g_camera_state.mapped_buffer = 0u;
    g_camera_state.mapped_data = nullptr;
    g_camera_state.mapped_floats = 0u;
    g_camera_tracked_count.store(0u, std::memory_order_relaxed);
  }
}

}  // namespace falcom_opt::gbuffer
