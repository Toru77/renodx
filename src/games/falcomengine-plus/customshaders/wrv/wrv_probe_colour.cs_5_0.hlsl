// wrv_probe_colour.cs_5_0.hlsl - WRV M3.23b reflection probe colour from the screen.
//
// One thread per front probe texel. A texel holds the nearest captured surface in its direction, so the colour that surface
// shows on screen is the colour a reflection hit at that texel should read. The texel decodes to its world point, the point
// is projected with this frame's camera and, where the pixel it lands on is the same surface, that pixel's lit HDR colour is
// stored in the colour cube. A texel the camera cannot see this frame keeps what it had. The cube stores premultiplied
// colour: alpha is a coverage confidence that ramps in over a few frames the first time the screen sees a texel (M3.24d), so
// a lookup divides by it and a newly seen texel fades in instead of jumping from the coarse fill to the exact colour.
//
// Inputs: t0 the tonemap's HDR colour, t1 the captured lighting depth, t2 mrt0, t3 the front probe depth, b0 cb_scene
// (viewInv_g c4, viewProj_g c16, viewProjInv_g c20), b9 WrvProbe, b12 WrvPass (flags.y depth inverted, flags.z profile,
// trace_state.z response float bits, trace_state.w bit 0 mrt0 available). s0 linear clamp.
// Outputs: u0 the front probe colour cube (premultiplied lit colour, a coverage confidence that ramps in over a few
// frames).
//
// The b9 block is declared by wrv_reflection_probe.hlsli.
//
// The write reads the texel it replaces through the UAV to blend toward the new colour, which needs D3D11.1 typed UAV loads
// for RGBA16F; the backend only dispatches this pass when the device reports that, and otherwise keeps the world cache.

#include "wrv_common.hlsli"
#include "wrv_world_cache.hlsli"
#include "wrv_reflection_probe.hlsli"

Texture2D<float4> g_color : register(t0);
Texture2D<float> g_depth : register(t1);
Texture2D<uint4> g_mrt0 : register(t2);
Texture2DArray<uint> g_probe_depth : register(t3);

RWTexture2DArray<float4> g_probe_colour : register(u0);

SamplerState g_linear_sampler : register(s0);

// M3.24d: coverage confidence a texel gains per frame it is seen, so a first-seen texel reaches full alpha in four frames.
static const float kWrvProbeColourFadeIn = 0.25;

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProj_g : packoffset(c16);
  float4x4 viewProjInv_g : packoffset(c20);
};

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  const uint resolution = (uint)round(wrv_probe_params.y);
  if (resolution == 0u || tid.x >= resolution || tid.y >= resolution || tid.z >= kWrvProbeFaceCount) return;

  const uint word = g_probe_depth.Load(int4((int2)tid.xy, (int)tid.z, 0));
  if (word == kWrvProbeEmpty) return;

  const float range = wrv_probe_params.x;
  const float distance = WrvProbeDistance(word, range);
  const float3 direction = WrvProbeDirectionFromTexel(tid.z, tid.xy, resolution);
  const float3 position = wrv_probe_front_centre.xyz + direction * distance;
  const float3 normal = WrvProbeDecodeNormal(word);
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  // Only the side of the surface that faces the camera can be what the pixel at that screen position shows.
  if (dot(normal, camera - position) <= 0.0) return;

  uint depth_w = 0u;
  uint depth_h = 0u;
  g_depth.GetDimensions(depth_w, depth_h);
  if (depth_w == 0u || depth_h == 0u) return;
  const float4 clip = mul(float4(position, 1.0), viewProj_g);
  if (clip.w <= 0.0) return;
  const float2 uv = float2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
  if (uv.x < 0.0 || uv.x >= 1.0 || uv.y < 0.0 || uv.y >= 1.0) return;

  const uint2 pixel = min((uint2)(uv * float2(depth_w, depth_h)), uint2(depth_w, depth_h) - 1u);
  const float depth = g_depth.Load(int3(pixel, 0)).x;
  if ((wrv_pass_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f)) return;

  // Without mrt0 the character test is skipped, exactly as the world-cache write skips it.
  if ((wrv_trace_state.w & 1u) != 0u) {
    uint mrt_w = 0u;
    uint mrt_h = 0u;
    g_mrt0.GetDimensions(mrt_w, mrt_h);
    if (mrt_w != 0u && mrt_h != 0u) {
      const uint2 mrt_px = min((uint2)(uv * float2(mrt_w, mrt_h)), uint2(mrt_w, mrt_h) - 1u);
      if (WrvWCacheIsCharacter(g_mrt0.Load(int3(mrt_px, 0)), wrv_pass_flags.z)) return;
    }
  }

  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 world = world_h.xyz / max(world_h.w, 1e-6);
  const float view_distance = length(camera - position);
  const float match_tolerance = max(WrvProbeThickness(distance, abs(dot(normal, direction))),
                                    max(distance, view_distance) * 0.03);
  if (length(world - position) > match_tolerance) return;

  const float2 edge = min(uv, 1.0 - uv);
  const float frustum_w = smoothstep(0.0, 0.10, min(edge.x, edge.y));
  if (frustum_w <= 1e-4) return;

  const float target_alpha = 0.50 + 0.50 * frustum_w;
  const float4 stored = g_probe_colour.Load(int3((int2)tid.xy, (int)tid.z));
  if (frustum_w < 0.99 && stored.a >= target_alpha - 1e-4) return;

  float3 colour = g_color.SampleLevel(g_linear_sampler, uv, 0.0).rgb;
  colour *= min(1.0, kWrvReflCacheMaxValue / max(max(colour.r, max(colour.g, colour.b)), 1e-6));
  if (!all(isfinite(colour))) return;

  // A texel seen again blends toward the new colour, as the world-cache entries do; one never seen takes it outright. The
  // stored colour is premultiplied, so the blend happens on the unpremultiplied colour. M3.24d: alpha is a coverage
  // confidence that ramps in over about four frames instead of jumping to 1, so the lookup's division by alpha fades the
  // exact colour in over the coarse mip fill. Border texels cap alpha below 1 so temporal accumulation never converges
  // to a sharp frustum cliff against inner-seen or off-screen texels.
  const float response = clamp(asfloat(wrv_trace_state.z), 0.05, 1.0);
  const float3 unpremul_stored = stored.a > 0.0 ? (stored.rgb / stored.a) : colour;
  float3 blend = colour;
  float alpha = 0.0;
  if (frustum_w < 0.99) {
    alpha = min(stored.a + kWrvProbeColourFadeIn * frustum_w, target_alpha);
    blend = stored.a > 0.0 ? lerp(unpremul_stored, colour, saturate(frustum_w * response)) : colour;
  } else {
    blend = stored.a > 0.0 ? lerp(unpremul_stored, colour, response) : colour;
    alpha = min(stored.a + kWrvProbeColourFadeIn, 1.0);
  }
  g_probe_colour[uint3(tid.xy, tid.z)] = float4(blend * alpha, alpha);
}
