// wrv_wcache_write.cs_5_0.hlsl - WRV M3.21 world-space hash colour cache write.
//
// One thread per pixel of the captured lighting depth. The pixel's world position is reconstructed from the depth and
// its lit HDR colour is read from the same pre-tonemap scene the sky and screen-space captures read; sky pixels and
// characters are dropped, exactly as the M3.13 cube capture dropped those directions. The sample is inserted at the
// pixel's fine cell level and at level + 3 with linear probing over at most eight slots, and the colour of an entry the
// pass wrote within the last eight frames is blended by the World Cache Response so a surface seen again does not pop.
//
// Inputs: t0 the tonemap's HDR colour, t1 the captured lighting depth, t2 mrt0, b0 cb_scene (viewInv_g c4, viewProjInv_g
// c20), b11 WrvClipmap (frame_index c17.x), b12 WrvPass (flags.y = depth inverted, flags.z = profile: 0 Sora 1st, 1 Sora
// 2nd, 2 Kai; trace_state.z = response float bits, trace_state.w bit 0 = mrt0 available).
// Outputs: u0 the cache entries (x = key fingerprint, y = r | g << 16 as f16, z = b as f16, w = last-write frame).

#include "wrv_common.hlsli"
#include "wrv_world_cache.hlsli"

Texture2D<float4> g_color : register(t0);
Texture2D<float> g_depth : register(t1);
Texture2D<uint4> g_mrt0 : register(t2);

RWStructuredBuffer<uint4> g_entries : register(u0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

static const uint kWrvWCacheProbes = 8u;
// A cell seen again this soon keeps the response blend instead of being replaced outright.
static const uint kWrvWCacheBlendFrames = 8u;

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  uint depth_w = 0u;
  uint depth_h = 0u;
  g_depth.GetDimensions(depth_w, depth_h);
  if (depth_w == 0u || depth_h == 0u || tid.x >= depth_w || tid.y >= depth_h) return;

  uint entry_count = 0u;
  uint entry_stride = 0u;
  g_entries.GetDimensions(entry_count, entry_stride);
  if (entry_count < 2u) return;

  const uint2 pixel = tid.xy;
  const float2 uv = (float2(pixel) + 0.5) / float2(depth_w, depth_h);
  const float depth = g_depth.Load(int3(pixel, 0)).x;
  if ((wrv_pass_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f)) return;

  // Without mrt0 the character test is skipped, as the cube capture skipped it.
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

  uint color_w = 0u;
  uint color_h = 0u;
  g_color.GetDimensions(color_w, color_h);
  if (color_w == 0u || color_h == 0u) return;
  const uint2 color_px = min((uint2)(uv * float2(color_w, color_h)), uint2(color_w, color_h) - 1u);
  float3 colour = g_color.Load(int3(color_px, 0)).rgb;
  colour *= min(1.0, kWrvReflCacheMaxValue / max(max(colour.r, max(colour.g, colour.b)), 1e-6));
  if (!all(isfinite(world)) || !all(isfinite(colour))) return;

  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const uint frame = wrv_frame_index;
  const float response = clamp(asfloat(wrv_trace_state.z), 0.05, 1.0);
  const uint fine_level = WrvWCacheLevel(world, camera);
  const uint mask = entry_count - 1u;

  [unroll]
  for (uint insertion = 0u; insertion < 2u; ++insertion) {
    // The coarse level is the one a rough reflection's footprint reads; the lookup derives it from the hit's fine level
    // the same way, so the two can never pick different levels for one surface.
    const uint level = insertion == 0u ? fine_level : (fine_level + 3u);
    const uint2 hash = WrvWCacheHash((int3)floor(world / WrvWCacheCellSize(level)), level);
    uint slot = hash.x & mask;
    bool mine = false;
    [loop]
    for (uint probe = 0u; probe < kWrvWCacheProbes; ++probe) {
      uint original = 0u;
      InterlockedCompareExchange(g_entries[slot].x, 0u, hash.y, original);
      if (original == 0u || original == hash.y) {
        mine = true;
        break;
      }
      // The slot belongs to another cell: take it over only once that cell has gone unwritten for the stale window.
      if (g_entries[slot].w + kWrvWCacheStaleFrames < frame) {
        uint taken = 0u;
        InterlockedCompareExchange(g_entries[slot].x, original, hash.y, taken);
        if (taken == original) {
          mine = true;
          break;
        }
      }
      slot = (slot + 1u) & mask;
    }
    if (!mine) continue;

    const uint4 entry = g_entries[slot];
    float3 stored = colour;
    // A slot the CAS above just claimed holds a zeroed colour, so only an entry with a write behind it is blended.
    if (entry.x == hash.y && entry.w != 0u && frame >= entry.w && frame - entry.w <= kWrvWCacheBlendFrames) {
      stored = lerp(WrvWCacheUnpackColor(entry), colour, response);
    }
    const uint2 packed = WrvWCachePackColor(stored);
    g_entries[slot] = uint4(hash.y, packed.x, packed.y, frame);
  }
}
