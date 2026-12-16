// falcomengine-plus Engine Fix C: half-res tiled directional shadow mask for Kai 0x430ED091.
// One thread per half-res texel samples the full-res depth/normal, picks one cascade with IGN dither, runs a
// 32-tap blocker search plus 32-tap PCF with one sincos rotation, and writes R8_UNORM sun visibility.

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
  float2 invVPSize_g : packoffset(c24.z);
  float sceneTime_g : packoffset(c28.w);
  float2 resolutionScaling_g : packoffset(c49);
  float2 shadowSplitDistance_g : packoffset(c49.z);
  float4x4 shadowMtx_g[3] : packoffset(c50);
  float shadowFadeNear_g : packoffset(c62);
  float shadowFadeRangeInv_g : packoffset(c62.y);
};

cbuffer cb_opt_mask : register(b1)
{
  uint2 full_size : packoffset(c0);
  uint2 half_size : packoffset(c0.z);
  float shadow_base_softness : packoffset(c1);
  float shadow_pcss_jitter_enabled : packoffset(c1.y);
  float shadow_isfast_enabled : packoffset(c1.z);
  float shadow_isfast_texture_loaded : packoffset(c1.w);
  float shadow_isfast_jitter_amount : packoffset(c2);
  float shadow_isfast_jitter_speed : packoffset(c2.y);
  float shadow_isfast_seed_offset : packoffset(c2.z);
  float cs_noise_frame : packoffset(c2.w);
};

Texture2D<float> depthTexture : register(t0);
Texture2DArray<float4> shadowMaps : register(t1);
Texture3D<float2> isfast_noise : register(t2);

SamplerState samPoint_s : register(s0);
SamplerState SmplMirror_s : register(s1);
SamplerComparisonState SmplShadow_s : register(s2);

RWTexture2D<unorm float> halfMaskOut : register(u0);

static const float2 kVogel32[32] = {
    float2(0.125000000, 0.000000000),
    float2(-0.159645045, 0.146247939),
    float2(0.024436233, -0.278438271),
    float2(0.201222239, 0.262458779),
    float2(-0.369267557, -0.065318232),
    float2(0.349802466, -0.222515695),
    float2(-0.117002080, 0.435241902),
    float2(-0.223135653, -0.429634124),
    float2(0.484115115, 0.176798065),
    float2(-0.503641109, 0.207895727),
    float2(0.242788296, -0.518824482),
    float2(0.179414372, 0.572001296),
    float2(-0.540757005, -0.313379740),
    float2(0.634369524, -0.139464358),
    float2(-0.387145847, 0.550675125),
    float2(-0.089439652, -0.690199644),
    float2(0.549071755, 0.462758261),
    float2(-0.738878471, 0.030554941),
    float2(0.538955128, -0.536332332),
    float2(-0.036058190, 0.779791515),
    float2(-0.512817529, -0.614526796),
    float2(0.812359593, 0.109301839),
    float2(-0.688310643, 0.478908612),
    float2(0.188086063, -0.836061381),
    float2(0.435033261, 0.759191058),
    float2(-0.850448409, -0.271316244),
    float2(0.826102404, -0.381680257),
    float2(-0.357888208, 0.855155559),
    float2(-0.319407328, -0.888033760),
    float2(0.849908632, 0.446688166),
    float2(-0.944034648, 0.248844495),
    float2(0.536595815, -0.834529766),
};

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
  if (dtid.x >= half_size.x || dtid.y >= half_size.y) return;
  if (full_size.x == 0u || full_size.y == 0u) {
    halfMaskOut[dtid.xy] = 1.0;
    return;
  }

  const uint2 full_px = min(dtid.xy * 2u, full_size - 1u);
  const float2 uv_vp = (float2(full_px) + 0.5) * invVPSize_g;
  const float2 uv_tex = uv_vp * resolutionScaling_g;
  const float depth = depthTexture.SampleLevel(samPoint_s, uv_tex, 0).x;
  if (depth <= 0.0) {
    halfMaskOut[dtid.xy] = 1.0;
    return;
  }

  const float4 clip = float4(uv_vp * float2(2.0, -2.0) + float2(-1.0, 1.0), depth, 1.0);
  const float4 world_h = float4(
      dot(clip, viewProjInv_g._m00_m10_m20_m30),
      dot(clip, viewProjInv_g._m01_m11_m21_m31),
      dot(clip, viewProjInv_g._m02_m12_m22_m32),
      dot(clip, viewProjInv_g._m03_m13_m23_m33));
  const float3 world_pos = world_h.xyz / world_h.w;
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float dist = length(world_pos - camera);
  const float2 pixel_dtid = float2(dtid.xy);
  const float ign_static = frac(52.9829189 * frac(dot(pixel_dtid, float2(0.06711056, 0.00583715))));
  const uint jitter_frame =
      (uint)max(sceneTime_g * max(shadow_isfast_jitter_speed, 0.0), 0.0) % 64u;
  const float ign_temporal = frac(52.9829189 * frac(dot(
      pixel_dtid + 5.588238 * (float)jitter_frame, float2(0.06711056, 0.00583715))));
  const float ign_phase = lerp(ign_static, ign_temporal, saturate(shadow_isfast_jitter_amount));

  float2 isfast_sample = float2(0.0, 0.0);
  bool isfast_active = false;
  if (shadow_pcss_jitter_enabled >= 0.5 && shadow_isfast_enabled >= 0.5
      && shadow_isfast_texture_loaded >= 0.5) {
    uint isfast_w, isfast_h, isfast_d;
    isfast_noise.GetDimensions(isfast_w, isfast_h, isfast_d);
    if (isfast_w > 0u && isfast_d > 0u) {
      const uint isfast_frame = (uint)max(sceneTime_g * 60.0, 0.0) % 64u;
      const float3 uvw = float3(
          frac((pixel_dtid + 0.5) / (float)isfast_w),
          ((float)(isfast_frame % isfast_d) + 0.5) / (float)isfast_d);
      isfast_sample = isfast_noise.SampleLevel(samPoint_s, uvw, 0);
      isfast_active = true;
    }
  }
  const float cascade_dither = isfast_active ? isfast_sample.y : ign_phase;

  uint cascade = 0u;
  if (dist > shadowSplitDistance_g.y) {
    cascade = 2u;
  } else if (dist > shadowSplitDistance_g.y - 5.0) {
    const float blend = (dist - (shadowSplitDistance_g.y - 5.0)) * 0.2;
    cascade = (cascade_dither < blend) ? 2u : 1u;
  } else if (dist > shadowSplitDistance_g.x) {
    cascade = 1u;
  } else if (dist > shadowSplitDistance_g.x - 5.0) {
    const float blend = (dist - (shadowSplitDistance_g.x - 5.0)) * 0.2;
    cascade = (cascade_dither < blend) ? 1u : 0u;
  }

  const float3 shadow_w = float3(dot(float4(world_pos, 1.0), shadowMtx_g[cascade]._m00_m10_m20_m30),
                                 dot(float4(world_pos, 1.0), shadowMtx_g[cascade]._m01_m11_m21_m31),
                                 dot(float4(world_pos, 1.0), shadowMtx_g[cascade]._m02_m12_m22_m32));
  const float shadow_w_d = dot(float4(world_pos, 1.0), shadowMtx_g[cascade]._m03_m13_m23_m33);
  const float3 shadow_pos = shadow_w / shadow_w_d;
  if (shadow_pos.x < 0.0 || shadow_pos.x > 1.0 || shadow_pos.y < 0.0 || shadow_pos.y > 1.0) {
    halfMaskOut[dtid.xy] = 1.0;
    return;
  }

  // Falcom scales both cascade 0 and 1 by split.x in the near branch, and both cascade 1 and 2 by split.y in the far branch.
  const float split = (dist > shadowSplitDistance_g.y - 5.0) ? shadowSplitDistance_g.y : shadowSplitDistance_g.x;
  const float2 base_scale = float2(0.00124999997, 0.000624999986) * (30.0 / split);
  const float2 blocker_radius = base_scale * (shadow_pos.z - 6.0) / shadow_pos.z;

  float jitter_angle = 6.28318548 * (shadow_pcss_jitter_enabled >= 0.5 ? ign_phase : ign_static);
  if (isfast_active) {
    jitter_angle = isfast_sample.x * 6.28318548;
  }
  float jitter_sin, jitter_cos;
  sincos(jitter_angle, jitter_sin, jitter_cos);
  const float2x2 rot = float2x2(jitter_cos, -jitter_sin, jitter_sin, jitter_cos);
  const float slice = (float)cascade;

  float blocker_sum = 0.0;
  uint blocker_count = 0u;
  [unroll]
  for (uint i = 0u; i < 32u; ++i) {
    const float2 offset = mul(rot, kVogel32[i]) * blocker_radius;
    const float sample_z = shadowMaps.SampleLevel(SmplMirror_s, float3(shadow_pos.xy + offset, slice), 0).x;
    if (sample_z < shadow_pos.z) {
      blocker_sum += sample_z;
      blocker_count += 1u;
    }
  }

  float visibility = 1.0;
  if (blocker_count > 0u) {
    const float avg_blocker = blocker_sum / (float)blocker_count;
    const float softness = 60.0 * min(0.05, shadow_pos.z - avg_blocker) + shadow_base_softness;
    uint shadow_w_px, shadow_h_px, shadow_d, shadow_mips;
    shadowMaps.GetDimensions(0, shadow_w_px, shadow_h_px, shadow_d, shadow_mips);
    const float2 filter_radius =
        max(1.0 / float2(shadow_w_px, shadow_h_px), softness * base_scale);
    float filter_sum = 0.0;
    [unroll]
    for (uint j = 0u; j < 32u; ++j) {
      const float2 offset = mul(rot, kVogel32[j]) * filter_radius;
      filter_sum += shadowMaps.SampleCmpLevelZero(SmplShadow_s, float3(shadow_pos.xy + offset, slice),
                                                  shadow_pos.z).x;
    }
    visibility = filter_sum * (1.0 / 32.0);
  }

  if (dist > shadowSplitDistance_g.y - 5.0) {
    const float fade = saturate((dist - shadowFadeNear_g) * shadowFadeRangeInv_g);
    visibility = fade * (1.0 - visibility) + visibility;
  }
  halfMaskOut[dtid.xy] = saturate(visibility);
}
