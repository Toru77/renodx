// wrv_probe_calibrate_accum.cs_5_0.hlsl - WRV reflection probe direct-lit auto-calibration accumulator.
//
// Runs once right after a front probe swap, before wrv_probe_colour overwrites mip 0. For each frustum-visible probe
// texel holding raw direct-lit capture colour (0 < a <= 0.60, uv in [0.05, 0.95]^2, matching depth, non-character),
// accumulates fixed-point RGB sums of g_color and direct_lit = stored.rgb / stored.a plus a sample count into a
// 64-byte RWByteAddressBuffer (u0) split into two orientation buckets:
//   Bucket 0 (offsets 0..28):  walls & floor (normal.y >= -0.4)
//   Bucket 1 (offsets 32..60): ceilings      (normal.y <  -0.4)
// Each bucket layout (32 bytes):
//   +0/+4/+8:   uint sum_screen.{r,g,b} (fixed-point * 256)
//   +12:        uint count
//   +16/+20/+24: uint sum_direct.{r,g,b} (fixed-point * 256)
//   +28:        uint reserved
// No CPU readback is used; wrv_probe_calibrate_apply consumes the sums on the GPU.

#include "wrv_common.hlsli"
#include "wrv_world_cache.hlsli"
#include "wrv_reflection_probe.hlsli"

Texture2D<float4> g_color : register(t0);
Texture2D<float> g_depth : register(t1);
Texture2D<uint4> g_mrt0 : register(t2);
Texture2DArray<uint> g_probe_depth : register(t3);
Texture2DArray<float4> g_probe_colour : register(t4);

RWByteAddressBuffer g_calib_accum : register(u0);

SamplerState g_linear_sampler : register(s0);

static const float kWrvCalibScale = 256.0;
static const float kWrvCalibMaxSample = 1.5;
static const float kWrvCalibCeilingNormalY = -0.4;

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProj_g : packoffset(c16);
  float4x4 viewProjInv_g : packoffset(c20);
};

groupshared uint gs_b0_screen_r[64];
groupshared uint gs_b0_screen_g[64];
groupshared uint gs_b0_screen_b[64];
groupshared uint gs_b0_direct_r[64];
groupshared uint gs_b0_direct_g[64];
groupshared uint gs_b0_direct_b[64];
groupshared uint gs_b0_count[64];

groupshared uint gs_b1_screen_r[64];
groupshared uint gs_b1_screen_g[64];
groupshared uint gs_b1_screen_b[64];
groupshared uint gs_b1_direct_r[64];
groupshared uint gs_b1_direct_g[64];
groupshared uint gs_b1_direct_b[64];
groupshared uint gs_b1_count[64];

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID, uint group_index : SV_GroupIndex)
{
  uint3 screen_q = uint3(0u, 0u, 0u);
  uint3 direct_q = uint3(0u, 0u, 0u);
  uint valid = 0u;
  uint is_ceiling = 0u;

  const uint resolution = (uint)round(wrv_probe_params.y);
  if (resolution != 0u && tid.x < resolution && tid.y < resolution && tid.z < kWrvProbeFaceCount) {
    const uint word = g_probe_depth.Load(int4((int2)tid.xy, (int)tid.z, 0));
    if (word != kWrvProbeEmpty) {
      const float4 stored = g_probe_colour.Load(int4((int2)tid.xy, (int)tid.z, 0));
      // Only sample textured direct-lit texels (capture writes 0.50); skip untextured shadow-only 0.25 and screen-lit > 0.65.
      if (stored.a >= 0.45 && stored.a <= 0.60) {
        const float range = wrv_probe_params.x;
        const float distance = WrvProbeDistance(word, range);
        const float3 direction = WrvProbeDirectionFromTexel(tid.z, tid.xy, resolution);
        const float3 position = wrv_probe_front_centre.xyz + direction * distance;
        const float3 normal = WrvProbeDecodeNormal(word);
        const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
        if (dot(normal, camera - position) > 0.0) {
          uint depth_w = 0u;
          uint depth_h = 0u;
          g_depth.GetDimensions(depth_w, depth_h);
          const float4 clip = mul(float4(position, 1.0), viewProj_g);
          if (depth_w != 0u && depth_h != 0u && clip.w > 0.0) {
            const float2 uv = float2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
            if (uv.x >= 0.05 && uv.x <= 0.95 && uv.y >= 0.05 && uv.y <= 0.95) {
              const uint2 pixel = min((uint2)(uv * float2(depth_w, depth_h)), uint2(depth_w, depth_h) - 1u);
              const float depth = g_depth.Load(int3(pixel, 0)).x;
              const bool not_sky = (wrv_pass_flags.y != 0u) ? (depth > 0.0f) : (depth < 1.0f);
              bool is_character = false;
              if (not_sky && (wrv_trace_state.w & 1u) != 0u) {
                uint mrt_w = 0u;
                uint mrt_h = 0u;
                g_mrt0.GetDimensions(mrt_w, mrt_h);
                if (mrt_w != 0u && mrt_h != 0u) {
                  const uint2 mrt_px = min((uint2)(uv * float2(mrt_w, mrt_h)), uint2(mrt_w, mrt_h) - 1u);
                  is_character = WrvWCacheIsCharacter(g_mrt0.Load(int3(mrt_px, 0)), wrv_pass_flags.z);
                }
              }
              if (not_sky && !is_character) {
                const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
                const float3 world = world_h.xyz / max(world_h.w, 1e-6);
                const float view_distance = length(camera - position);
                const float match_tolerance = max(WrvProbeThickness(distance, abs(dot(normal, direction))),
                                                  max(distance, view_distance) * 0.03);
                if (length(world - position) <= match_tolerance) {
                  const float3 screen = clamp(g_color.SampleLevel(g_linear_sampler, uv, 0.0).rgb, 0.0,
                                              kWrvCalibMaxSample);
                  const float3 direct_lit = clamp(stored.rgb / stored.a, 0.0, kWrvCalibMaxSample);
                  if (all(isfinite(screen)) && all(isfinite(direct_lit))) {
                    screen_q = (uint3)round(screen * kWrvCalibScale);
                    direct_q = (uint3)round(direct_lit * kWrvCalibScale);
                    is_ceiling = (normal.y < kWrvCalibCeilingNormalY) ? 1u : 0u;
                    valid = 1u;
                  }
                }
              }
            }
          }
        }
      }
    }
  }

  const uint b0 = (valid != 0u && is_ceiling == 0u) ? 1u : 0u;
  const uint b1 = (valid != 0u && is_ceiling != 0u) ? 1u : 0u;
  gs_b0_screen_r[group_index] = b0 != 0u ? screen_q.r : 0u;
  gs_b0_screen_g[group_index] = b0 != 0u ? screen_q.g : 0u;
  gs_b0_screen_b[group_index] = b0 != 0u ? screen_q.b : 0u;
  gs_b0_direct_r[group_index] = b0 != 0u ? direct_q.r : 0u;
  gs_b0_direct_g[group_index] = b0 != 0u ? direct_q.g : 0u;
  gs_b0_direct_b[group_index] = b0 != 0u ? direct_q.b : 0u;
  gs_b0_count[group_index] = b0;

  gs_b1_screen_r[group_index] = b1 != 0u ? screen_q.r : 0u;
  gs_b1_screen_g[group_index] = b1 != 0u ? screen_q.g : 0u;
  gs_b1_screen_b[group_index] = b1 != 0u ? screen_q.b : 0u;
  gs_b1_direct_r[group_index] = b1 != 0u ? direct_q.r : 0u;
  gs_b1_direct_g[group_index] = b1 != 0u ? direct_q.g : 0u;
  gs_b1_direct_b[group_index] = b1 != 0u ? direct_q.b : 0u;
  gs_b1_count[group_index] = b1;
  GroupMemoryBarrierWithGroupSync();

  [unroll]
  for (uint stride = 32u; stride > 0u; stride >>= 1u) {
    if (group_index < stride) {
      gs_b0_screen_r[group_index] += gs_b0_screen_r[group_index + stride];
      gs_b0_screen_g[group_index] += gs_b0_screen_g[group_index + stride];
      gs_b0_screen_b[group_index] += gs_b0_screen_b[group_index + stride];
      gs_b0_direct_r[group_index] += gs_b0_direct_r[group_index + stride];
      gs_b0_direct_g[group_index] += gs_b0_direct_g[group_index + stride];
      gs_b0_direct_b[group_index] += gs_b0_direct_b[group_index + stride];
      gs_b0_count[group_index] += gs_b0_count[group_index + stride];

      gs_b1_screen_r[group_index] += gs_b1_screen_r[group_index + stride];
      gs_b1_screen_g[group_index] += gs_b1_screen_g[group_index + stride];
      gs_b1_screen_b[group_index] += gs_b1_screen_b[group_index + stride];
      gs_b1_direct_r[group_index] += gs_b1_direct_r[group_index + stride];
      gs_b1_direct_g[group_index] += gs_b1_direct_g[group_index + stride];
      gs_b1_direct_b[group_index] += gs_b1_direct_b[group_index + stride];
      gs_b1_count[group_index] += gs_b1_count[group_index + stride];
    }
    GroupMemoryBarrierWithGroupSync();
  }

  if (group_index == 0u) {
    if (gs_b0_count[0] > 0u) {
      g_calib_accum.InterlockedAdd(0u, gs_b0_screen_r[0]);
      g_calib_accum.InterlockedAdd(4u, gs_b0_screen_g[0]);
      g_calib_accum.InterlockedAdd(8u, gs_b0_screen_b[0]);
      g_calib_accum.InterlockedAdd(12u, gs_b0_count[0]);
      g_calib_accum.InterlockedAdd(16u, gs_b0_direct_r[0]);
      g_calib_accum.InterlockedAdd(20u, gs_b0_direct_g[0]);
      g_calib_accum.InterlockedAdd(24u, gs_b0_direct_b[0]);
    }
    if (gs_b1_count[0] > 0u) {
      g_calib_accum.InterlockedAdd(32u, gs_b1_screen_r[0]);
      g_calib_accum.InterlockedAdd(36u, gs_b1_screen_g[0]);
      g_calib_accum.InterlockedAdd(40u, gs_b1_screen_b[0]);
      g_calib_accum.InterlockedAdd(44u, gs_b1_count[0]);
      g_calib_accum.InterlockedAdd(48u, gs_b1_direct_r[0]);
      g_calib_accum.InterlockedAdd(52u, gs_b1_direct_g[0]);
      g_calib_accum.InterlockedAdd(56u, gs_b1_direct_b[0]);
    }
  }
}
