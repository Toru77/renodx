// wrv_spec_cone.cs_5_0.hlsl - WRV M3.1/M3.2 specular cone trace.
//
// One thread per trace texel (Trace Resolution Full/Half/Quarter of the internal depth size). Reads the reflection guide
// at the texel's representative full-resolution pixel, reconstructs the surface, and marches a cone of the
// Falcom-matched half-angle through the six-face anisotropic clipmap with the shared WrvSampleAnisoFaces. Steps start at
// P + N * Start Offset * C0 voxel and grow with the cone width; the march stops at Max Distance or when the accumulated
// opacity reaches the cutoff. The remaining transmittance takes the Miss Fallback: the M2.8b remembered sky, the
// environment cube at the Falcom-matched mip, or their confidence blend.
//
// M3.2 hand-off: the screen-space trace ran first and wrote a hit confidence per trace texel. This pass turns it into the
// hand-off weight (hit confidence x roughness fade x grazing fade x edge fade x Confidence Strength) and takes the
// screen-space radiance where it is confident, tracing the cone only where the weight is below 0.99. The hit distance and
// the weight are kept for the M3.3 denoiser and the debug views.
//
// Inputs: t0 guide, t1 depth, t2 mrt0, t3 resolved sky (optional), t4 environment cube (optional), t6 screen-space result
// and confidence, t7 screen-space hit distance, t10..t15 face radiance, b0 cb_scene, b10 WrvReflection, b11 WrvClipmap,
// b12 WrvPass. s0 face sampler, s1 linear clamp.
// Outputs: u0 rgb radiance + coverage, u1 hit distance, u2 (screen-space weight, cone occlusion) for the debug views.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"
#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_refl_guide : register(t0);
Texture2D<float4> g_depth : register(t1);
Texture2D<uint4> g_mrt0 : register(t2);
Texture2D<float4> g_sky : register(t3);
TextureCube<float4> g_env_cube : register(t4);
Texture2D<float4> g_ssr_result : register(t6);
Texture2D<float> g_ssr_distance : register(t7);
RWTexture2D<float4> g_refl_cone : register(u0);
RWTexture2D<float> g_refl_cone_distance : register(u1);
RWTexture2D<float2> g_refl_source : register(u2);

SamplerState g_face_sampler : register(s0);
SamplerState g_sky_sampler : register(s1);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

static const float kConeMinAlpha = 1e-4;

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  const uint trace_w = refl_dims.x;
  const uint trace_h = refl_dims.y;
  const uint full_w = refl_dims.z;
  const uint full_h = refl_dims.w;
  if (trace_w == 0u || trace_h == 0u || tp.x >= trace_w || tp.y >= trace_h) return;

  const uint divisor = max(refl_flags.z, 1u);
  const uint2 pf = min(tp * divisor + divisor / 2u, max(uint2(full_w, full_h), uint2(1u, 1u)) - 1u);
  const float2 uv = (float2(pf) + 0.5) / float2(full_w, full_h);
  const float4 guide = g_refl_guide.Load(int3(pf, 0));
  if (guide.z <= 0.0) {
    g_refl_cone[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_refl_cone_distance[tp] = 0.0;
    g_refl_source[tp] = float2(0.0, 0.0);
    return;
  }

  const float depth = g_depth.Load(int3(pf, 0)).x;
  const bool is_sky = (refl_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  if (is_sky) {
    g_refl_cone[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_refl_cone_distance[tp] = 0.0;
    g_refl_source[tp] = float2(0.0, 0.0);
    return;
  }

  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 position = world_h.xyz / max(world_h.w, 1e-6);
  const float3 normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(pf, 0)).xy);
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float3 view_dir = normalize(position - camera);
  const float3 reflection_dir = reflect(view_dir, normal);

  const float voxel_c0 = max(wrv_cascade_voxel_size[0].x, 1e-4);
  const float3 origin = position + normal * (max(refl_cone.z, 0.0) * voxel_c0);
  const float env_face = max(refl_miss.z, 1.0);
  const float env_levels = max(refl_miss.w, 1.0);
  const float half_angle = WrvReflectionHalfAngle(guide.x);
  const float tan_half = max(tan(max(half_angle, 1e-4)), 1e-4);
  const float max_distance = max(refl_trace.y, 1e-3);
  const float step_scale = max(refl_cone.y, 0.01);
  const float leak_bias = max(refl_denoise.w, 0.0);
  const uint max_steps = clamp((uint)refl_cone.x, 1u, 256u);
  const float opacity_cutoff = saturate(refl_cone.w);

  // M3.2 hand-off weight. The screen-space hit confidence is faded out as the guide gets rough, as the surface turns to
  // face the camera, and toward the screen border, then scaled by Confidence Strength. 1 means the screen-space hit fully
  // replaces this texel's cone.
  float4 ssr = float4(0.0, 0.0, 0.0, 0.0);
  float ssr_distance = 0.0;
  float ssr_weight = 0.0;
  if (refl_ssr.x != 0u) {
    ssr = g_ssr_result.Load(int3(tp, 0));
    ssr_distance = g_ssr_distance.Load(int3(tp, 0));
    const float grazing =
        1.0 - smoothstep(refl_ssr_fade.z, max(refl_ssr_fade.w, refl_ssr_fade.z + 1e-3),
                         saturate(dot(normal, -view_dir)));
    const float roughness_fade =
        1.0 - smoothstep(refl_ssr_fade.x, refl_ssr_fade.x + max(refl_ssr_fade.y, 1e-3), guide.x);
    const float2 border_width =
        max(refl_ssr_hit.x * float2((float)full_h / (float)full_w, 1.0), 1e-5);
    const float2 border = smoothstep(0.0, border_width, uv) * (1.0 - smoothstep(1.0 - border_width, 1.0, uv));
    ssr_weight = saturate(saturate(ssr.a) * roughness_fade * grazing * border.x * border.y
                          * max(refl_ssr_hit.y, 0.0));
  }

  float3 radiance = 0.0;
  float occlusion = 0.0;
  float hit_distance = 0.0;
  // The cone's own opacity before the miss fallback: the debug view's cone-versus-fallback split.
  float cone_hit = 0.0;
  if (ssr_weight < 0.99) {
    float travel = max(voxel_c0 * 0.5, 1e-3);
    [loop]
    for (uint step = 0u; step < max_steps; ++step) {
      if (travel > max_distance) break;
      const float diameter = max(2.0 * travel * tan_half, 1e-3);
      uint cascade = 0u;
      bool in_bounds = false;
      const float4 sample = WrvSampleAnisoFaces(origin + reflection_dir * travel, reflection_dir, diameter, 1.0,
                                                g_face_sampler, cascade, in_bounds);
      if (!in_bounds) break;
      const float voxel_c = max(wrv_cascade_voxel_size[cascade].x, voxel_c0);
      const float step_length = max(voxel_c, diameter * 0.75 * step_scale);
      if (sample.a > kConeMinAlpha) {
        const float opacity = saturate(sample.a * leak_bias);
        const float step_alpha =
            1.0 - pow(max(1.0 - opacity, kConeMinAlpha), step_length / max(diameter, voxel_c));
        if (hit_distance <= 0.0) hit_distance = travel;
        radiance += (1.0 - occlusion) * step_alpha * sample.rgb;
        occlusion += (1.0 - occlusion) * step_alpha;
      }
      if (occlusion >= opacity_cutoff) break;
      travel += step_length;
    }
    cone_hit = occlusion;

    // Miss fallback: fill the remaining transmittance. The mode is 0 Sky + Env cube, 1 Env cube only, 2 Sky only, 3 Black.
    const uint mode = (uint)refl_miss.x;
    const float miss_strength = max(refl_miss.y, 0.0);
    const float remain = 1.0 - occlusion;
    if (remain > 1e-3 && mode != 3u) {
      float3 env = 0.0;
      float env_weight = 0.0;
      if ((mode == 0u || mode == 1u) && refl_miss.z > 0.0 && refl_miss.w > 0.0) {
        const float env_mip = saturate(guide.x) * max(env_levels - 1.0, 0.0);
        const float3 sampled = g_env_cube.SampleLevel(g_sky_sampler, float3(1.0, -1.0, -1.0) * reflection_dir, env_mip).rgb;
        if (all(isfinite(sampled))) {
          env = max(sampled, 0.0);
          env_weight = 1.0;
        }
      }
      float3 sky_value = 0.0;
      float sky_confidence = 0.0;
      if (mode == 0u || mode == 2u) {
        uint sky_w = 0u;
        uint sky_h = 0u;
        g_sky.GetDimensions(sky_w, sky_h);
        if (sky_w > 0u && sky_h > 0u) {
          float3 sky_dir = float3(reflection_dir.x, max(reflection_dir.y, 0.0), reflection_dir.z);
          const float sky_length = length(sky_dir);
          sky_dir = sky_length > 1e-6 ? sky_dir / sky_length : float3(0.0, 1.0, 0.0);
          const float4 sampled = g_sky.SampleLevel(g_sky_sampler, saturate(WrvHemiOctEncode(sky_dir) * 0.5 + 0.5), 0.0);
          if (all(isfinite(sampled.rgb))) {
            sky_value = max(sampled.rgb, 0.0);
            sky_confidence = saturate(sampled.a);
          }
        }
      }
      float3 fallback = 0.0;
      float fallback_weight = 0.0;
      if (mode == 0u) {
        if (env_weight > 0.0) {
          fallback = lerp(env, sky_value, sky_confidence);
          fallback_weight = 1.0;
        } else if (sky_confidence > 0.0) {
          fallback = sky_value * sky_confidence;
          fallback_weight = 1.0;
        }
      } else if (mode == 1u) {
        fallback = env;
        fallback_weight = env_weight;
      } else {
        fallback = sky_value * sky_confidence;
        fallback_weight = sky_confidence > 0.0 ? 1.0 : 0.0;
      }
      radiance += remain * fallback * miss_strength;
      occlusion = saturate(occlusion + remain * fallback_weight * saturate(miss_strength));
    }
  }

  // M3.2: the screen-space hit replaces the share its weight covers; the rest keeps the cone (with its own fallback). The
  // resolve's coverage, and so t52.a, is whichever of the two actually supplied the reflection.
  radiance = lerp(radiance, ssr.rgb, ssr_weight);
  if (ssr_weight > 0.5) hit_distance = ssr_distance;

  g_refl_cone[tp] = float4(WrvClampFp16(radiance), saturate(max(occlusion, ssr_weight)));
  g_refl_cone_distance[tp] = min(hit_distance, 65000.0);
  g_refl_source[tp] = float2(ssr_weight, cone_hit);
}
