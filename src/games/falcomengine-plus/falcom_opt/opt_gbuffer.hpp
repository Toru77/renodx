#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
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
#include "./opt_state_cache.hpp"

namespace falcom_opt::gbuffer {

inline constexpr uint32_t OPCODE_DISCARD = 0x0Du;
inline constexpr uint32_t OPCODE_NOP = 0x38u;
inline constexpr uint32_t DCL_GLOBAL_FLAG_FORCE_EARLY_DEPTH_STENCIL = 1u << 13u;

inline float g_earlyz_setting = 1.f;
inline std::atomic<bool> g_earlyz_enabled{true};

inline void SyncEnabled() {
  g_earlyz_enabled.store(g_earlyz_setting >= 0.5f, std::memory_order_relaxed);
}

struct PipelineEntry {
  bool has_earlyz = false;
  bool creating = false;
  bool failed = false;
  std::vector<uint8_t> bytes;
  ID3D11PixelShader* shader = nullptr;
  uint64_t device_native = 0u;
};

struct ActiveStage {
  bool ps_earlyz = false;
  uint64_t ps_pipeline = 0u;
};

struct FrameCounters {
  uint64_t earlyz_draws = 0u;
};

struct GbufferState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, PipelineEntry> pipelines;
  std::unordered_map<uint64_t, ActiveStage> active;
  FrameCounters frame;
  FrameCounters last_frame;
};

inline GbufferState g_state;

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  namespace dxbc = falcom_world::dxbc;
  namespace contract = falcom_world::contract;
  bool has_earlyz = false;
  std::vector<uint8_t> companion_bytes;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const auto& subobject = subobjects[index];
    if (subobject.type != reshade::api::pipeline_subobject_type::pixel_shader || subobject.count == 0u
        || subobject.data == nullptr) {
      continue;
    }
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;
    const auto reflection = dxbc::Parse(desc->code, desc->code_size);
    if (!reflection.valid) continue;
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
  if (!has_earlyz) return;
  const std::unique_lock lock(g_state.mutex);
  auto& entry = g_state.pipelines[info->pipeline.handle];
  if (!entry.has_earlyz) {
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
  if (!g_earlyz_enabled.load(std::memory_order_relaxed)) return;
  if (cmd_list == nullptr
      || static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) == 0u) {
    return;
  }
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_state.mutex);
  auto& active = g_state.active[native_key];
  bool earlyz = false;
  if (pipeline.handle != 0u) {
    if (const auto it = g_state.pipelines.find(pipeline.handle); it != g_state.pipelines.end()) {
      earlyz = it->second.has_earlyz;
    }
  }
  active.ps_earlyz = earlyz;
  active.ps_pipeline = pipeline.handle;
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
  if (!g_earlyz_enabled.load(std::memory_order_relaxed)) return false;
  if (cmd_list == nullptr) return false;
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
  falcom_opt::state_cache::TargetState target_state{};
  bool gbuffer_target = false;
  if (falcom_opt::state_cache::GetTargetState(native_key, &target_state) && target_state.valid_om) {
    gbuffer_target = target_state.rtv_count >= 3u && target_state.dsv_handle != 0u;
  } else {
    ID3D11RenderTargetView* rtvs[4] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    ctx->OMGetRenderTargets(4u, rtvs, &dsv);
    uint32_t rtv_count = 0u;
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) {
        rtv_count += 1u;
      }
    }
    gbuffer_target = rtv_count >= 3u && dsv != nullptr;
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) {
        rtv->Release();
      }
    }
    if (dsv != nullptr) {
      dsv->Release();
    }
  }
  if (!gbuffer_target) return false;
  ID3D11PixelShader* companion = ResolveEarlyZCompanion(device, active.ps_pipeline);
  if (companion == nullptr) return false;
  ID3D11PixelShader* prev_ps = nullptr;
  ctx->PSGetShader(&prev_ps, nullptr, nullptr);
  ctx->PSSetShader(companion, nullptr, 0u);
  ctx->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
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

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource buffer, uint64_t offset, uint32_t /*draw_count*/,
                                     uint32_t /*stride*/) {
  if (!g_earlyz_enabled.load(std::memory_order_relaxed)) return false;
  if (cmd_list == nullptr) return false;
  if (type != reshade::api::indirect_command::draw && type != reshade::api::indirect_command::draw_indexed) {
    return false;
  }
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
  falcom_opt::state_cache::TargetState target_state{};
  bool gbuffer_target = false;
  if (falcom_opt::state_cache::GetTargetState(native_key, &target_state) && target_state.valid_om) {
    gbuffer_target = target_state.rtv_count >= 3u && target_state.dsv_handle != 0u;
  } else {
    ID3D11RenderTargetView* rtvs[4] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    ctx->OMGetRenderTargets(4u, rtvs, &dsv);
    uint32_t rtv_count = 0u;
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) {
        rtv_count += 1u;
      }
    }
    gbuffer_target = rtv_count >= 3u && dsv != nullptr;
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) {
        rtv->Release();
      }
    }
    if (dsv != nullptr) {
      dsv->Release();
    }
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
  FrameCounters last;
  uint64_t classified_ps = 0u;
  {
    const std::unique_lock lock(g_state.mutex);
    g_state.last_frame = g_state.frame;
    g_state.frame = FrameCounters{};
    last = g_state.last_frame;
    for (const auto& [pipeline_handle, entry] : g_state.pipelines) {
      (void)pipeline_handle;
      if (entry.has_earlyz) {
        classified_ps += 1u;
      }
    }
  }
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  const std::string section = std::format(
      "[gbuffer_opt]\n"
      "gbuffer_earlyz: {} | classified_ps={} | last_frame_draws={}",
      (g_earlyz_enabled.load(std::memory_order_relaxed) ? "on" : "off"), classified_ps, last.earlyz_draws);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.gbuffer_opt_section = section;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  std::vector<ID3D11PixelShader*> shaders;
  {
    const std::unique_lock lock(g_state.mutex);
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
  }
  for (auto* shader : shaders) {
    if (shader != nullptr) {
      shader->Release();
    }
  }
}

}  // namespace falcom_opt::gbuffer
