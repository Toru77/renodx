// wrv_probe_floor.cs_5_0.hlsl - WRV M3.24i reflecting-floor height probe (median of ground under the camera).
//
// One group of 32x18 threads samples the centres of a 32x18 grid over the input. A sample counts when it is not sky, its
// normal faces up (n.y > 0.8), its world position is below the camera, its horizontal distance to the camera is under
// kWrvProbeFloorMaxHorizontal (12 m) and its drop below the camera is in [0, 25.6) m. Surface mode counts every such
// sample and also counts those under kWrvProbeFloorNearHorizontal (4 m) separately; water mode keeps the water-bit test
// (Kai mrt0.z, both Sora games mrt0.w). Each counted sample adds one to the 0.1 m drop bin in groupshared memory with
// InterlockedAdd; thread 0 walks the cumulative counts to the bin holding each median ((count + 1) / 2-th) sample and
// writes float4(median_y, near_y, count, near_count) into the mode's slot of the two-element floor buffer (slot 0
// surfaces, slot 1 water), or zeros when nothing counted. The CPU takes the higher valid 12 m median, water versus
// surface, clamps it up to the near-camera surface median when at least 4 are counted, and anchors the probe above it.
//
// Inputs: t0 reflection guide (bound for the shared layout, unused since M3.24i), t1 depth, t2 mrt0, b0 cb_scene
// (viewProjInv_g at c20), b12 WrvPass (state.x mode 0 surfaces / 1 water, state.y floor buffer slot, flags.y depth
// inverted, flags.z profile: 0 Sora 1st, 1 Sora 2nd, 2 Kai, ao_params.xyz camera position). Outputs: u0 RWBuffer<float4>
// floor medians (median_y, near_y, count, near_count).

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

static const float kWrvProbeFloorMaxHorizontal = 12.0;
static const float kWrvProbeFloorNearHorizontal = 4.0;
static const uint kWrvProbeFloorBinCount = 256u;
static const float kWrvProbeFloorBinSize = 0.1;

groupshared uint s_floor_bins[kWrvProbeFloorBinCount];
groupshared uint s_near_bins[kWrvProbeFloorBinCount];
groupshared uint s_refl_count;

[numthreads(32, 18, 1)]
void main(uint3 gtid : SV_GroupThreadID)
{
  const uint flat = gtid.x + gtid.y * 32u;
  const uint mode = wrv_pass_state.x;
  const uint slot = wrv_pass_state.y;
  const float3 camera = wrv_ao_params.xyz;
  const float2 uv = (float2(gtid.x, gtid.y) + 0.5) / float2(32.0, 18.0);

  if (flat < kWrvProbeFloorBinCount) {
    s_floor_bins[flat] = 0u;
    s_near_bins[flat] = 0u;
  }
  if (flat == 0u) {
    s_refl_count = 0u;
  }
  GroupMemoryBarrierWithGroupSync();

  if (mode == 0u) {
    uint guide_w = 0u;
    uint guide_h = 0u;
    g_refl_guide.GetDimensions(guide_w, guide_h);
    if (guide_w != 0u && guide_h != 0u) {
      const uint2 guide_px = min(uint2(uv * float2(guide_w, guide_h)), uint2(guide_w, guide_h) - 1u);
      if (g_refl_guide.Load(int3(guide_px, 0)).z > 0.01) {
        InterlockedAdd(s_refl_count, 1u);
      }
    }
  }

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
      bool counts = true;
      if (mode != 0u) {
        // Kai keeps the water bit in mrt0.z, both Sora games in mrt0.w; the water trace's decode is repeated here.
        const bool kai = wrv_pass_flags.z >= 2u;
        counts = kai ? (((mrt.z >> 8u) & 2u) != 0u) : ((mrt.w & 2u) != 0u);
      }
      if (counts) {
        const float3 normal = DecodeFalcomMrtNormalAsGame(mrt.xy);
        if (normal.y > 0.8) {
          const float2 sample_uv = (float2(depth_px.x, depth_px.y) + 0.5) / float2(depth_w, depth_h);
          const float4 world_h =
              mul(float4(sample_uv.x * 2.0 - 1.0, 1.0 - sample_uv.y * 2.0, depth, 1.0), viewProjInv_g);
          const float3 world = world_h.xyz / max(world_h.w, 1e-6);
          const float horizontal = length(world.xz - camera.xz);
          const float drop = camera.y - world.y;
          if (drop > 0.0 && drop < (float)kWrvProbeFloorBinCount * kWrvProbeFloorBinSize
              && horizontal < kWrvProbeFloorMaxHorizontal) {
            const uint bin = min((uint)(drop / kWrvProbeFloorBinSize), kWrvProbeFloorBinCount - 1u);
            InterlockedAdd(s_floor_bins[bin], 1u);
            if (mode == 0u && horizontal < kWrvProbeFloorNearHorizontal) {
              InterlockedAdd(s_near_bins[bin], 1u);
            }
          }
        }
      }
    }
  }
  GroupMemoryBarrierWithGroupSync();

  if (flat == 0u) {
    uint count = 0u;
    uint near_count = 0u;
    [loop]
    for (uint bin = 0u; bin < kWrvProbeFloorBinCount; ++bin) {
      count += s_floor_bins[bin];
      near_count += s_near_bins[bin];
    }
    if (count == 0u) {
      g_floor[slot] = float4(0.0, 0.0, 0.0, 0.0);
    } else {
      const uint target = (count + 1u) >> 1u;
      uint cumulative = 0u;
      uint median_bin = 0u;
      [loop]
      for (uint bin = 0u; bin < kWrvProbeFloorBinCount; ++bin) {
        cumulative += s_floor_bins[bin];
        if (cumulative >= target) {
          median_bin = bin;
          break;
        }
      }
      const float median_y = camera.y - ((float)median_bin + 0.5) * kWrvProbeFloorBinSize;
      float near_y = 0.0;
      if (near_count != 0u) {
        const uint near_target = (near_count + 1u) >> 1u;
        uint near_cumulative = 0u;
        uint near_median_bin = 0u;
        [loop]
        for (uint bin = 0u; bin < kWrvProbeFloorBinCount; ++bin) {
          near_cumulative += s_near_bins[bin];
          if (near_cumulative >= near_target) {
            near_median_bin = bin;
            break;
          }
        }
        near_y = camera.y - ((float)near_median_bin + 0.5) * kWrvProbeFloorBinSize;
      }
      g_floor[slot] = float4(median_y, near_y, (float)count, (float)near_count);
    }
    if (mode == 0u) {
      g_floor[2] = float4((float)s_refl_count, 0.0, 0.0, 0.0);
    }
  }
}
