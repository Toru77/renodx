// wrv_sky_capture.cs_5_0.hlsl - WRV M2.8b sky lighting capture.
//
// Sixteen by sixteen hemispherical-octahedral texels of the upper hemisphere (dir.y >= 0, y is up). Each texel projects
// its direction with the scene view-projection captured at the lighting draw; when the depth at its centre and at four
// neighbours a few pixels away is all sky, it remembers the colour under that direction (blended toward the new sample so
// one frame cannot repaint the sky), and otherwise it keeps its colour while its confidence decays. Remembering by world
// direction is what lets the sky survive looking down. The two captures ping-pong because a typed UAV cannot be loaded.
//
// Inputs: t0 the tonemap's colour (HDR scene), t1 the captured lighting depth, t2 the previous capture,
// b0 cb_scene (viewProj_g at c16, resolutionScaling_g at c49), b12 WrvPass (flags.y = depth inverted, flags.w = frame).
// Output: u0 the new capture, rgb sky colour and a confidence 0..1.

#define WRV_GI_SH_NO_CBUFFER
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"

Texture2D<float4> g_color : register(t0);
Texture2D<float> g_depth : register(t1);
Texture2D<float4> g_prev : register(t2);
RWTexture2D<float4> g_out : register(u0);

SamplerState g_point_sampler : register(s0);
SamplerState g_linear_sampler : register(s1);

cbuffer cb_scene : register(b0)
{
  float4x4 viewProj_g : packoffset(c16);
  float2 resolutionScaling_g : packoffset(c49);
};

static const uint kWrvSkySize = 16u;
static const float kWrvSkyBlend = 0.1;
static const float kWrvSkyDecay = 0.9995;
// The remembered sky feeds indirect light, so a bright lamp reflecting off a glossy surface must not set the sky's
// brightness; clamp the luminance and keep the hue.
static const float kWrvSkyMaxLuminance = 10.0;

bool WrvSkyDepth(float2 uv, bool inverted)
{
  const float depth = g_depth.SampleLevel(g_point_sampler, uv, 0.0).x;
  return inverted ? depth <= 0.0 : depth >= 1.0;
}

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  if (tp.x >= kWrvSkySize || tp.y >= kWrvSkySize) return;
  const float4 prev = g_prev.Load(int3(tp, 0));

  uint depth_w;
  uint depth_h;
  g_depth.GetDimensions(depth_w, depth_h);
  if (depth_w == 0u || depth_h == 0u) {
    g_out[tp] = prev;
    return;
  }

  // R2 sub-texel jitter from the frame index: every frame samples the sky slightly off the texel centre, so the 16x16
  // capture accumulates the smooth sky instead of locking onto 256 fixed pixels.
  const float frame = (float)wrv_pass_flags.w;
  const float2 jitter = float2(frac(0.5 + 0.7548776662 * frame), frac(0.5 + 0.5698402910 * frame));
  const float2 cell = (float2(tp) + jitter) / (float)kWrvSkySize;
  const float3 direction = WrvHemiOctDecode(cell * 2.0 - 1.0);

  const float4 clip = mul(float4(direction, 0.0), viewProj_g);
  const bool in_front = clip.w > 0.0;
  const float2 ndc = in_front ? clip.xy / clip.w : float2(0.0, 0.0);
  const float2 uv = ndc * float2(0.5, -0.5) + 0.5;
  // Dynamic resolution: the colour is output-size, so it samples at the output UV; the depth SRV spans a sub-rectangle of
  // its own resource, which is why the same UV is also tested inside that sub-rect. Requiring both tests to read sky can
  // only make the capture more conservative, never remember geometry as sky.
  float2 scaling = resolutionScaling_g;
  if (any(!isfinite(scaling)) || any(scaling <= 0.0) || any(scaling > 1.0)) scaling = float2(1.0, 1.0);
  const float2 scaled_uv = uv * scaling;
  const float2 step_uv = 4.0 / float2(depth_w, depth_h);
  const bool inverted = wrv_pass_flags.y != 0u;

  bool all_sky = in_front && all(uv >= 0.0) && all(uv <= 1.0);
  [unroll]
  for (uint tap = 0u; all_sky && tap < 5u; ++tap) {
    const float2 offset = step_uv * float2(tap == 1u ? -1.0 : (tap == 2u ? 1.0 : 0.0),
                                           tap == 3u ? -1.0 : (tap == 4u ? 1.0 : 0.0));
    all_sky = WrvSkyDepth(uv + offset, inverted) && WrvSkyDepth(scaled_uv + offset, inverted);
  }
  if (!all_sky) {
    g_out[tp] = float4(prev.rgb, prev.a * kWrvSkyDecay);
    return;
  }

  // Bilinear so the output-sized colour follows the sky's own resolution instead of nearest-neighbouring one texel.
  const float3 colour = g_color.SampleLevel(g_linear_sampler, uv, 0.0).rgb;
  if (any(!isfinite(colour))) {
    g_out[tp] = float4(prev.rgb, prev.a * kWrvSkyDecay);
    return;
  }
  const float luminance = WrvShLuma(colour);
  const float3 clamped = (luminance > kWrvSkyMaxLuminance) ? colour * (kWrvSkyMaxLuminance / luminance) : colour;
  const float3 rgb = prev.a > 0.0 ? lerp(prev.rgb, clamped, kWrvSkyBlend) : clamped;
  g_out[tp] = float4(rgb, min(1.0, prev.a + kWrvSkyBlend));
}
