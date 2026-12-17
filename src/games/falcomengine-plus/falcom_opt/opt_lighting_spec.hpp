#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <include/reshade.hpp>

#include <embed/opt_0x430ED091_src.h>

#include "../shared.h"
#include "../world/contract/dxbc_patch.hpp"
#include "../world/contract/dxbc_reflect.hpp"
#include "./opt_report.hpp"

namespace falcom_opt::lighting_spec {

inline constexpr uint32_t FEAT_DEBUG_VIEWS = 1u << 0u;
inline constexpr uint32_t FEAT_WRV = 1u << 1u;
inline constexpr uint32_t FEAT_DYNCUBE = 1u << 2u;
inline constexpr uint32_t FEAT_VBGI = 1u << 3u;
inline constexpr uint32_t FEAT_EXT_POINT_SHADOWS = 1u << 4u;
inline constexpr uint32_t FEAT_CONTACT_SHADOWS = 1u << 5u;
inline constexpr uint32_t FEAT_CORTAO_GTVBAO = 1u << 6u;
inline constexpr uint32_t FEAT_CUSTOM_BRDF = 1u << 7u;
inline constexpr uint32_t BASELINE_BYTECODE_BYTES = 175356u;
inline constexpr uint32_t BASELINE_DCL_TEMPS = 53u;

inline float g_enabled_setting = 1.f;
inline std::atomic<bool> g_enabled{true};

inline void SyncEnabled() {
  g_enabled.store(g_enabled_setting >= 0.5f, std::memory_order_relaxed);
}

inline uint32_t ComputeActiveMask(const ShaderInjectData& data) {
  uint32_t mask = 0u;
  if (data.wrv_debug_bound >= 0.5f || data.gtvbao_debug_view >= 0.5f || data.gtvbao_debug_mode >= 0.5f
      || data.gtvbao_debug_blackout >= 0.5f || data.gtvbao_mrt_normal_debug >= 0.5f
      || data.gtvbao_upscale_debug >= 0.5f || data.vbgi_debug_view >= 0.5f
      || data.foliage_debug_mode >= 0.5f || data.char_gi_debug_mode >= 0.5f || data.dynCube_debug >= 0.5f) {
    mask |= FEAT_DEBUG_VIEWS;
  }
  if (data.wrv_gi_bound >= 0.5f || data.wrv_ao_bound >= 0.5f || data.wrv_spec_bound >= 0.5f
      || data.wrv_fill_replace > 0.0f || data.wrv_char_ambient_replace > 0.0f || data.wrv_char_ao >= 0.5f) {
    mask |= FEAT_WRV;
  }
  if (data.dynCube_enabled >= 0.5f && data.dynCube_force_vanilla < 0.5f) {
    mask |= FEAT_DYNCUBE;
  }
  if (data.gtvbao_vbgi_bound >= 0.5f || data.char_gi_enabled >= 0.5f || data.vbgi_kai_gtvbao_only >= 0.5f) {
    mask |= FEAT_VBGI;
  }
  if (data.ext_point_shadow_bound >= 0.5f || data.ext_point_shadow_debug >= 0.5f) {
    mask |= FEAT_EXT_POINT_SHADOWS;
  }
  if (data.cs_contact_local_bound >= 0.5f
      || (data.shadow_pcss_jitter_enabled >= 0.5f && data.shadow_isfast_enabled >= 0.5f
          && (data.shadow_isfast_jitter_amount > 0.0f || data.shadow_isfast_texture_loaded >= 0.5f))) {
    mask |= FEAT_CONTACT_SHADOWS;
  }
  if (data.gtvbao_mode > 0.5f || data.cortao_bent_bound >= 0.5f || data.cortao_ambient_only >= 0.5f
      || data.cortao_shadow_fill >= 0.5f || data.cortao_specular_occlusion >= 0.5f
      || data.gtvbao_debug_view >= 0.5f || data.gtvbao_debug_mode >= 0.5f
      || data.gtvbao_debug_blackout >= 0.5f || data.gtvbao_mrt_normal_debug >= 0.5f
      || data.gtvbao_upscale_debug >= 0.5f) {
    mask |= FEAT_CORTAO_GTVBAO;
  }
  if (data.brdf_hammon_diffuse_enabled > 0.5f || data.brdf_multiscatter_specular_enabled > 0.5f) {
    mask |= FEAT_CUSTOM_BRDF;
  }
  return mask;
}

enum class VariantState : uint8_t {
  NONE = 0u,
  COMPILING = 1u,
  READY = 2u,
  FAILED = 3u,
};

struct VariantSlot {
  VariantState state = VariantState::NONE;
  std::vector<uint8_t> bytes;
  reshade::api::pipeline pipeline = {0u};
  uint64_t device_native = 0u;
  uint32_t bytecode_bytes = 0u;
  uint32_t dcl_temps = 0u;
  bool creating = false;
  std::string error;
};

struct LightingSpecState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint32_t, VariantSlot> variants;
};

inline LightingSpecState g_state;
inline std::atomic<uint32_t> g_last_mask{0u};

struct WorkerState {
  std::mutex mutex;
  std::condition_variable signal;
  std::deque<uint32_t> queue;
  std::atomic<uint32_t> active_jobs{0u};
  std::thread worker;
  bool stop = false;
};

inline WorkerState g_worker;

using D3DCompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
                                     ID3DBlob**, ID3DBlob**);

inline std::filesystem::path GetCachePath(uint32_t mask) {
  std::array<char, 32768> local_app_data = {};
  const DWORD length = GetEnvironmentVariableA("LOCALAPPDATA", local_app_data.data(),
                                                static_cast<DWORD>(local_app_data.size()));
  if (length == 0u || static_cast<size_t>(length) >= local_app_data.size()) return {};
  return std::filesystem::path(local_app_data.data()) / "RenoDX" / "falcom_opt_cache"
         / std::format("0x430ED091_{:08X}_{:02X}.cso", static_cast<uint32_t>(OPT_0x430ED091_SRC_CRC32), mask);
}

inline bool ParseDclTemps(const std::vector<uint8_t>& bytes, uint32_t* out_temps) {
  if (out_temps == nullptr || bytes.size() < 32u) return false;
  namespace dxbc = falcom_world::dxbc;
  dxbc::internal::Span program;
  if (!dxbc::internal::ProgramChunk(bytes.data(), bytes.size(), &program)) return false;
  const dxbc::Program decoded = dxbc::Decode(program);
  if (!decoded.valid) return false;
  for (const auto& instruction : decoded.instructions) {
    if (!instruction.declaration || instruction.Opcode() != dxbc::OPCODE_DCL_TEMPS
        || instruction.declaration_tokens.empty()) {
      continue;
    }
    *out_temps = instruction.declaration_tokens[0];
    return true;
  }
  return false;
}

inline void WorkerMain() {
  D3DCompileFn compile_fn = nullptr;
  for (;;) {
    uint32_t mask = 0u;
    {
      std::unique_lock lock(g_worker.mutex);
      g_worker.signal.wait(lock, []() { return !g_worker.queue.empty() || g_worker.stop; });
      if (g_worker.queue.empty()) break;
      mask = g_worker.queue.front();
      g_worker.queue.pop_front();
    }
    if (compile_fn == nullptr) {
      HMODULE compiler = LoadLibraryA("d3dcompiler_47.dll");
      if (compiler != nullptr) {
        compile_fn = reinterpret_cast<D3DCompileFn>(GetProcAddress(compiler, "D3DCompile"));
      }
    }
    std::vector<uint8_t> bytes;
    std::string error;
    bool compiled = false;
    if (compile_fn == nullptr) {
      error = "D3DCompile unavailable: d3dcompiler_47.dll could not be loaded";
    } else {
      const char* debug_views = (mask & FEAT_DEBUG_VIEWS) != 0u ? "1" : "0";
      const char* wrv = (mask & FEAT_WRV) != 0u ? "1" : "0";
      const char* dyncube = (mask & FEAT_DYNCUBE) != 0u ? "1" : "0";
      const char* vbgi = (mask & FEAT_VBGI) != 0u ? "1" : "0";
      const char* ext_point_shadows = (mask & FEAT_EXT_POINT_SHADOWS) != 0u ? "1" : "0";
      const char* contact_shadows = (mask & FEAT_CONTACT_SHADOWS) != 0u ? "1" : "0";
      const char* cortao_gtvbao = (mask & FEAT_CORTAO_GTVBAO) != 0u ? "1" : "0";
      const char* custom_brdf = (mask & FEAT_CUSTOM_BRDF) != 0u ? "1" : "0";
      const std::array<D3D_SHADER_MACRO, 9> macros = {{
          {.Name = "OPT_FEAT_DEBUG_VIEWS", .Definition = debug_views},
          {.Name = "OPT_FEAT_WRV", .Definition = wrv},
          {.Name = "OPT_FEAT_DYNCUBE", .Definition = dyncube},
          {.Name = "OPT_FEAT_VBGI", .Definition = vbgi},
          {.Name = "OPT_FEAT_EXT_POINT_SHADOWS", .Definition = ext_point_shadows},
          {.Name = "OPT_FEAT_CONTACT_SHADOWS", .Definition = contact_shadows},
          {.Name = "OPT_FEAT_CORTAO_GTVBAO", .Definition = cortao_gtvbao},
          {.Name = "OPT_FEAT_CUSTOM_BRDF", .Definition = custom_brdf},
          {.Name = nullptr, .Definition = nullptr},
      }};
      ID3DBlob* code = nullptr;
      ID3DBlob* errors = nullptr;
      const HRESULT result = compile_fn(
          OPT_0x430ED091_SRC_BYTES, static_cast<SIZE_T>(OPT_0x430ED091_SRC_SIZE), "opt_0x430ED091_src",
          macros.data(), nullptr, "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &errors);
      if (SUCCEEDED(result) && code != nullptr) {
        const auto* data = static_cast<const uint8_t*>(code->GetBufferPointer());
        bytes.assign(data, data + code->GetBufferSize());
        compiled = true;
      } else if (errors != nullptr && errors->GetBufferSize() != 0u) {
        error.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
      } else {
        error = std::format("D3DCompile failed: 0x{:08X}", static_cast<uint32_t>(result));
      }
      if (errors != nullptr) errors->Release();
      if (code != nullptr) code->Release();
    }
    if (compiled) {
      const auto cache_path = GetCachePath(mask);
      if (!cache_path.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(cache_path.parent_path(), ec);
        if (!ec) {
          std::ofstream file(cache_path, std::ios::binary | std::ios::trunc);
          if (file) {
            file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
          }
        }
      }
    }
    uint32_t dcl_temps = 0u;
    if (compiled && !ParseDclTemps(bytes, &dcl_temps)) {
      compiled = false;
      error = "compiled bytecode has no dcl_temps";
    }
    {
      const std::unique_lock lock(g_state.mutex);
      auto& slot = g_state.variants[mask];
      if (slot.state == VariantState::COMPILING) {
        if (compiled) {
          slot.bytes = std::move(bytes);
          slot.bytecode_bytes = static_cast<uint32_t>(slot.bytes.size());
          slot.dcl_temps = dcl_temps;
          slot.state = VariantState::READY;
          slot.error.clear();
        } else {
          slot.state = VariantState::FAILED;
          slot.error = error.empty() ? "compile failed" : std::move(error);
        }
      }
    }
    g_worker.active_jobs.fetch_sub(1u, std::memory_order_relaxed);
  }
}

inline reshade::api::pipeline ResolvePipeline(reshade::api::command_list* cmd_list, uint32_t mask) {
  mask &= 0xFFu;
  g_last_mask.store(mask, std::memory_order_relaxed);
  if (!g_enabled.load(std::memory_order_relaxed) || cmd_list == nullptr) return {0u};
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return {0u};
  const uint64_t device_native = device->get_native();

  {
    const std::shared_lock lock(g_state.mutex);
    const auto it = g_state.variants.find(mask);
    if (it != g_state.variants.end()) {
      const auto& slot = it->second;
      if (slot.state == VariantState::READY && slot.pipeline.handle != 0u) return slot.pipeline;
      if (slot.state == VariantState::COMPILING || slot.state == VariantState::FAILED) return {0u};
    }
  }

  std::vector<uint8_t> bytes_to_create;
  bool check_disk = false;
  bool create_pipeline = false;
  {
    const std::unique_lock lock(g_state.mutex);
    auto& slot = g_state.variants[mask];
    if (slot.state == VariantState::READY) {
      if (slot.pipeline.handle != 0u) return slot.pipeline;
      if (slot.creating || slot.bytes.empty()) return {0u};
      slot.creating = true;
      bytes_to_create = slot.bytes;
      create_pipeline = true;
    } else if (slot.state == VariantState::COMPILING) {
      return {0u};
    } else if (slot.state == VariantState::FAILED) {
      return {0u};
    } else {
      slot.state = VariantState::COMPILING;
      check_disk = true;
    }
  }

  if (check_disk) {
    std::vector<uint8_t> disk_bytes;
    const auto cache_path = GetCachePath(mask);
    if (!cache_path.empty()) {
      std::error_code ec;
      if (std::filesystem::exists(cache_path, ec) && !ec) {
        std::ifstream file(cache_path, std::ios::binary | std::ios::ate);
        if (file) {
          const auto file_size = file.tellg();
          if (file_size > 0 && file_size <= static_cast<std::streamoff>(32 * 1024 * 1024)) {
            disk_bytes.resize(static_cast<size_t>(file_size));
            file.seekg(0, std::ios::beg);
            if (!file.read(reinterpret_cast<char*>(disk_bytes.data()),
                           static_cast<std::streamsize>(disk_bytes.size()))) {
              disk_bytes.clear();
            }
          }
        }
      }
    }
    uint32_t dcl_temps = 0u;
    if (!disk_bytes.empty() && ParseDclTemps(disk_bytes, &dcl_temps)) {
      const std::unique_lock lock(g_state.mutex);
      auto& slot = g_state.variants[mask];
      if (slot.state == VariantState::COMPILING && slot.bytes.empty()) {
        slot.bytes = std::move(disk_bytes);
        slot.bytecode_bytes = static_cast<uint32_t>(slot.bytes.size());
        slot.dcl_temps = dcl_temps;
        slot.state = VariantState::READY;
        if (!slot.creating) {
          slot.creating = true;
          bytes_to_create = slot.bytes;
          create_pipeline = true;
        }
      }
    } else {
      if (!g_worker.worker.joinable()) {
        g_worker.worker = std::thread(WorkerMain);
      }
      {
        const std::unique_lock queue_lock(g_worker.mutex);
        g_worker.active_jobs.fetch_add(1u, std::memory_order_relaxed);
        g_worker.queue.push_back(mask);
      }
      g_worker.signal.notify_one();
      return {0u};
    }
  }
  if (!create_pipeline) return {0u};

  reshade::api::shader_desc shader_desc = {};
  shader_desc.code = bytes_to_create.data();
  shader_desc.code_size = bytes_to_create.size();
  shader_desc.entry_point = "main";
  reshade::api::pipeline_subobject subobject = {
      .type = reshade::api::pipeline_subobject_type::pixel_shader,
      .count = 1u,
      .data = &shader_desc,
  };
  reshade::api::pipeline created = {0u};
  const bool created_ok = device->create_pipeline(reshade::api::pipeline_layout{0u}, 1u, &subobject, &created);
  {
    const std::unique_lock lock(g_state.mutex);
    auto& slot = g_state.variants[mask];
    slot.creating = false;
    if (created_ok && created.handle != 0u) {
      slot.pipeline = created;
      slot.device_native = device_native;
      slot.state = VariantState::READY;
      slot.error.clear();
    } else {
      slot.pipeline = {0u};
      slot.device_native = 0u;
      slot.state = VariantState::FAILED;
      slot.error = "create_pipeline failed";
      slot.bytes.clear();
      slot.bytecode_bytes = 0u;
      slot.dcl_temps = 0u;
    }
  }
  return (created_ok && created.handle != 0u) ? created : reshade::api::pipeline{0u};
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  g_enabled.store(g_enabled_setting >= 0.5f, std::memory_order_relaxed);
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  const uint32_t mask = g_last_mask.load(std::memory_order_relaxed) & 0xFFu;
  bool variant_ready = false;
  uint32_t bytes = 0u;
  uint32_t dcl_temps = 0u;
  uint32_t cached_variants = 0u;
  {
    const std::shared_lock lock(g_state.mutex);
    for (const auto& [variant_mask, slot] : g_state.variants) {
      (void)variant_mask;
      if (slot.state == VariantState::READY && !slot.bytes.empty()) cached_variants += 1u;
    }
    if (const auto it = g_state.variants.find(mask); it != g_state.variants.end()) {
      const auto& slot = it->second;
      if (slot.state == VariantState::READY) {
        bytes = slot.bytecode_bytes;
        dcl_temps = slot.dcl_temps;
        variant_ready = slot.pipeline.handle != 0u;
      }
    }
  }
  const std::string section = std::format(
      "[lighting_spec]\n"
      "lighting_spec: {} | active_mask=0x{:02X} | variant_ready={} | bytes={} (vs {}) | dcl_temps={} (vs {}) | "
      "cached_variants={}",
      (g_enabled.load(std::memory_order_relaxed) ? "on" : "off"), mask, (variant_ready ? "yes" : "compiling"), bytes,
      BASELINE_BYTECODE_BYTES, dcl_temps, BASELINE_DCL_TEMPS, cached_variants);
  {
    const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
    falcom_opt::g_opt_snapshot.lighting_spec_section = section;
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  const uint64_t device_native = device->get_native();
  std::vector<reshade::api::pipeline> pipelines;
  {
    const std::unique_lock lock(g_state.mutex);
    for (auto& [variant_mask, slot] : g_state.variants) {
      (void)variant_mask;
      slot.creating = false;
      if (slot.pipeline.handle != 0u && slot.device_native == device_native) {
        pipelines.push_back(slot.pipeline);
        slot.pipeline = {0u};
        slot.device_native = 0u;
      }
    }
  }
  for (const auto pipeline : pipelines) device->destroy_pipeline(pipeline);
}

inline void OnDetach() {
  {
    const std::unique_lock lock(g_worker.mutex);
    g_worker.stop = true;
  }
  g_worker.signal.notify_one();
  // Loader lock is held during DLL_PROCESS_DETACH, so never join a thread here.
  if (g_worker.worker.joinable()) g_worker.worker.detach();
}

}  // namespace falcom_opt::lighting_spec
