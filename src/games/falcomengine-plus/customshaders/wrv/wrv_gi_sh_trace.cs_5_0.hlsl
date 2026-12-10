// wrv_gi_sh_trace.cs_5_0.hlsl - WRV M2.2 Order-1 SH voxel cone trace.
//
// One thread per SH trace texel (1/2, 1/4, 1/8 or 1/16 of the internal depth size). Reads the packed depth-normal
// pyramid at the trace mip, traces a stratified cosine-hemisphere cone set through the existing six-face anisotropic
// clipmap, and projects the accumulated radiance into Order-1 SH instead of collapsing it to one colour: that extra
// directional data is what keeps normal-mapped surface detail alive after the upsampling chain (Matos).
//
// Without IS-FAST the trace is 100% deterministic: the cone directions come from the Hammersley radical inverse and the
// cosine layer (i + 0.5) / count, so nothing jitters with the frame index. While GI Temporal reprojects, the IS-FAST
// volume shifts each texel's cosine layer and azimuth instead (see WrvShHammersleyHemisphere). Cones are clamped to the
// upper hemisphere and start `WrvConeNormalBias` voxels along the normal, which is mathematically the article's
// full-sphere trace with the back hemisphere weighted zero, and keeps every cone in front of the thin wall the surface
// rests on.
//
// Calibration is explicit and matches the article's commented-out steps: `scalar = 2*PI / cone_count` is the exact
// hemisphere solid-angle weight, `WrvGiShCalibration` selects the 2/3 cosine-irradiance convolution (default, which
// reproduces M2.1's normalised Lambertian `wrv_gi_intensity = 1.0`) or the paper's raw coefficients, and
// `WrvGiShDeringing` applies the Sloan non-negative clamp.
//
// Inputs: t0 packed dn (trace mip), t1 IS-FAST noise (optional), t10..t15 previous-frame face radiance, b0 cb_scene,
// b10 WrvSh, b11 WrvClipmap, b12 WrvPass, s0 linear-wrap-XY/clamp-Z face sampler. Outputs: u0 SHA, u1 SHB, u2 SHC
// (Color L1 only), u3 the cosine-weighted share of the hemisphere the trace hit.

#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"

Texture2D<float4> g_dn : register(t0);
Texture3D<float2> g_isfast_noise : register(t1);
RWTexture2D<float4> g_sh_a : register(u0);
RWTexture2D<float4> g_sh_b : register(u1);
RWTexture2D<float4> g_sh_c : register(u2);
RWTexture2D<float> g_sh_coverage : register(u3);

SamplerState g_face_sampler : register(s0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

static const float kWrvShConeStopAlpha = 0.98;
static const float kWrvShConeMinAlpha = 1e-4;
// Sloan's non-negative bound for an Order-1 lobe: ||L1|| <= L0 / sqrt(3).
static const float kWrvShDeringingCap = 0.57735027;

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  const uint trace_w = sh_dims.x;
  const uint trace_h = sh_dims.y;
  if (trace_w == 0u || trace_h == 0u || tp.x >= trace_w || tp.y >= trace_h) return;

  const bool luma_l1 = (sh_flags.x & WRV_SH_FLAG_LUMA_L1) != 0u;
  float2 sh_noise = float2(0.5, 0.0);
  if ((sh_flags.x & WRV_SH_FLAG_ISFAST_NOISE) != 0u) {
    sh_noise = g_isfast_noise.Load(int4(int2(tp & 127u), int(sh_flags.w) & 31, 0)).rg;
  }
  const float4 dn = g_dn.Load(int3(tp, 0));
  if (dn.g < 0.5) {
    g_sh_a[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_sh_b[tp] = float4(0.0, 0.0, 0.0, 0.0);
    if (!luma_l1) g_sh_c[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_sh_coverage[tp] = 0.0;
    return;
  }

  // The pyramid stores camera-relative Euclidean distance / 256, so unprojecting the pixel's own ray and walking it by
  // that distance lands exactly on the surface the packed texel represents.
  const float2 uv = (float2(tp) + 0.5) / float2(trace_w, trace_h);
  const bool depth_inverted = (sh_flags.x & WRV_SH_FLAG_DEPTH_INVERTED) != 0u;
  const float4 ray_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth_inverted ? 0.001 : 0.999, 1.0),
                           viewProjInv_g);
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float3 ray_dir = normalize(ray_h.xyz / max(ray_h.w, 1e-6) - camera);
  const float3 position = camera + ray_dir * (dn.r / sh_upscale.z);
  const float3 normal = WrvShUnpackNormal(dn);

  const uint cone_count = clamp(sh_flags.y, 1u, 32u);
  const uint step_count = clamp(sh_flags.z, 1u, 64u);
  const float tan_half = max(sh_trace.x, 1e-3);
  const float max_distance = max(sh_trace.y, 0.0);
  const float voxel_c0 = max(wrv_cascade_voxel_size[0].x, 1e-4);
  const float3 origin = position + normal * (sh_trace.z * voxel_c0);
  // The deterministic first step is the lower bound of M2.1's per-cone jitter range; with a fixed start every cone of a
  // given set samples the volume identically on every frame.
  const float first_step = voxel_c0 * 0.75;

  float3 l0 = 0.0;
  float3 l1x = 0.0;
  float3 l1y = 0.0;
  float3 l1z = 0.0;
  // Probe coverage: the cosine-weighted share of the hemisphere whose cone hit something, which is exactly the part of
  // the probe the volume can replace.
  float coverage_weight_sum = 0.0;
  float coverage_hit_sum = 0.0;
  [loop]
  for (uint cone = 0u; cone < cone_count; ++cone) {
    const float3 direction = WrvShHammersleyHemisphere(cone, cone_count, normal, sh_noise);
    float occlusion = 0.0;
    float3 radiance = 0.0;
    float distance = first_step;
    [loop]
    for (uint step = 0u; step < step_count; ++step) {
      if (max_distance > 0.0 && distance > max_distance) break;
      const float diameter = max(2.0 * distance * tan_half, 1e-3);
      uint cascade = 0u;
      bool in_bounds = false;
      const float4 sample = WrvSampleAnisoFaces(origin + direction * distance, direction, diameter, 1.0,
                                                g_face_sampler, cascade, in_bounds);
      if (!in_bounds) break;
      const float voxel_c = max(wrv_cascade_voxel_size[cascade].x, voxel_c0);
      const float step_length = max(voxel_c, diameter * 0.75);
      if (sample.a > kWrvShConeMinAlpha) {
        // Same thin-shell correction as M2.1's cone march: a distant wall read at a wide footprint has to darken by
        // the ratio of the step to the footprint, or it sums to black while a near one sums to white.
        const float step_alpha =
            1.0 - pow(max(1.0 - saturate(sample.a), kWrvShConeMinAlpha), step_length / max(diameter, voxel_c));
        radiance += (1.0 - occlusion) * step_alpha * sample.rgb;
        occlusion += (1.0 - occlusion) * step_alpha;
      }
      if (occlusion >= kWrvShConeStopAlpha) break;
      distance += step_length;
    }
    l0 += radiance * WrvShBasis0();
    l1x += radiance * WrvShBasis3(direction);
    l1y += radiance * WrvShBasis1(direction);
    l1z += radiance * WrvShBasis2(direction);
    const float cos_theta = saturate(dot(direction, normal));
    coverage_weight_sum += cos_theta;
    coverage_hit_sum += cos_theta * occlusion;
  }

  // Exact hemisphere solid-angle weight from the article.
  const float scalar = 2.0 * WRV_SH_PI / float(cone_count);
  l0 *= scalar;
  l1x *= scalar;
  l1y *= scalar;
  l1z *= scalar;

  // 1. cosine-irradiance convolution. A1 = 2/3 is Ramamoorthi-Hanrahan's Lambertian A1; the article offers the raw
  // coefficients as the alternative, which the user selects explicitly.
  if ((sh_flags.x & WRV_SH_FLAG_PAPER_RAW) == 0u) {
    const float a1 = 2.0 / 3.0;
    l1x *= a1;
    l1y *= a1;
    l1z *= a1;
  }

  // 2. Sloan non-negative deringing, applied selectively so valid smooth directional GI keeps its full amplitude.
  const float deringing = saturate(sh_trace.w);
  if (deringing > 0.0) {
    if (luma_l1) {
      const float3 l1_luma = float3(WrvShLuma(l1x), WrvShLuma(l1y), WrvShLuma(l1z));
      const float cap = max(WrvShLuma(l0), 0.0) * kWrvShDeringingCap;
      const float magnitude = length(l1_luma);
      const float scale = lerp(1.0, min(1.0, cap / max(magnitude, 1e-6)), deringing);
      l1x *= scale;
      l1y *= scale;
      l1z *= scale;
    } else {
      const float3 cap = max(l0, 0.0) * kWrvShDeringingCap;
      const float3 magnitude = float3(length(float3(l1x.r, l1y.r, l1z.r)),
                                      length(float3(l1x.g, l1y.g, l1z.g)),
                                      length(float3(l1x.b, l1y.b, l1z.b)));
      const float3 scale = lerp(1.0.xxx, min(1.0.xxx, cap / max(magnitude, 1e-6.xxx)), deringing.xxx);
      l1x *= scale;
      l1y *= scale;
      l1z *= scale;
    }
  }

  const WrvShL1 sh = {l0, l1x, l1y, l1z};
  if (luma_l1) {
    float4 sha;
    float2 shb;
    WrvShPackLumaL1(sh, sha, shb);
    g_sh_a[tp] = sha;
    g_sh_b[tp] = float4(shb, 0.0, 0.0);
  } else {
    float4 sha;
    float4 shb;
    float4 shc;
    WrvShPackColorL1(sh, sha, shb, shc);
    g_sh_a[tp] = sha;
    g_sh_b[tp] = shb;
    g_sh_c[tp] = shc;
  }
  g_sh_coverage[tp] = coverage_weight_sum > 1e-6 ? saturate(coverage_hit_sum / coverage_weight_sum) : 0.0;
}
