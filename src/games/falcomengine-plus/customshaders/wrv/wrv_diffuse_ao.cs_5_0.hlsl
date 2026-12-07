// wrv_diffuse_ao.cs_5_0.hlsl - WRV M2 shared half-res hemisphere cone pass.
//
// One thread per half-res pixel traces a small set of cosine-hemisphere cones through the existing anisotropic
// six-face clipmap and produces, in one dispatch, the raw diffuse GI (u0 r16g16b16a16_float, rgb radiance, a = 1) and
// the raw macro AO + sky visibility (u1, r = AO, g = sky visibility, a = 1). Sky, invalid normals and points outside
// every cascade write a -1 alpha so the SVGF chain rejects the texel; the AO upsample then outputs its neutral (1, 1).
//
// Nothing here is game-specific: depth polarity comes from flags.x and the G-buffer normal decode is the shared Falcom
// decode used by wrv_radiance, so Kai, Sora 1st and Sora 2nd all run the same arithmetic.
//
// Inputs: t0 depth, t1 mrtTexture0 (normal), t10..t15 previous-frame face radiance, b0 cb_scene, b10 WrvCone,
// b11 WrvClipmap, b12 WrvPass (unused here).

#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"

Texture2D<float4> g_depth : register(t0);
Texture2D<uint4> g_mrt_normal : register(t1);
RWTexture2D<float4> g_wrv_gi_raw : register(u0);
RWTexture2D<float4> g_wrv_ao_raw : register(u1);

cbuffer cb_scene : register(b0)
{
  float4x4 viewProjInv_g : packoffset(c20);
};

cbuffer WrvCone : register(b10)
{
  uint4 wrv_cone_dims;    // x trace_w, y trace_h, z cone_count, w max_steps
  float4 wrv_cone_params; // x ao_radius_m, y cone_tan_half, z normal_bias_voxels, w game_profile
  uint4 wrv_cone_flags;   // x depth_inverted, y write_gi, z write_ao, w frame_index
};

static const float kWrvConeStopAlpha = 0.96;
static const float kWrvConeMinAlpha = 1e-4;

// Interleaved gradient noise, the same sequence the world passes use. The frame term decorrelates the per-cone step
// jitter and the tangent-basis rotation without any history texture.
float WrvConeIgn(uint2 pixel, uint frame)
{
  const float2 offset = float2(5.588238, 5.588238) * (float)(frame & 63u);
  const float2 p = float2(pixel) + offset;
  return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// Ring elevation of the cone set: 60 degrees for Low's 3 ring cones, 57 for Mid's 4, 55 for High's 5.
float WrvConeRingElevation(uint cone_count)
{
  if (cone_count <= 4u) return 1.04719755;
  if (cone_count == 5u) return 0.99483767;
  return 0.95993109;
}

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  const uint trace_w = wrv_cone_dims.x;
  const uint trace_h = wrv_cone_dims.y;
  if (trace_w == 0u || trace_h == 0u || tp.x >= trace_w || tp.y >= trace_h) return;

  uint depth_w;
  uint depth_h;
  g_depth.GetDimensions(depth_w, depth_h);
  if (depth_w == 0u || depth_h == 0u) return;

  // SVGF convention: trace pixel tq is represented by full pixel tq * 2 + 1 (see RtTraceRepresentativePixel).
  const int2 pf = min(int2(tp) * 2 + 1, int2(depth_w, depth_h) - 1);
  const float2 uv = (float2(pf) + 0.5) / float2(depth_w, depth_h);
  const float depth = g_depth.Load(int3(pf, 0)).x;
  const bool sky = (wrv_cone_flags.x != 0u) ? (depth <= 0.0) : (depth >= 1.0);
  const float3 n = DecodeFalcomMrtNormalAsGame(g_mrt_normal.Load(int3(pf, 0)).xy);
  const bool surface = !sky && dot(n, n) >= 0.5 && all(isfinite(n));
  if (!surface) {
    g_wrv_gi_raw[tp] = float4(0.0, 0.0, 0.0, -1.0);
    g_wrv_ao_raw[tp] = float4(1.0, 1.0, 0.0, -1.0);
    return;
  }

  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  if (abs(world_h.w) < 1e-6) {
    g_wrv_gi_raw[tp] = float4(0.0, 0.0, 0.0, -1.0);
    g_wrv_ao_raw[tp] = float4(1.0, 1.0, 0.0, -1.0);
    return;
  }
  const float3 p = world_h.xyz / world_h.w;
  const float3 normal = normalize(n);

  const uint cone_count = clamp(wrv_cone_dims.z, 1u, 32u);
  const uint max_steps = clamp(wrv_cone_dims.w, 1u, 64u);
  const float ao_radius = max(wrv_cone_params.x, 0.0);
  const float cone_tan_half = max(wrv_cone_params.y, 1e-3);
  const float voxel_c0 = max(wrv_cascade_voxel_size[0].x, 1e-4);
  const float3 to_surface = normalize(p - wrv_camera_pos.xyz);

  // Tangent basis rotated per pixel; the ring azimuths stay evenly spaced inside it.
  const float phi = 6.28318531 * WrvConeIgn(tp, wrv_cone_flags.w);
  const float3 up = abs(normal.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
  const float3 tangent = normalize(cross(up, normal));
  const float3 bitangent = cross(normal, tangent);
  const float3 axis_t = tangent * cos(phi) + bitangent * sin(phi);
  const float3 axis_b = cross(normal, axis_t);

  const float ring_elevation = WrvConeRingElevation(cone_count);
  const float ring_sin = sin(ring_elevation);
  const float ring_cos = cos(ring_elevation);

  float3 gi = 0.0;
  float ao = 0.0;
  float sky_vis = 0.0;
  const float cone_weight = 1.0 / (float)cone_count;

  [loop]
  for (uint cone = 0u; cone < cone_count; ++cone) {
    float3 direction;
    if (cone == 0u) {
      direction = normal;
    } else {
      const float azimuth = 6.28318531 * (float)(cone - 1u) / (float)max(cone_count - 1u, 1u);
      const float3 ring = axis_t * cos(azimuth) + axis_b * sin(azimuth);
      direction = normalize(normal * ring_cos + ring * ring_sin);
    }

    // to_surface points away from the camera; the bias must go back toward it, or it pushes the origin into the surface.
    const float3 origin = p + normal * (wrv_cone_params.z * voxel_c0) - to_surface * (0.25 * voxel_c0);
    float acc_alpha = 0.0;
    float3 acc_radiance = 0.0;
    float ao_occlusion = 0.0;
    // Per-cone golden-ratio offset on top of the per-pixel IGN so neighbouring pixels do not step in lockstep.
    const float jitter = frac(WrvConeIgn(tp, wrv_cone_flags.w) + (float)cone * 0.61803398875);
    float t = voxel_c0 * (0.75 + 0.5 * jitter);
    [loop]
    for (uint step = 0u; step < max_steps; ++step) {
      const float diameter = max(2.0 * t * cone_tan_half, 1e-3);
      const float3 sample_world = origin + direction * t;
      bool in_bounds = false;
      const float4 sample = WrvSampleAnisoFaces(sample_world, direction, diameter, 1.0, in_bounds);
      if (!in_bounds) break;
      int3 window = int3(0, 0, 0);
      float border = 0.0;
      bool inside = false;
      const uint cascade = WrvSelectConeCascade(sample_world, diameter, window, border, inside);
      const float voxel_c = max(wrv_cascade_voxel_size[cascade].x, voxel_c0);
      const float step_length = max(voxel_c, diameter * 0.75);
      // A thin shell read at a coarse cone footprint has to darken by the ratio of the step to the footprint, or a
      // distant wall sums to black and a near one to white.
      const float alpha_step =
          1.0 - pow(max(1.0 - saturate(sample.a), kWrvConeMinAlpha), step_length / max(diameter, voxel_c));
      acc_radiance += (1.0 - acc_alpha) * sample.rgb * alpha_step;
      acc_alpha += (1.0 - acc_alpha) * alpha_step;
      if (t <= ao_radius) {
        ao_occlusion = min(1.0, ao_occlusion
                                    + (1.0 - ao_occlusion) * alpha_step
                                          * (1.0 - smoothstep(ao_radius * 0.5, ao_radius, t)));
      }
      if (acc_alpha >= kWrvConeStopAlpha) break;
      t += step_length;
    }

    gi += cone_weight * acc_radiance;
    ao += cone_weight * (1.0 - ao_occlusion);
    sky_vis += cone_weight * (1.0 - acc_alpha) * smoothstep(-0.05, 0.25, direction.y);
  }

  if (wrv_cone_flags.y != 0u) g_wrv_gi_raw[tp] = float4(WrvClampFp16(gi), 1.0);
  if (wrv_cone_flags.z != 0u) g_wrv_ao_raw[tp] = float4(saturate(ao), saturate(sky_vis), 0.0, 1.0);
}
