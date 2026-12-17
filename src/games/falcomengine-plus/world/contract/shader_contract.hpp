#pragma once

// Sora 2nd geometry contract, recognized from shader bytecode.
//
// Every geometry vertex shader in the dumps (43 decompiled, 103 seen in one
// live frame) reads its object transform the same way:
//
//   StructuredBuffer<InstanceParam> instances_g : register(t15);  // stride 160
//   cbuffer cb_instance : register(b1) { int instanceOffset_g; int maxBoneCount_g; }
//   element = SV_InstanceID + instanceOffset_g
//   InstanceParam.world     float4x3 (column-major) at byte 0
//   InstanceParam.prevWorld float4x3 at byte 48
//   world.x = dot(float4(p, 1), floats[0..3]); rows 1..2 likewise (row-dot)
//
// Instead of a per-hash research verdict, each shader is classified once at
// creation from its own reflection data (resource bindings, cbuffer variable
// usage, struct layout, input signature). Hashes never decide admission; they
// are only carried for display. The classification answers one question:
// can this vertex shader's draws be reproduced as "static mesh x instance
// world matrix"?
//
// Camera visibility. The same element also carries what decides whether the
// game camera shows an instance. Every decompiled map-object pixel shader that
// reads disableMapObjNearFade_g (e.g. 0x2F107485, 0x5F527E52, 0x533C1853)
// discards with
//
//   fade  = max(disableMapObjNearFade_g, min(1, (|camera - p| - param.x) * param.y))
//           * mapColor_g.w
//   alpha = opacity_g * color.w
//   discard if fade * alpha < dither(4x4)   (pattern flipped when param.z > 0)
//
// with InstanceParam.color float4 at byte 96 and InstanceParam.param float4 at
// byte 128. Shadow-pass vertex shaders (0xE35C18B9) pass only (param.z,
// color.w) on, so shadow casters skip the near fade: an object the camera is
// too close to is hidden in the main view yet still drawn into shadow maps.
//
// View. Every rigid vertex shader in the dumps projects either with the scene
// camera (cb_scene.viewProj_g: G-buffer and other camera passes) or with the
// light (cb_shadow.shadowViewProj_g: shadow maps, e.g. 0xE35C18B9,
// 0xC3B9E234, 0x3168EA98). Shadow passes also have a render target bound, so
// the vertex shader's view is what tells the passes apart. Geometry the game
// only draws through light views (shadow-only casters) is never seen by the
// camera.

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "dxbc_reflect.hpp"

namespace falcom_world::contract {

inline constexpr uint32_t kInstanceSlot = 15u;
inline constexpr uint32_t kInstanceStride = 160u;
inline constexpr uint32_t kInstanceCbSlot = 1u;
inline constexpr uint32_t kWorldOffset = 0u;
inline constexpr uint32_t kPrevWorldOffset = 48u;
inline constexpr uint32_t kWorldFloats = 12u;
inline constexpr uint32_t kSceneCbSlot = 0u;
inline constexpr uint32_t kBonesSlot = 0u;
inline constexpr uint32_t kBonesStride = 48u;
inline constexpr std::string_view kSceneCbName = "cb_scene";
inline constexpr uint32_t kColorOffset = 96u;    // InstanceParam.color: w = opacity
inline constexpr uint32_t kParamOffset = 128u;   // InstanceParam.param: x near-fade start, y near-fade 1/range, z dither flip
inline constexpr uint32_t kSceneNearFadeFloorOffset = 412u;  // cb_scene.disableMapObjNearFade_g (c25.w)
inline constexpr uint32_t kSceneMapColorOffset = 752u;       // cb_scene.mapColor_g (c47), w = map alpha
inline constexpr uint32_t kSceneViewProjOffset = 256u;       // cb_scene.viewProj_g (c16), world -> clip
inline constexpr uint32_t kSceneViewProjBytes = 64u;         // the four rows c16..c19
inline constexpr uint32_t kAlphaTexSlot = 0u;              // alpha-tested PS: Texture2D Tex0 (t0)
inline constexpr uint32_t kAlphaMaterialSlot = 5u;          // alpha-tested PS: cb_local (b5)
inline constexpr uint32_t kAlphaUvScrollOffset = 0u;         // cb_local.uvScroll0_g (c0)
inline constexpr uint32_t kAlphaSwizzleSlot = 10u;            // cb_tex_swizzle.swizzle_flags_g (b10)
inline constexpr uint32_t kForwardEnvTextureSlot = 17u;       // forward reflections: TextureCube texEnvMap_g (t17)
inline constexpr uint32_t kForwardEnvSamplerSlot = 14u;       // forward reflections: SamplerState SmplCube_s (s14)
inline constexpr uint32_t kForwardEnvFrrSlot = 49u;           // A74 M1: Texture2D FRR (forward reflection result, RGBA16F, a = valid) read by patched t17 shaders
inline constexpr uint32_t kForwardEnvDepthSlot = 50u;  // A74 M2: Texture2D<uint> export of the drawing class (depth24 << 8 | lod8) matched by patched t17 shaders
inline constexpr uint32_t kForwardEnvLodSlot = 7u;     // A74 M2: RWTexture2D<uint> u7, atomic_umax LOD export of patched t17 shaders
// G-buffer flag word (MRT0 .w = o1.w) bits the forward paths consume: glass takes the traced reflection, characters the
// forward replay. A74 F1: a literal flag must carry one of them; a computed/negative flag (Kai o1.z) is admitted structurally.
inline constexpr uint32_t kForwardEnvCharacterFlag = 1u;
inline constexpr uint32_t kForwardEnvGlassFlag = 64u;
// The replay captures t0..t31; must equal rt12::kRt12ForwardSrvSlots (static_assert in pt_forward.hpp).
inline constexpr uint32_t kForwardEnvMaxSrvSlot = 32u;
inline constexpr uint32_t kForwardEnvMaterialSlot = 5u;       // cb_local (b5) material offsets
inline constexpr std::string_view kForwardEnvTextureName = "texEnvMap_g";
inline constexpr std::string_view kForwardEnvSamplerName = "SmplCube_s";
inline constexpr uint32_t kForwardEnvMaxSlotScan = 64u;       // diagnostic free-slot scan limit

enum class VsClass : uint8_t {
  Unclassified = 0,  // pipeline created before the classifier was listening
  Rigid,             // static mesh x instance world: admitted to the BVH
  Skinned,           // bones_g / BLENDINDICES
  Wind,              // world-space wind sway (foliage)
  Billboard,         // camera-facing (reads view/viewInv)
  Animated,          // other time-driven vertex motion (water waves)
  OtherView,         // instanced, but projects with a non-scene camera (minimap)
  ExtraInputs,       // reads more buffers than the contract (index indirection, particles)
  BadLayout,         // instances_g present but world is not float4x3 at byte 0
  NotInstanced,      // no t15 stride-160 instances + b1 offset (fullscreen, UI, VFX)
  NoPosition,
  ParseFailed,
  Count,
};

enum class PsClass : uint8_t {
  Unclassified = 0,
  Opaque,       // writes surfaces as-is (dithered near-fade discard is still opaque)
  AlphaTested,  // cuts holes with alphaTestThreshold_g (leaves, fences): refused unless alpha_foliage is on; kTraitAlphaMaterial marks the contract layout
  ParseFailed,
  Count,
};

inline const char* VsClassName(VsClass value) {
  switch (value) {
    case VsClass::Rigid:        return "rigid";
    case VsClass::Skinned:      return "skinned";
    case VsClass::Wind:         return "wind";
    case VsClass::Billboard:    return "billboard";
    case VsClass::Animated:     return "animated";
    case VsClass::OtherView:    return "other_view";
    case VsClass::ExtraInputs:  return "extra_inputs";
    case VsClass::BadLayout:    return "bad_layout";
    case VsClass::NotInstanced: return "not_instanced";
    case VsClass::NoPosition:   return "no_position";
    case VsClass::ParseFailed:  return "parse_failed";
    default:                    return "unclassified";
  }
}

// Classes whose vertex shader moves vertices with more than the instance
// world matrix (bones, wind, camera facing, waves). Their world-space
// triangles can only be taken from the shader's own outputs (stream out). Wind is also taken as a
// rest pose (instance world, no sway) by the alpha-foliage pool path.
inline bool IsDeformingClass(VsClass value) {
  return value == VsClass::Skinned || value == VsClass::Wind || value == VsClass::Billboard
         || value == VsClass::Animated;
}

inline const char* PsClassName(PsClass value) {
  switch (value) {
    case PsClass::Opaque:      return "opaque";
    case PsClass::AlphaTested: return "alpha_tested";
    case PsClass::ParseFailed: return "parse_failed";
    default:                   return "unclassified";
  }
}

// The instance element must declare `world` as a float4x3 stored column-major
// at byte 0: that storage is what makes floats[0..3] the row-dot weights for
// world.x. Any other layout means the pool would read the wrong numbers.
inline bool HasContractWorldLayout(const dxbc::Reflection& reflection, const dxbc::ResourceBinding& instances) {
  const dxbc::ConstantBuffer* layout = reflection.FindConstantBuffer(instances.name, dxbc::kCBufferResourceBindInfo);
  if (layout == nullptr || layout->size != kInstanceStride || layout->variables.empty()) return false;
  for (const auto& member : layout->variables.front().members) {
    if (member.name != "world") continue;
    return member.offset == kWorldOffset
           && member.var_class == dxbc::kClassMatrixColumns
           && member.var_type == dxbc::kTypeFloat
           && member.rows == 4u
           && member.columns == 3u;
  }
  return false;
}

inline bool IsContractFloat4(const dxbc::StructMember& member, uint32_t offset) {
  return member.offset == offset && member.var_class == dxbc::kClassVector && member.var_type == dxbc::kTypeFloat
         && member.rows == 1u && member.columns == 4u;
}

// The instance element declares `color` and `param` as float4 at the contract
// offsets: the camera-visibility inputs above can be read from its bytes.
inline bool HasContractVisibilityLayout(const dxbc::Reflection& reflection, const dxbc::ResourceBinding& instances) {
  if (instances.stride != kInstanceStride) return false;
  const dxbc::ConstantBuffer* layout = reflection.FindConstantBuffer(instances.name, dxbc::kCBufferResourceBindInfo);
  if (layout == nullptr || layout->size != kInstanceStride || layout->variables.empty()) return false;
  bool color = false;
  bool param = false;
  for (const auto& member : layout->variables.front().members) {
    if (member.name == "color") color = IsContractFloat4(member, kColorOffset);
    if (member.name == "param") param = IsContractFloat4(member, kParamOffset);
  }
  return color && param;
}

// A pixel shader applies the map-object near fade above when it reads
// disableMapObjNearFade_g from cb_scene (b0) at the contract offset and reads
// the instance element (t15) with the contract visibility layout.
inline bool UsesContractNearFade(const dxbc::Reflection& reflection) {
  if (!reflection.valid) return false;
  const dxbc::ResourceBinding* scene = reflection.FindResource(dxbc::kInputCBuffer, kSceneCbSlot);
  if (scene == nullptr || scene->name != kSceneCbName) return false;
  const dxbc::ConstantBuffer* scene_layout = reflection.FindConstantBuffer(kSceneCbName, 0u);
  if (scene_layout == nullptr) return false;
  bool near_fade = false;
  for (const auto& variable : scene_layout->variables) {
    if (variable.name == "disableMapObjNearFade_g") {
      near_fade = variable.used && variable.offset == kSceneNearFadeFloorOffset;
    }
  }
  if (!near_fade) return false;
  const dxbc::ResourceBinding* instances = reflection.FindResource(dxbc::kInputStructured, kInstanceSlot);
  return instances != nullptr && HasContractVisibilityLayout(reflection, *instances);
}

// Which camera a vertex shader projects with (see "View" above).
enum class VsView : uint8_t {
  Other = 0,  // neither, or both
  Camera,     // cb_scene.viewProj_g
  Light,      // cb_shadow.shadowViewProj_g
};

inline const char* VsViewName(VsView view) {
  switch (view) {
    case VsView::Camera: return "camera";
    case VsView::Light:  return "light";
    default:             return "other";
  }
}

inline bool UsesBufferVariable(const dxbc::Reflection& reflection, std::string_view buffer, std::string_view name) {
  const dxbc::ConstantBuffer* layout = reflection.FindConstantBuffer(buffer, 0u);
  if (layout == nullptr) return false;
  for (const auto& variable : layout->variables) {
    if (variable.used && variable.name == name) return true;
  }
  return false;
}

inline VsView ClassifyVertexView(const dxbc::Reflection& reflection) {
  if (!reflection.valid) return VsView::Other;
  const bool camera = UsesBufferVariable(reflection, kSceneCbName, "viewProj_g");
  const bool light = UsesBufferVariable(reflection, "cb_shadow", "shadowViewProj_g");
  if (camera == light) return VsView::Other;
  return camera ? VsView::Camera : VsView::Light;
}

// How a vertex shader moves its vertices beyond the instance world matrix, from reflection alone. ClassifyVertexShader
// applies it once the instance contract holds; Extended Shadows also applies it to games whose InstanceParam is not the
// 160-byte contract (Sora 1st and Kai declare 192 bytes with a float4x4 world).
inline VsClass ClassifyVertexMotion(const dxbc::Reflection& reflection) {
  const dxbc::ResourceBinding* bones = reflection.FindResource(dxbc::kInputStructured, kBonesSlot);
  if ((bones != nullptr && bones->stride == kBonesStride) || reflection.HasInput("BLENDINDICES")) return VsClass::Skinned;

  const dxbc::ResourceBinding* camera_cb = reflection.FindResource(dxbc::kInputCBuffer, kSceneCbSlot);
  if (camera_cb == nullptr || camera_cb->name != kSceneCbName) return VsClass::OtherView;

  if (reflection.UsesVariable("windWaveTime_g") || reflection.UsesVariable("windForce_g")
      || reflection.UsesVariable("windWaveFrequency_g") || reflection.UsesVariable("windDirection_g")) {
    return VsClass::Wind;
  }
  if (reflection.UsesVariable("viewInv_g") || reflection.UsesVariable("view_g")) return VsClass::Billboard;
  if (reflection.UsesVariable("gameTime_g") || reflection.UsesVariable("sceneTime_g")) return VsClass::Animated;
  return VsClass::Rigid;
}

inline VsClass ClassifyVertexShader(const dxbc::Reflection& reflection) {
  if (!reflection.valid) return VsClass::ParseFailed;

  const dxbc::ResourceBinding* instances = reflection.FindResource(dxbc::kInputStructured, kInstanceSlot);
  if (instances == nullptr || instances->stride != kInstanceStride) return VsClass::NotInstanced;

  // cb_instance at b1 must feed the element index from its first int.
  const dxbc::ResourceBinding* instance_cb = reflection.FindResource(dxbc::kInputCBuffer, kInstanceCbSlot);
  if (instance_cb == nullptr) return VsClass::NotInstanced;
  const dxbc::ConstantBuffer* instance_cb_layout = reflection.FindConstantBuffer(instance_cb->name, 0u);
  bool reads_offset = false;
  if (instance_cb_layout != nullptr) {
    for (const auto& variable : instance_cb_layout->variables) {
      if (variable.offset == 0u && variable.used) reads_offset = true;
    }
  }
  if (!reads_offset) return VsClass::NotInstanced;

  if (!HasContractWorldLayout(reflection, *instances)) return VsClass::BadLayout;
  if (!reflection.HasInput("POSITION", 0u)) return VsClass::NoPosition;

  // Any buffer or texture input besides the instances (and the bones of the
  // skinned path) means the transform or the instance index depends on data
  // the contract does not model, e.g. instanceIndices_g indirection.
  for (const auto& resource : reflection.resources) {
    const bool buffer_or_texture = resource.type == dxbc::kInputTBuffer
                                   || resource.type == dxbc::kInputTexture
                                   || resource.type == dxbc::kInputStructured
                                   || resource.type == dxbc::kInputByteAddress;
    if (!buffer_or_texture || &resource == instances) continue;
    if (resource.type == dxbc::kInputStructured && resource.bind_point == kBonesSlot && resource.stride == kBonesStride) continue;
    return VsClass::ExtraInputs;
  }
  return ClassifyVertexMotion(reflection);
}

// Why an alpha-tested pixel shader does or does not get the contract material
// layout. Names: AlphaMaterialReasonName.
enum class AlphaMaterialReason : uint8_t {
  Ok,
  NoReflection,
  NoT0,
  NoB5,
  NoCbLayout,
  NoThresholdVar,
  ThresholdUnused,
  ThresholdOffsetMismatch,  // threshold misaligned, outside the cb, or overlapping a used variable
  UvScrollMismatch,         // uvScroll0_g missing or not at offset 0 (the trace reads scroll from offset 0)
};

inline const char* AlphaMaterialReasonName(AlphaMaterialReason reason) {
  switch (reason) {
    case AlphaMaterialReason::Ok: return "ok";
    case AlphaMaterialReason::NoReflection: return "no_reflection";
    case AlphaMaterialReason::NoT0: return "no_t0";
    case AlphaMaterialReason::NoB5: return "no_b5";
    case AlphaMaterialReason::NoCbLayout: return "no_cb_layout";
    case AlphaMaterialReason::NoThresholdVar: return "no_threshold_var";
    case AlphaMaterialReason::ThresholdUnused: return "threshold_unused";
    case AlphaMaterialReason::ThresholdOffsetMismatch: return "threshold_offset_mismatch";
    case AlphaMaterialReason::UvScrollMismatch: return "uv_scroll_mismatch";
  }
  return "unknown";
}

// An alpha-tested pixel shader samples its cutout texture (t0) and reads the
// threshold from the material cb (b5) at the offset the shader uses. threshold_offset
// receives the threshold variable's offset (-1 when not found).
inline AlphaMaterialReason ClassifyAlphaMaterial(const dxbc::Reflection& reflection, int32_t* threshold_offset) {
  *threshold_offset = -1;
  if (!reflection.valid) return AlphaMaterialReason::NoReflection;
  const dxbc::ResourceBinding* texture = reflection.FindResource(dxbc::kInputTexture, kAlphaTexSlot);
  if (texture == nullptr) return AlphaMaterialReason::NoT0;
  const dxbc::ResourceBinding* material = reflection.FindResource(dxbc::kInputCBuffer, kAlphaMaterialSlot);
  if (material == nullptr) return AlphaMaterialReason::NoB5;
  const dxbc::ConstantBuffer* layout = reflection.FindConstantBuffer(material->name, 0u);
  if (layout == nullptr) return AlphaMaterialReason::NoCbLayout;
  for (const auto& variable : layout->variables) {
    if (variable.name != "alphaTestThreshold_g") continue;
    *threshold_offset = static_cast<int32_t>(variable.offset);
    if (!variable.used) return AlphaMaterialReason::ThresholdUnused;
    if (variable.offset % 4u != 0u || variable.offset + sizeof(float) > layout->size) {
      return AlphaMaterialReason::ThresholdOffsetMismatch;
    }
    for (const auto& other : layout->variables) {
      const bool overlaps = other.offset < variable.offset + sizeof(float) && variable.offset < other.offset + other.size;
      if (other.name != variable.name && other.used && overlaps) return AlphaMaterialReason::ThresholdOffsetMismatch;
    }
    bool scroll_at_zero = false;
    for (const auto& other : layout->variables) {
      if (other.name == "uvScroll0_g") scroll_at_zero = other.offset == kAlphaUvScrollOffset;
    }
    return scroll_at_zero ? AlphaMaterialReason::Ok : AlphaMaterialReason::UvScrollMismatch;
  }
  return AlphaMaterialReason::NoThresholdVar;
}

// A74 D0/M1: a forward-reflection pixel shader samples texEnvMap_g at t17 with SmplCube_s at s14 and declares
// SV_Position0. Everything here comes from the shader's own reflection; sites are found in SHEX by dxbc_patch.hpp.
enum class ForwardEnvVerdict : uint8_t {
  No,
  ParseFailed,
  NotForwardEnv,
  ForwardEnv,
};

inline const char* ForwardEnvVerdictName(ForwardEnvVerdict verdict) {
  switch (verdict) {
    case ForwardEnvVerdict::ParseFailed:   return "parse_failed";
    case ForwardEnvVerdict::NotForwardEnv: return "not_forward_env";
    case ForwardEnvVerdict::ForwardEnv:    return "forward_env";
    default:                               return "no";
  }
}

struct ForwardEnvInfo {
  uint32_t hash = 0u;
  uint8_t major = 0u;
  uint8_t minor = 0u;
  ForwardEnvVerdict verdict = ForwardEnvVerdict::No;
  int16_t metalness_offset = -1;
  int16_t roughness_offset = -1;
  int16_t fresnel0_offset = -1;
  bool material = false;  // binds cb_local (b5) and cb_tex_swizzle (b10); fullscreen lighting false positives do not
  // A74 F1: MRT0 .w literal when the only o1.w writer is mov from an immediate; -1 when computed (GBufferFlagLiteral).
  int32_t gbuffer_flag = -1;
  std::string patch;      // A74 M1.6, set by SnapshotForwardEnv: "patched sites=N", "refused: ...", or "vanilla: ..."
  std::vector<uint32_t> srv_slots;
  std::vector<uint32_t> cbv_slots;
  std::vector<uint32_t> free_srv_slots;
  std::vector<uint32_t> free_cbv_slots;
};

inline ForwardEnvInfo ClassifyForwardEnv(const dxbc::Reflection& reflection) {
  ForwardEnvInfo info;
  info.major = reflection.major;
  info.minor = reflection.minor;
  if (!reflection.valid) {
    info.verdict = ForwardEnvVerdict::ParseFailed;
    return info;
  }
  const dxbc::ResourceBinding* texture = reflection.FindResource(dxbc::kInputTexture, kForwardEnvTextureSlot);
  const dxbc::ResourceBinding* sampler = reflection.FindResource(dxbc::kInputSampler, kForwardEnvSamplerSlot);
  bool position = false;
  for (const dxbc::SignatureElement& input : reflection.inputs) {
    if (input.system_value == dxbc::kSystemValuePosition && input.semantic_index == 0u) position = true;
  }
  // The RDEF name of the s14 cube sampler is "SmplCube" in some shaders and
  // "SmplCube_s" in the live census; the bind point is the stable contract.
  const bool sampler_name = sampler != nullptr
      && (sampler->name == kForwardEnvSamplerName || sampler->name == "SmplCube");
  if (texture == nullptr || texture->name != kForwardEnvTextureName || !sampler_name || !position) {
    info.verdict = ForwardEnvVerdict::NotForwardEnv;
    return info;
  }
  info.verdict = ForwardEnvVerdict::ForwardEnv;

  for (const dxbc::ResourceBinding& resource : reflection.resources) {
    if (resource.type == dxbc::kInputTexture || resource.type == dxbc::kInputTBuffer
        || resource.type == dxbc::kInputStructured || resource.type == dxbc::kInputByteAddress) {
      info.srv_slots.push_back(resource.bind_point);
    }
    if (resource.type == dxbc::kInputCBuffer) info.cbv_slots.push_back(resource.bind_point);
  }
  std::sort(info.srv_slots.begin(), info.srv_slots.end());
  info.srv_slots.erase(std::unique(info.srv_slots.begin(), info.srv_slots.end()), info.srv_slots.end());
  std::sort(info.cbv_slots.begin(), info.cbv_slots.end());
  info.cbv_slots.erase(std::unique(info.cbv_slots.begin(), info.cbv_slots.end()), info.cbv_slots.end());
  for (uint32_t slot = 0u; slot < kForwardEnvMaxSlotScan; ++slot) {
    if (std::find(info.srv_slots.begin(), info.srv_slots.end(), slot) == info.srv_slots.end()) {
      info.free_srv_slots.push_back(slot);
    }
    if (std::find(info.cbv_slots.begin(), info.cbv_slots.end(), slot) == info.cbv_slots.end()) {
      info.free_cbv_slots.push_back(slot);
    }
  }

  const dxbc::ResourceBinding* material = reflection.FindResource(dxbc::kInputCBuffer, kForwardEnvMaterialSlot);
  info.material = material != nullptr && reflection.FindResource(dxbc::kInputCBuffer, kAlphaSwizzleSlot) != nullptr;
  const dxbc::ConstantBuffer* layout = (material != nullptr ? reflection.FindConstantBuffer(material->name, 0u) : nullptr);
  if (layout != nullptr) {
    for (const dxbc::Variable& variable : layout->variables) {
      if (!variable.used || variable.offset % 4u != 0u || variable.offset + sizeof(float) > layout->size) continue;
      const auto offset = static_cast<int16_t>(variable.offset);
      if (variable.name == "metalness_g") info.metalness_offset = offset;
      if (variable.name == "roughness_g") info.roughness_offset = offset;
      if (variable.name == "fresnel0_g") info.fresnel0_offset = offset;
    }
  }
  return info;
}

// A74 F1: structural patch eligibility (bytecode facts only; the patcher's own refusals come after this).
// Returns nullptr when eligible, else the census status suffix.
inline const char* ForwardEnvIneligibility(const ForwardEnvInfo& info) {
  if (info.verdict != ForwardEnvVerdict::ForwardEnv) return "not_forward_env";
  if (!info.material) return "no_material_cb";
  // Kai writes the flag to o1.z or computes it, so a negative literal is structurally admitted.
  if (info.gbuffer_flag >= 0
      && (static_cast<uint32_t>(info.gbuffer_flag) & (kForwardEnvCharacterFlag | kForwardEnvGlassFlag)) == 0u) {
    return "no_consumer";
  }
  if (!info.srv_slots.empty() && info.srv_slots.back() >= kForwardEnvMaxSrvSlot) return "srv_slot_beyond_capture";
  return nullptr;
}

inline PsClass ClassifyPixelShader(const dxbc::Reflection& reflection) {
  if (!reflection.valid) return PsClass::ParseFailed;
  // Discard alone is not enough: opaque map objects discard for the dithered
  // near-camera fade (ditherMtx_g / disableMapObjNearFade_g). Only the
  // material alpha-test threshold marks cut-out geometry.
  if (reflection.UsesVariable("alphaTestThreshold_g")) return PsClass::AlphaTested;
  return PsClass::Opaque;
}

}  // namespace falcom_world::contract
