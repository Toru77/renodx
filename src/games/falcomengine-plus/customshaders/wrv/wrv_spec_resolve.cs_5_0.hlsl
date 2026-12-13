// wrv_spec_resolve.cs_5_0.hlsl - WRV M3.1/M3.3 reflection resolve.
//
// One thread per full-resolution internal pixel. Guided upsamples the trace-resolution result with the surface's depth,
// normal and guide roughness, with Karis brightness weighting on the taps so a firefly cannot survive the average.
// Denoiser = Simple keeps the M3.1 interim accumulation: CustomTAA_Reproject moves the previous frame's history, four
// validated history taps are blended by view distance and normal, and the history is clamped to the current
// neighbourhood's mean +/- Temporal Clamp sigma. Denoiser = DNSR and Off only upsample here because the M3.3 DNSR chain
// already filtered at trace resolution; Simple's history weight falls with roughness so mirrors stay short and rough
// surfaces stay stable, and Mirror Sharpness blends the spatial filter and history out as roughness approaches 0.
//
// Inputs: t0 guide, t1 trace result (the probe trace, or the DNSR output), t2 trace distance, t3 depth, t4 mrt0, t5
// motion, t6 history colour, t7 history guide (distance, length, octahedral normal), b0 cb_scene, b10 WrvReflection. s0
// point, s1 linear. Outputs: u0 history colour (rgb radiance, a coverage), u1 history guide.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "../../world/shaders/world_rt_denoise.hlsli"
#include "../taa/taa_reproject.hlsli"
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"
#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_refl_guide : register(t0);
Texture2D<float4> g_refl_trace : register(t1);
Texture2D<float> g_refl_trace_distance : register(t2);
Texture2D<float4> g_depth : register(t3);
Texture2D<uint4> g_mrt0 : register(t4);
Texture2D<float4> g_motion : register(t5);
Texture2D<float4> g_history : register(t6);
Texture2D<float4> g_history_guide : register(t7);
RWTexture2D<float4> g_history_out : register(u0);
RWTexture2D<float4> g_history_guide_out : register(u1);

SamplerState g_samp_point : register(s0);
SamplerState g_samp_linear : register(s1);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

static const float kTemporalDepthReject = 0.2;
static const float kTemporalNormalReject = 0.0;
static const float kHistoryMaxLength = 64.0;

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  const uint full_w = refl_dims.z;
  const uint full_h = refl_dims.w;
  if (full_w == 0u || full_h == 0u || p.x >= full_w || p.y >= full_h) return;

  const float4 center_guide = g_refl_guide.Load(int3(p, 0));
  if (center_guide.z <= 0.0) {
    g_history_out[p] = float4(0.0, 0.0, 0.0, 0.0);
    g_history_guide_out[p] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }

  const float depth = g_depth.Load(int3(p, 0)).x;
  const bool sky = (refl_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  if (sky) {
    g_history_out[p] = float4(0.0, 0.0, 0.0, 0.0);
    g_history_guide_out[p] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }

  const uint divisor = max(refl_flags.z, 1u);
  const uint trace_w = refl_dims.x;
  const uint trace_h = refl_dims.y;
  const float3 normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(p, 0)).xy);
  const float2 uv = (float2(p) + 0.5) / float2(full_w, full_h);
  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 position = world_h.xyz / max(world_h.w, 1e-6);
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float distance_current = length(position - camera);

  // Guided upsample from the trace grid. Each tap is weighted by its bilinear footprint and by how well its own guide
  // texel matches this pixel's depth, normal and roughness.
  const float2 trace_pos = (float2(p) + 0.5) / float(divisor) - 0.5;
  const int2 base = (int2)floor(trace_pos);
  const float2 fraction = trace_pos - floor(trace_pos);
  int2 trace_max = max(int2(trace_w, trace_h), int2(1, 1)) - 1;
  float3 accum = 0.0;
  float accum_coverage = 0.0;
  float weight_sum = 0.0;
  float3 neighborhood_mean = 0.0;
  float3 neighborhood_m2 = 0.0;
  float3 neighborhood_lo = 1e30;
  float3 neighborhood_hi = -1e30;
  float neighborhood_weight = 0.0;
  float3 nearest = 0.0;
  float nearest_coverage = 0.0;
  [unroll]
  for (int tap = 0; tap < 4; ++tap) {
    const int2 q = clamp(base + int2(tap & 1, tap >> 1), int2(0, 0), trace_max);
    const float bilinear = ((tap & 1) != 0 ? fraction.x : (1.0 - fraction.x))
        * ((tap >> 1) != 0 ? fraction.y : (1.0 - fraction.y));
    const float4 trace = g_refl_trace.Load(int3(q, 0));
    if (tap == 0) {
      nearest = trace.rgb;
      nearest_coverage = saturate(trace.a);
    }
    if (bilinear <= 0.0) continue;
    const uint2 tap_pixel = min(uint2(q) * divisor + divisor / 2u, uint2(full_w, full_h) - 1u);
    const float4 tap_guide = g_refl_guide.Load(int3(tap_pixel, 0));
    if (tap_guide.z <= 0.0) continue;
    const float tap_depth = g_depth.Load(int3(tap_pixel, 0)).x;
    const float2 tap_uv = (float2(tap_pixel) + 0.5) / float2(full_w, full_h);
    const float4 tap_world = mul(float4(tap_uv.x * 2.0 - 1.0, 1.0 - tap_uv.y * 2.0, tap_depth, 1.0), viewProjInv_g);
    const float3 tap_position = tap_world.xyz / max(tap_world.w, 1e-6);
    const float3 tap_normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(tap_pixel, 0)).xy);
    const float depth_weight = 1.0 / (abs(length(tap_position - camera) - distance_current) + 0.05);
    const float normal_weight = pow(saturate(dot(normal, tap_normal)), 16.0);
    const float roughness_weight = 1.0 / (abs(tap_guide.x - center_guide.x) + 0.05);
    const float weight = bilinear * depth_weight * normal_weight * roughness_weight * WrvKarisWeight(trace.rgb);
    if (weight <= 0.0) continue;
    accum += weight * trace.rgb;
    accum_coverage += weight * saturate(trace.a);
    weight_sum += weight;
    neighborhood_weight += weight;
    const float3 delta = trace.rgb - neighborhood_mean;
    neighborhood_mean += weight * delta / neighborhood_weight;
    neighborhood_m2 += weight * delta * (trace.rgb - neighborhood_mean);
    neighborhood_lo = min(neighborhood_lo, trace.rgb);
    neighborhood_hi = max(neighborhood_hi, trace.rgb);
  }

  float3 current = weight_sum > 1e-6 ? accum / weight_sum : nearest;
  float current_coverage = weight_sum > 1e-6 ? accum_coverage / weight_sum : nearest_coverage;
  const uint denoiser = (uint)clamp(refl_denoiser.x, 0.0, 2.0);
  const bool simple = denoiser == WRV_REFLECTION_DENOISER_SIMPLE;
  // Mirror Sharpness removes the spatial filter as roughness approaches 0; with one trace texel per pixel the nearest
  // tap already is the whole result. DNSR and Off have already filtered (or chosen not to) at trace resolution.
  float filter = 1.0;
  if (simple) {
    filter = lerp(1.0, saturate(center_guide.x), saturate(refl_denoise.z));
    current = lerp(nearest, current, filter);
  }
  if (weight_sum <= 1e-6) {
    neighborhood_mean = nearest;
    neighborhood_lo = nearest;
    neighborhood_hi = nearest;
    neighborhood_weight = 1.0;
  }
  const float3 variance = neighborhood_weight > 0.0 ? neighborhood_m2 / neighborhood_weight : 0.0;
  const float3 sigma = sqrt(max(variance, 0.0));

  float3 result = current;
  float result_coverage = current_coverage;
  float history_length = 1.0;
  if (simple && refl_flags.w != 0u) {
    float motion_px = 0.0;
    float depth_spread = 0.0;
    const float2 history_uv = CustomTAA_Reproject(
        uv, g_depth, g_samp_point, g_motion, g_samp_linear, float2(1.0, 1.0) / float2(full_w, full_h),
        float2(1.0, 1.0), motion_px, depth_spread);
    const float2 hp = history_uv * float2(full_w, full_h) - 0.5;
    const int2 history_base = (int2)floor(hp);
    const float2 history_fraction = hp - floor(hp);
    float3 history_accum = 0.0;
    float history_coverage_accum = 0.0;
    float history_weight_sum = 0.0;
    float history_length_sum = 0.0;
    [unroll]
    for (int tap = 0; tap < 4; ++tap) {
      const float weight = ((tap & 1) != 0 ? history_fraction.x : (1.0 - history_fraction.x))
          * ((tap >> 1) != 0 ? history_fraction.y : (1.0 - history_fraction.y));
      if (weight <= 0.0) continue;
      const int2 q = history_base + int2(tap & 1, tap >> 1);
      if (q.x < 0 || q.y < 0 || q.x >= (int)full_w || q.y >= (int)full_h) continue;
      const float4 guide = g_history_guide.Load(int3(q, 0));
      if (guide.g < 0.5) continue;
      if (dot(WrvOctDecode(guide.ba), normal) < kTemporalNormalReject) continue;
      if (!TemporalDepthAccept(guide.r, distance_current, kTemporalDepthReject)) continue;
      const float4 history = g_history.Load(int3(q, 0));
      if (!all(isfinite(history)) || !isfinite(guide.g)) continue;
      history_accum += weight * history.rgb;
      history_coverage_accum += weight * saturate(history.a);
      history_weight_sum += weight;
      history_length_sum += weight * guide.g;
    }
    if (history_weight_sum > 1e-6) {
      float3 history = history_accum / history_weight_sum;
      const float history_coverage = history_coverage_accum / history_weight_sum;
      // Neighbourhood clamp: Temporal Clamp sigma around the current mean, then the hard tap range.
      history = clamp(history, neighborhood_mean - sigma * max(refl_denoise.y, 0.1),
                      neighborhood_mean + sigma * max(refl_denoise.y, 0.1));
      history = clamp(history, neighborhood_lo, neighborhood_hi);
      history_length = clamp(history_length_sum / history_weight_sum + 1.0, 1.0, kHistoryMaxLength);
      const float history_weight = saturate(refl_denoise.x) * filter;
      const float alpha = max(1.0 - history_weight, 1.0 / history_length);
      result = lerp(history, current, alpha);
      result_coverage = lerp(history_coverage, current_coverage, alpha);
    }
  }

  if (!all(isfinite(result)) || !isfinite(result_coverage)) {
    result = 0.0;
    result_coverage = 0.0;
    history_length = 0.0;
  }
  g_history_out[p] = float4(WrvClampFp16(result), saturate(result_coverage));
  g_history_guide_out[p] = simple ? float4(distance_current, history_length, WrvOctEncode(normal)) : float4(0.0, 0.0, 0.0, 0.0);
}
