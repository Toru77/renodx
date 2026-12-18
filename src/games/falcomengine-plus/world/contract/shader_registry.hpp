#pragma once

// Runtime registry of classified game shaders.
//
// init_pipeline hands over every vertex/pixel shader's bytecode as the game
// creates it (after any RenoDX replacement, which keeps the original
// reflection). Each one is classified once with the bytecode contract in
// shader_contract.hpp and remembered by pipeline handle. Draw-time lookups
// use the pipeline handles RenoDX's shader state already tracks, so no hash
// list is consulted and unknown shaders are classified on sight.
// A74 M1.6 / M4.1: with Path Traced GI and PT Reflections on, or WRV Forward Reflections active,
// OnCreatePipelineForwardEnvPatch replaces structurally eligible (ForwardEnvIneligibility) forward-env pixel shaders with
// their dxbc::Patch FRR_EXPORT bytecode; init_pipeline maps the patched CRC32 back to the original hash, so every registry
// key stays the original.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <include/reshade.hpp>

#include "../../../../utils/hash.hpp"
#include "../../../../utils/log.hpp"
#include "../../../../utils/pipeline.hpp"
#include "shader_contract.hpp"
#include "../pt/pt_state.hpp"
#include "../../customshaders/wrv/wrv_types.hpp"
#include "dxbc_patch.hpp"

namespace falcom_world::contract {

// ShaderTraits::flags.
inline constexpr uint16_t kTraitVisibilityLayout = 1u;  // vertex: instance element has the color/param contract layout
inline constexpr uint16_t kTraitNearFade = 2u;          // pixel: applies the map-object near fade (UsesContractNearFade)
inline constexpr uint16_t kTraitCameraView = 4u;        // vertex: projects with the scene camera (VsView::Camera)
inline constexpr uint16_t kTraitLightView = 8u;         // vertex: projects with the light (VsView::Light)
inline constexpr uint16_t kTraitAlphaMaterial = 16u;   // pixel: alpha-tested with the contract texture/material layout
inline constexpr uint16_t kTraitAlbedoTexture = 32u;   // pixel: declares the contract base colour texture t0 (kAlphaTexSlot)
inline constexpr uint16_t kTraitPlanarAlbedo = 64u;    // pixel: maps t0 in world XZ by cb_local.planarMap0Density_g (A43d)
inline constexpr uint16_t kTraitMultiLayerAlbedo = 128u;  // pixel: blends further t0 layers (planarMap1/2Density_g, diffuseMapColor1/2_g; A51)
inline constexpr uint16_t kTraitWorldScaleUv = 256u;  // vertex: rigid camera VS scaling TEXCOORD0 by instance world scale (sqrt; A63)
inline constexpr uint16_t kTraitForwardEnv = 512u;   // pixel: samples texEnvMap_g (t17) with SmplCube_s (s14) and declares SV_Position0 (A74 D0)

struct ShaderTraits {
  uint8_t cls = 0u;    // VsClass or PsClass, by the map it lives in
  uint16_t flags = 0u;  // kTrait* bits
  uint32_t hash = 0u;  // CRC32 of the bytecode seen at creation; keys the wind layout table (ReadPoolWindInputs)
  uint8_t alpha_reason = 0u;      // AlphaMaterialReason, AlphaTested pixel shaders only (dumps)
  int16_t alpha_offset = -1;      // threshold variable offset, -1 when not found (dumps)
  int16_t planar_offset = -1;     // kTraitPlanarAlbedo: byte offset of planarMap0Density_g in b5
  int16_t diffuse_color_offset = -1;  // byte offset of the used diffuseMapColor0_g tint in b5, -1 when absent
  // vertex: one past the highest declared SRV slot (texture/tbuffer/structured/byteaddress), 255 cap; A74 F2 capture
  uint8_t srv_end = 0u;
};

// Bytecode and output signature of a deforming vertex shader
// (IsDeformingClass), kept so a stream-out geometry shader can be built from
// it later (bvh/deform_probe.hpp).
struct ShaderCode {
  uint32_t hash = 0u;
  uint8_t cls = 0u;
  uint16_t flags = 0u;
  std::vector<uint8_t> bytecode;
  std::vector<dxbc::SignatureElement> outputs;
};

struct ForwardEnvLiveInfo {
  bool seen_blended = false;
  bool seen_opaque = false;
  uint32_t rtv_count = 0u;
  uint32_t rt0_w = 0u;
  uint32_t rt0_h = 0u;
  uint32_t src_blend = 0u;
  uint32_t dest_blend = 0u;
};

struct ShaderRegistry {
  std::shared_mutex mutex;
  std::unordered_map<uint64_t, ShaderTraits> vertex;
  std::unordered_map<uint64_t, ShaderTraits> pixel;
  std::unordered_map<uint32_t, ForwardEnvInfo> forward_env;  // A74 D0 census, keyed by shader hash
  // A74 M1.6, by original hash: ALL_SITES bytecode (entries are never erased, so create_pipeline may point at them),
  // and patch status. forward_env_original maps a patched CRC32 to its original hash.
  std::unordered_map<uint32_t, std::vector<uint8_t>> forward_env_patched;
  std::unordered_map<uint32_t, std::vector<uint8_t>> forward_env_bytecode;
  std::unordered_map<uint32_t, std::string> forward_env_patch;
  std::unordered_map<uint32_t, ForwardEnvLiveInfo> forward_env_live;
  std::unordered_map<uint32_t, uint32_t> forward_env_original;
  std::atomic<uint32_t> forward_env_create_calls{0u};
  std::unordered_map<uint64_t, std::shared_ptr<const ShaderCode>> deforming_code;  // by VS pipeline handle
  std::unordered_set<uint32_t> planar_logged;
  std::array<uint32_t, static_cast<size_t>(VsClass::Count)> vertex_counts = {};
  std::array<uint32_t, static_cast<size_t>(PsClass::Count)> pixel_counts = {};
};

inline ShaderRegistry& Registry() {
  static ShaderRegistry registry;
  return registry;
}

inline void OnInitPipelineClassify(
    reshade::api::device* device,
    reshade::api::pipeline_layout layout,
    uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects,
    reshade::api::pipeline pipeline) {
  (void)device;
  (void)layout;
  if (subobjects == nullptr || pipeline.handle == 0u) return;
  // D3D11 input layouts arrive as pipelines too, carrying the vertex shader
  // bytecode they were validated against. They are not shaders that get
  // bound, so they must not enter the registry or its counts.
  for (uint32_t i = 0; i < subobject_count; ++i) {
    if (subobjects[i].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  for (uint32_t i = 0; i < subobject_count; ++i) {
    const auto& subobject = subobjects[i];
    const bool vertex = subobject.type == reshade::api::pipeline_subobject_type::vertex_shader;
    const bool pixel = subobject.type == reshade::api::pipeline_subobject_type::pixel_shader;
    if ((!vertex && !pixel) || subobject.count == 0u || subobject.data == nullptr) continue;
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;

    const dxbc::Reflection reflection = dxbc::Parse(desc->code, desc->code_size);
    ShaderTraits traits;
    traits.hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(desc->code), desc->code_size);
    auto& registry = Registry();
    if (!vertex) {
      std::shared_lock lock(registry.mutex);
      if (const auto original = registry.forward_env_original.find(traits.hash); original != registry.forward_env_original.end()) {
        traits.hash = original->second;
      }
    }

    traits.cls = vertex ? static_cast<uint8_t>(ClassifyVertexShader(reflection))
                        : static_cast<uint8_t>(ClassifyPixelShader(reflection));
    if (vertex) {
      const dxbc::ResourceBinding* instances = reflection.FindResource(dxbc::kInputStructured, kInstanceSlot);
      if (instances != nullptr && HasContractVisibilityLayout(reflection, *instances)) {
        traits.flags |= kTraitVisibilityLayout;
      }
      const VsView view = ClassifyVertexView(reflection);
      if (view == VsView::Camera) traits.flags |= kTraitCameraView;
      if (view == VsView::Light) traits.flags |= kTraitLightView;
      uint32_t srv_end = 0u;
      for (const dxbc::ResourceBinding& resource : reflection.resources) {
        const bool buffer_or_texture = resource.type == dxbc::kInputTBuffer
                                       || resource.type == dxbc::kInputTexture
                                       || resource.type == dxbc::kInputStructured
                                       || resource.type == dxbc::kInputByteAddress;
        if (!buffer_or_texture) continue;
        srv_end = std::max(srv_end, resource.bind_point + std::max(resource.bind_count, 1u));
      }
      traits.srv_end = static_cast<uint8_t>(std::min(srv_end, 255u));
      if (traits.cls == static_cast<uint8_t>(VsClass::Rigid) && view == VsView::Camera && reflection.has_sqrt
          && reflection.HasInput("TEXCOORD", 0u)) {
        traits.flags |= kTraitWorldScaleUv;
      }
    } else if (UsesContractNearFade(reflection)) {
      traits.flags |= kTraitNearFade;
    }
    if (!vertex && reflection.FindResource(dxbc::kInputTexture, kAlphaTexSlot) != nullptr) {
      traits.flags |= kTraitAlbedoTexture;
    }
    if ((traits.flags & kTraitAlbedoTexture) != 0u) {
      const dxbc::ResourceBinding* material = reflection.FindResource(dxbc::kInputCBuffer, kAlphaMaterialSlot);
      const dxbc::ConstantBuffer* layout = (material != nullptr ? reflection.FindConstantBuffer(material->name, 0u) : nullptr);
      if (layout != nullptr) {
        for (const auto& variable : layout->variables) {
          if (variable.used
              && (variable.name == "planarMap1Density_g" || variable.name == "planarMap2Density_g"
                  || variable.name == "diffuseMapColor1_g" || variable.name == "diffuseMapColor2_g")) {
            traits.flags |= kTraitMultiLayerAlbedo;
          }
          if (variable.name == "diffuseMapColor0_g" && variable.used && variable.offset % 4u == 0u
              && variable.offset + 3u * sizeof(float) <= layout->size) {
            traits.diffuse_color_offset = static_cast<int16_t>(variable.offset);
          }
          if (variable.name != "planarMap0Density_g" || !variable.used || variable.offset % 4u != 0u
              || variable.offset + sizeof(float) > layout->size) continue;
          traits.flags |= kTraitPlanarAlbedo;
          traits.planar_offset = static_cast<int16_t>(variable.offset);
        }
      }
    }
    ForwardEnvInfo forward_env;
    if (!vertex) {
      forward_env = ClassifyForwardEnv(reflection);
      forward_env.hash = traits.hash;
      // The patch never writes o1, so the literal is the same before and after patching.
      forward_env.gbuffer_flag = dxbc::GBufferFlagLiteral(static_cast<const uint8_t*>(desc->code), desc->code_size);
      if (forward_env.verdict == ForwardEnvVerdict::ForwardEnv) traits.flags |= kTraitForwardEnv;
    }
    if (!vertex && traits.cls == static_cast<uint8_t>(PsClass::AlphaTested)) {
      int32_t threshold_offset = -1;
      const AlphaMaterialReason reason = ClassifyAlphaMaterial(reflection, &threshold_offset);
      traits.alpha_reason = static_cast<uint8_t>(reason);
      traits.alpha_offset = static_cast<int16_t>(threshold_offset);
      if (reason == AlphaMaterialReason::Ok) traits.flags |= kTraitAlphaMaterial;
    }
    std::shared_ptr<const ShaderCode> code;
    if (vertex && IsDeformingClass(static_cast<VsClass>(traits.cls))) {
      auto copy = std::make_shared<ShaderCode>();
      copy->hash = traits.hash;
      copy->cls = traits.cls;
      copy->flags = traits.flags;
      const auto* bytes = static_cast<const uint8_t*>(desc->code);
      copy->bytecode.assign(bytes, bytes + desc->code_size);
      copy->outputs = reflection.outputs;
      code = std::move(copy);
    }

    bool log_planar = false;
    {
      std::unique_lock lock(registry.mutex);
      if (vertex) {
        if (code != nullptr) {
          registry.deforming_code.insert_or_assign(pipeline.handle, std::move(code));
        } else {
          registry.deforming_code.erase(pipeline.handle);
        }
      }
      auto& map = vertex ? registry.vertex : registry.pixel;
      // A handle can be reused without a destroy event reaching us; keep the
      // per-class counts consistent with what the map holds.
      if (const auto it = map.find(pipeline.handle); it != map.end()) {
        auto& previous = vertex ? registry.vertex_counts[it->second.cls] : registry.pixel_counts[it->second.cls];
        if (previous != 0u) previous -= 1u;
      }
      map.insert_or_assign(pipeline.handle, traits);
      (vertex ? registry.vertex_counts[traits.cls] : registry.pixel_counts[traits.cls]) += 1u;
      if (forward_env.verdict == ForwardEnvVerdict::ForwardEnv) {
        registry.forward_env.insert_or_assign(traits.hash, forward_env);
      }
      if ((traits.flags & kTraitPlanarAlbedo) != 0u) {
        log_planar = registry.planar_logged.insert(traits.hash).second;
      }
    }
    if (log_planar) {
      char hash_text[16] = {};
      std::snprintf(hash_text, sizeof(hash_text), "0x%08X", traits.hash);
      renodx::utils::log::i("[world-bvh] planar trait ps ", hash_text, " offset ", traits.planar_offset);
    }
  }
}

inline void OnDestroyPipelineClassify(reshade::api::device* device, reshade::api::pipeline pipeline) {
  (void)device;
  if (pipeline.handle == 0u) return;
  auto& registry = Registry();
  std::unique_lock lock(registry.mutex);
  if (const auto it = registry.vertex.find(pipeline.handle); it != registry.vertex.end()) {
    auto& count = registry.vertex_counts[it->second.cls];
    if (count != 0u) count -= 1u;
    registry.vertex.erase(it);
  }
  registry.deforming_code.erase(pipeline.handle);
  if (const auto it = registry.pixel.find(pipeline.handle); it != registry.pixel.end()) {
    auto& count = registry.pixel_counts[it->second.cls];
    if (count != 0u) count -= 1u;
    registry.pixel.erase(it);
  }
}

// A74 M1.6 create_pipeline callback (registered in addon.cpp after mods::shader::Use attaches utils::pipeline).
// Inert: nothing binds t49 yet, so a patched shader renders bit-identically (falcom-dxbc-patch-test M2.1, FRR_EXPORT). Only
// pure CPU work runs under the registry lock.
inline bool OnCreatePipelineForwardEnvPatch(
    reshade::api::device* device,
    reshade::api::pipeline_layout layout,
    uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects) {
  Registry().forward_env_create_calls.fetch_add(1u, std::memory_order_relaxed);
  (void)device;
  (void)layout;
  const bool pt_forward = pt::PtRequested() && pt::g_pt_forward_reflections >= 0.5f
                          && pt::g_pt_reflection_enabled >= 0.5f;
  const bool wrv_forward = !pt::PtRequested() && falcom_wrv::g_refl_forward >= 0.5f;
  if (subobjects == nullptr || (!pt_forward && !wrv_forward)) return false;
  bool modified = false;
  for (uint32_t i = 0; i < subobject_count; ++i) {
    const auto& subobject = subobjects[i];
    if (subobject.type != reshade::api::pipeline_subobject_type::pixel_shader || subobject.count == 0u
        || subobject.data == nullptr) continue;
    auto* desc = static_cast<reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;
    const auto* bytes = static_cast<const uint8_t*>(desc->code);
    const uint32_t hash = renodx::utils::hash::ComputeCRC32(bytes, desc->code_size);

    auto& registry = Registry();
    bool need_patch = false;
    {
      std::shared_lock lock(registry.mutex);
      const bool patched = registry.forward_env_patched.contains(hash);
      if (!patched && registry.forward_env_patch.contains(hash)) continue;  // refused at an earlier creation
      need_patch = !patched;
    }

    std::string status;
    dxbc::PatchedShader result;
    if (need_patch) {
      const dxbc::Reflection reflection = dxbc::Parse(bytes, desc->code_size);
      ForwardEnvInfo info = ClassifyForwardEnv(reflection);
      if (info.verdict == ForwardEnvVerdict::ForwardEnv) {
        info.gbuffer_flag = dxbc::GBufferFlagLiteral(bytes, desc->code_size);
        const char* const reason = ForwardEnvIneligibility(info);
        if (reason != nullptr) {
          status = "vanilla: " + std::string(reason);
        } else {
          result = dxbc::Patch(bytes, desc->code_size, dxbc::PatchLevel::FRR_EXPORT);
          if (!result.valid) {
            status = "refused: " + result.error;
          } else if (result.sites == 0u) {
            status = "vanilla: no_sites";
          } else {
            status = "patched sites=" + std::to_string(result.sites) + " flag=" + std::to_string(info.gbuffer_flag);
          }
        }
      } else {
        // Non-t17 shaders never grow the census or the status map.
        continue;
      }
    }

    // Parse, classify and patch ran outside the lock (graphics-free); only the registry maps are touched here.
    {
      std::unique_lock lock(registry.mutex);
      if (need_patch) {
        registry.forward_env_patch.try_emplace(hash, std::move(status));
        registry.forward_env_bytecode.try_emplace(hash, bytes, bytes + desc->code_size);
        if (result.valid) {
          registry.forward_env_original.try_emplace(
              renodx::utils::hash::ComputeCRC32(result.code.data(), result.code.size()), hash);
          registry.forward_env_patched.try_emplace(hash, std::move(result.code));
        }
      }
      const auto patched = registry.forward_env_patched.find(hash);
      if (patched == registry.forward_env_patched.end()) continue;
      desc->code = patched->second.data();
      desc->code_size = patched->second.size();
      modified = true;
    }
  }
  return modified;
}

inline VsClass LookupVertexClass(uint64_t pipeline) {
  if (pipeline == 0u) return VsClass::Unclassified;
  auto& registry = Registry();
  std::shared_lock lock(registry.mutex);
  const auto it = registry.vertex.find(pipeline);
  return it != registry.vertex.end() ? static_cast<VsClass>(it->second.cls) : VsClass::Unclassified;
}

// A draw without a pixel shader (depth-only shadow casters) writes its whole
// surface, so it counts as opaque.
inline PsClass LookupPixelClass(uint64_t pipeline) {
  if (pipeline == 0u) return PsClass::Opaque;
  auto& registry = Registry();
  std::shared_lock lock(registry.mutex);
  const auto it = registry.pixel.find(pipeline);
  return it != registry.pixel.end() ? static_cast<PsClass>(it->second.cls) : PsClass::Unclassified;
}

// Full traits (class as in LookupVertexClass / LookupPixelClass, plus flags)
// with one lookup each.
inline ShaderTraits LookupVertexTraits(uint64_t pipeline) {
  ShaderTraits traits;
  traits.cls = static_cast<uint8_t>(VsClass::Unclassified);
  if (pipeline == 0u) return traits;
  auto& registry = Registry();
  std::shared_lock lock(registry.mutex);
  const auto it = registry.vertex.find(pipeline);
  return it != registry.vertex.end() ? it->second : traits;
}

// Camera view vertex shader (projects with cb_scene.viewProj_g). The same bit the pool and the deform
// paths test; a shadow pass draws with a light-view VS and is not a camera draw.
inline bool IsCameraViewVertex(uint64_t pipeline) {
  return (LookupVertexTraits(pipeline).flags & kTraitCameraView) != 0u;
}

inline ShaderTraits LookupPixelTraits(uint64_t pipeline) {
  ShaderTraits traits;
  traits.cls = static_cast<uint8_t>(pipeline == 0u ? PsClass::Opaque : PsClass::Unclassified);
  if (pipeline == 0u) return traits;
  auto& registry = Registry();
  std::shared_lock lock(registry.mutex);
  const auto it = registry.pixel.find(pipeline);
  return it != registry.pixel.end() ? it->second : traits;
}

// Bytecode of a deforming vertex shader pipeline, or null.
inline std::shared_ptr<const ShaderCode> LookupDeformingCode(uint64_t pipeline) {
  if (pipeline == 0u) return nullptr;
  auto& registry = Registry();
  std::shared_lock lock(registry.mutex);
  const auto it = registry.deforming_code.find(pipeline);
  return it != registry.deforming_code.end() ? it->second : nullptr;
}

struct RegistryCounts {
  std::array<uint32_t, static_cast<size_t>(VsClass::Count)> vertex = {};
  std::array<uint32_t, static_cast<size_t>(PsClass::Count)> pixel = {};
};

inline RegistryCounts SnapshotRegistryCounts() {
  RegistryCounts counts;
  auto& registry = Registry();
  std::shared_lock lock(registry.mutex);
  counts.vertex = registry.vertex_counts;
  counts.pixel = registry.pixel_counts;
  return counts;
}

// Distinct (hash, class) pairs per stage, for dumps. Several pipelines can
// share one bytecode hash; they classify identically, so one row each.
struct RegistryEntry {
  uint32_t hash = 0u;
  uint8_t cls = 0u;
  uint16_t flags = 0u;
  uint8_t alpha_reason = 0u;
  int16_t alpha_offset = -1;
};

struct RegistryEntries {
  std::vector<RegistryEntry> vertex;
  std::vector<RegistryEntry> pixel;
};

inline RegistryEntries SnapshotRegistryEntries() {
  RegistryEntries entries;
  auto& registry = Registry();
  std::shared_lock lock(registry.mutex);
  const auto collect = [](const std::unordered_map<uint64_t, ShaderTraits>& map, std::vector<RegistryEntry>* out) {
    std::unordered_map<uint32_t, ShaderTraits> unique;
    for (const auto& [handle, traits] : map) {
      (void)handle;
      unique.try_emplace(traits.hash, traits);
    }
    out->reserve(unique.size());
    for (const auto& [hash, traits] : unique) out->push_back({hash, traits.cls, traits.flags, traits.alpha_reason, traits.alpha_offset});
    std::sort(out->begin(), out->end(), [](const RegistryEntry& a, const RegistryEntry& b) {
      return a.cls != b.cls ? a.cls < b.cls : a.hash < b.hash;
    });
  };
  collect(registry.vertex, &entries.vertex);
  collect(registry.pixel, &entries.pixel);
  return entries;
}

// A74 forward-env census rows with patch status, one per distinct original shader hash; never keyed by draw index.
inline std::vector<ForwardEnvInfo> SnapshotForwardEnv() {
  auto& registry = Registry();
  std::shared_lock lock(registry.mutex);
  std::vector<ForwardEnvInfo> rows;
  rows.reserve(registry.forward_env.size());
  for (const auto& [hash, info] : registry.forward_env) {
    ForwardEnvInfo& row = rows.emplace_back(info);
    if (const auto status = registry.forward_env_patch.find(hash); status != registry.forward_env_patch.end()) {
      row.patch = status->second;
    } else if (!info.material) {
      row.patch = "vanilla: no_material_cb";
    } else {
      row.patch = "vanilla: toggle_off_at_creation";
    }
  }
  std::sort(rows.begin(), rows.end(), [](const ForwardEnvInfo& a, const ForwardEnvInfo& b) { return a.hash < b.hash; });
  return rows;
}

inline void RegisterShaderRegistry() {
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipelineClassify);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipelineClassify);
}

inline void UnregisterShaderRegistry() {
  reshade::unregister_event<reshade::addon_event::init_pipeline>(OnInitPipelineClassify);
  reshade::unregister_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipelineClassify);
}

}  // namespace falcom_world::contract
