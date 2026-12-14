// wrv_probe_floor.cs_5_0.hlsl - WRV M3.24h reflecting-floor height probe.
//
// One group of 32x18 threads samples the centres of a 32x18 grid over the input. A sample counts when it is a reflecting
// texel (surfaces: guide-covered and not sky, the same test wrv_refl_fill_seed runs; water: the water mask and not sky),
// its normal faces up (n.y > 0.8), its world position is below the camera and its horizontal distance to the camera is
// under 25 m. Each counted sample contributes (w * y, w, 1, 0) with w = 1 / (1 + horizontal distance); the group reduces
// those in groupshared memory and thread 0 writes the sums into the mode's slot of the two-element floor buffer (slot 0
// surfaces, slot 1 water). The CPU reads the highest valid mean, water versus surface, as the reflecting floor the probe
// anchors above.
//
// Inputs: t0 reflection guide (surface mode only), t1 depth, t2 mrt0, b0 cb_scene (viewProjInv_g at c20), b12 WrvPass
// (state.x mode 0 surfaces / 1 water, state.y floor buffer slot, flags.y depth inverted, flags.z profile: 0 Sora 1st,
// 1 Sora 2nd, 2 Kai, ao_params.xyz camera position). Outputs: u0 RWBuffer<float4> floor sums (sum w*y, sum w, count, 0).

#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"

Texture2D<float4> g_refl_guide : register(t0);
Texture2D<float> g_depth : register(t1);
Texture2D<uint4> g_mrt_normal : register(t2);

RWBuffer<float4> g_floor : register(u0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewProjInv_g : packoffset(c20);
};

static const float kWrvProbeFloorMaxHorizontal = 25.0;

groupshared float4 s_floor_sums[32 * 18];

[numthreads(32, 18, 1)]
void main(uint3 gtid : SV_GroupThreadID)
{
  const uint flat = gtid.x + gtid.y * 32u;
  const uint mode = wrv_pass_state.x;
  const uint slot = wrv_pass_state.y;
  const float3 camera = wrv_ao_params.xyz;
  const float2 uv = (float2(gtid.x, gtid.y) + 0.5) / float2(32.0, 18.0);

  float4 contribution = float4(0.0, 0.0, 0.0, 0.0);
  uint depth_w = 0u;
  uint depth_h = 0u;
  g_depth.GetDimensions(depth_w, depth_h);
  if (depth_w != 0u && depth_h != 0u) {
    const uint2 depth_px = min(uint2(uv * float2(depth_w, depth_h)), uint2(depth_w, depth_h) - 1u);
    const float depth = g_depth.Load(int3(depth_px, 0)).x;
    const bool is_sky = (wrv_pass_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
    uint mrt_w = 0u;
    uint mrt_h = 0u;
    g_mrt_normal.GetDimensions(mrt_w, mrt_h);
    if (!is_sky && mrt_w != 0u && mrt_h != 0u) {
      const uint2 mrt_px = min(uint2(uv * float2(mrt_w, mrt_h)), uint2(mrt_w, mrt_h) - 1u);
      const uint4 mrt = g_mrt_normal.Load(int3(mrt_px, 0));
      bool reflecting = false;
      if (mode == 0u) {
        uint guide_w = 0u;
        uint guide_h = 0u;
        g_refl_guide.GetDimensions(guide_w, guide_h);
        if (guide_w != 0u && guide_h != 0u) {
          const uint2 guide_px = min(uint2(uv * float2(guide_w, guide_h)), uint2(guide_w, guide_h) - 1u);
          reflecting = g_refl_guide.Load(int3(guide_px, 0)).z > 0.0;
        }
      } else {
        // Kai keeps the water bit in mrt0.z, both Sora games in mrt0.w; the water trace's decode is repeated here.
        const bool kai = wrv_pass_flags.z >= 2u;
        reflecting = kai ? (((mrt.z >> 8u) & 2u) != 0u) : ((mrt.w & 2u) != 0u);
      }
      if (reflecting) {
        const float3 normal = DecodeFalcomMrtNormalAsGame(mrt.xy);
        if (normal.y > 0.8) {
          const float2 sample_uv = (float2(depth_px.x, depth_px.y) + 0.5) / float2(depth_w, depth_h);
          const float4 world_h =
              mul(float4(sample_uv.x * 2.0 - 1.0, 1.0 - sample_uv.y * 2.0, depth, 1.0), viewProjInv_g);
          const float3 world = world_h.xyz / max(world_h.w, 1e-6);
          const float horizontal = length(world.xz - camera.xz);
          if (world.y < camera.y && horizontal < kWrvProbeFloorMaxHorizontal) {
            const float weight = 1.0 / (1.0 + horizontal);
            contribution = float4(weight * world.y, weight, 1.0, 0.0);
          }
        }
      }
    }
  }

  s_floor_sums[flat] = contribution;
  GroupMemoryBarrierWithGroupSync();
  uint active = 32u * 18u;
  [loop]
  while (active > 1u) {
    const uint half = active >> 1u;
    const uint next = active - half;
    if (flat < half) s_floor_sums[flat] += s_floor_sums[flat + next];
    GroupMemoryBarrierWithGroupSync();
    active = next;
  }
  if (flat == 0u) g_floor[slot] = s_floor_sums[0];
}
