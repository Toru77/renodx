// wrv_refl_cache_capture.cs_5_0.hlsl - WRV M3.13 reflection world cache capture.
//
// One thread per texel of a six-face colour cube and its matching position cube. The texel's direction is projected through
// the scene view-projection: when it lands on screen on lit geometry (not sky, not a character) the texel remembers the
// lit HDR scene colour there and that pixel's world position. The previous capture is blended in when the direction still
// resolves to the same place, so a moving camera keeps a coherent panorama; a direction that leaves the screen keeps its
// memory because positions are absolute, and one that stays on screen but turns invalid (sky or character) decays.
//
// Inputs: t0 the tonemap's HDR colour, t1 the captured lighting depth, t2 mrt0, t3 previous colour (Texture2DArray),
// t4 previous position (Texture2DArray), b0 cb_scene (viewInv_g c4, viewProj_g c16, viewProjInv_g c20), b12 WrvPass
// (flags.y = depth inverted, flags.z = profile: 0 Sora 1st, 1 Sora 2nd, 2 Kai; trace_state.z = response float bits,
// trace_state.w bit 0 = mrt0 available, bit 1 = history valid).
// Outputs: u0 colour (rgb radiance, a = 1 valid), u1 position (xyz world, w validity/age). Every path keeps the colour rgb
// at 0 wherever its alpha is 0, because a lookup divides a sampled mip's rgb by its alpha's mean.

#include "wrv_common.hlsli"
#include "wrv_reflection_common.hlsli"

// Safety cap so two mirror-like surfaces cannot build up through the cache's memory.
static const float kWrvReflCacheMaxValue = 64.0;

Texture2D<float4> g_color : register(t0);
Texture2D<float> g_depth : register(t1);
Texture2D<uint4> g_mrt0 : register(t2);
Texture2DArray<float4> g_prev_color : register(t3);
Texture2DArray<float4> g_prev_position : register(t4);
RWTexture2DArray<float4> g_out_color : register(u0);
RWTexture2DArray<float4> g_out_position : register(u1);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProj_g : packoffset(c16);
  float4x4 viewProjInv_g : packoffset(c20);
};

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  uint size_x = 0u;
  uint size_y = 0u;
  uint slices = 0u;
  g_out_color.GetDimensions(size_x, size_y, slices);
  const uint face = tid.z;
  if (size_x == 0u || size_y == 0u || tid.x >= size_x || tid.y >= size_y || face >= 6u) return;

  const uint3 coord = uint3(tid.x, tid.y, face);
  const float4 prev_color = g_prev_color.Load(int4((int3)coord, 0));
  const float4 prev_position = g_prev_position.Load(int4((int3)coord, 0));

  const float2 cube_uv = (float2(tid.xy) + 0.5) / float2(size_x, size_y);
  const float3 direction = WrvCubeTexelDirection(face, cube_uv);
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float4 clip = mul(float4(camera + direction, 1.0), viewProj_g);
  const bool in_front = clip.w > 0.0;
  const float2 ndc = in_front ? clip.xy / clip.w : float2(0.0, 0.0);
  const float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
  const bool on_screen = in_front && all(uv >= 0.0) && all(uv <= 1.0);

  bool sampled = false;
  float3 world = 0.0;
  float3 colour = 0.0;
  if (on_screen) {
    uint depth_w = 0u;
    uint depth_h = 0u;
    uint color_w = 0u;
    uint color_h = 0u;
    uint mrt_w = 0u;
    uint mrt_h = 0u;
    g_depth.GetDimensions(depth_w, depth_h);
    g_color.GetDimensions(color_w, color_h);
    g_mrt0.GetDimensions(mrt_w, mrt_h);
    const uint2 depth_px =
        min((uint2)(uv * float2(depth_w, depth_h)), max(uint2(depth_w, depth_h), uint2(1u, 1u)) - 1u);
    const float depth = g_depth.Load(int3(depth_px, 0)).x;
    const bool sky = (wrv_pass_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
    // The same two tests wrv_inject_gbuf uses: Kai marks dynamic characters in mrt0.z bit 8, Sora keeps the rigid flag in
    // mrt0.w (bit 3 set, bit 0 clear) and the skin/cloth material bits at bits 0 and 6. Without mrt0 the test is skipped.
    bool character = false;
    if ((wrv_trace_state.w & 1u) != 0u && mrt_w != 0u && mrt_h != 0u) {
      const uint2 mrt_px = min((uint2)(uv * float2(mrt_w, mrt_h)), uint2(mrt_w, mrt_h) - 1u);
      const uint4 mrt0 = g_mrt0.Load(int3(mrt_px, 0));
      character = wrv_pass_flags.z >= 2u ? (mrt0.z & 0x100u) != 0u
                                        : ((mrt0.w & 8u) == 0u || (mrt0.w & 1u) != 0u || (mrt0.w & 64u) != 0u);
    }
    if (!sky && !character && depth_w != 0u && color_w != 0u && color_h != 0u) {
      const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
      world = world_h.xyz / max(world_h.w, 1e-6);
      const uint2 color_px = min((uint2)(uv * float2(color_w, color_h)), uint2(color_w, color_h) - 1u);
      colour = g_color.Load(int3(color_px, 0)).rgb;
      colour *= min(1.0, kWrvReflCacheMaxValue / max(max(colour.r, max(colour.g, colour.b)), 1e-6));
      sampled = all(isfinite(world)) && all(isfinite(colour));
    }
  }

  const float response = clamp(asfloat(wrv_trace_state.z), 0.05, 1.0);
  const bool history_ok = (wrv_trace_state.w & 2u) != 0u;
  float4 out_color;
  float4 out_position;
  if (sampled) {
    const bool reuse = history_ok && prev_position.w > 0.0
        && length(prev_position.xyz - world) < max(0.05, 0.02 * length(world - camera));
    if (reuse) {
      out_color = float4(lerp(prev_color.rgb, colour, response), 1.0);
      out_position = float4(lerp(prev_position.xyz, world, response), 1.0);
    } else {
      out_color = float4(colour, 1.0);
      out_position = float4(world, 1.0);
    }
  } else if (history_ok) {
    out_color = prev_color;
    out_position = prev_position;
    // On screen but sky or a character: the direction was seen and is now invalid, so its age halves. Off screen keeps its
    // memory because positions are absolute.
    if (on_screen) out_position.w = prev_position.w * 0.5;
  } else {
    out_color = float4(0.0, 0.0, 0.0, 0.0);
    out_position = float4(0.0, 0.0, 0.0, 0.0);
  }
  g_out_color[coord] = out_color;
  g_out_position[coord] = out_position;
}
