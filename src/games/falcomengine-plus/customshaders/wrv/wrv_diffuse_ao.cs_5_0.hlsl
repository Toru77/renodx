// wrv_diffuse_ao.cs_5_0.hlsl - WRV M2.1 hemisphere cone pass with independent GI and AO sets.
//
// One thread per trace pixel traces a small set of cosine-hemisphere cones through the existing anisotropic six-face
// clipmap and produces the raw diffuse GI (u0 r16g16b16a16_float, rgb radiance, a = 1) and/or the raw macro AO + sky
// visibility (u1 r16g16_float, r = AO, g = sky visibility). Sky, invalid normals and points outside every cascade write
// a -1 alpha / neutral pair so the chains reject the texel.
//
// The pass runs in up to three shapes selected by the backend: GI only, AO only, or one combined dispatch when both
// consumers trace at the same resolution. In a combined dispatch the GI and AO cone sets stay independent (their own
// cone counts, steps, apertures and ring elevations). A mixed-resolution frame runs two targeted dispatches instead, so
// neither consumer pays for the other's trace size.
//
// Nothing here is game-specific: depth polarity comes from flags.x and the G-buffer normal decode is the shared Falcom
// decode used by wrv_radiance, so Kai, Sora 1st and Sora 2nd all run the same arithmetic.
//
// Inputs: t0 depth, t1 mrtTexture0 (normal + foliage marker), t10..t15 previous-frame face radiance, b0 cb_scene,
// b10 WrvCone, b11 WrvClipmap, b12 WrvPass (trace state, GI/AO tuning), s0 linear-wrap-XY/clamp-Z face sampler.

#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"

Texture2D<float4> g_depth : register(t0);
Texture2D<uint4> g_mrt_normal : register(t1);
RWTexture2D<float4> g_wrv_gi_raw : register(u0);
RWTexture2D<float2> g_wrv_ao_raw : register(u1);

SamplerState g_wrv_face_sampler : register(s0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewProjInv_g : packoffset(c20);
};

cbuffer WrvCone : register(b10)
{
  uint4 wrv_cone_dims;   // x trace_w, y trace_h, z GI cone count, w GI max steps
  float4 wrv_cone_lists; // x AO cone count, y AO max steps, z normal bias (voxels), w game profile index
  uint4 wrv_cone_flags;  // x depth_inverted, y write_gi, z write_ao, w frame_index
};

static const float kWrvConeStopAlpha = 0.96;
static const float kWrvConeMinAlpha = 1e-4;
// Short temporal cycle. The M2 build used 64 phases, whose beat against the game's own frame cadence read as flicker;
// eight phases resolve within a single TAA window and still decorrelate neighbouring pixels.
static const uint kWrvConeIgnPhases = 8u;

// Interleaved gradient noise, the same sequence the world passes use. The frame term decorrelates the per-cone step
// jitter and the tangent-basis rotation without any history texture.
float WrvConeIgn(uint2 pixel, uint frame)
{
  const float2 offset = float2(5.588238, 5.588238) * (float)(frame & (kWrvConeIgnPhases - 1u));
  const float2 p = float2(pixel) + offset;
  return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// Ring elevation of the AO cone set, in radians. AO keeps the M2 mapping keyed by its cone count; GI takes its own
// elevation from WrvGiRingElevation.
float WrvAoRingElevation(uint cone_count)
{
  if (cone_count <= 4u) return 1.04719755;
  if (cone_count == 5u) return 0.99483767;
  return 0.95993109;
}

// Neutral (unoccluded, no sky) AO target. Sky, invalid surfaces and the foliage exclusion all write this.
void WrvWriteNeutralAo(uint2 tp)
{
  if (wrv_cone_flags.z != 0u) g_wrv_ao_raw[tp] = float2(1.0, 1.0);
}

void WrvWriteInvalid(uint2 tp)
{
  if (wrv_cone_flags.y != 0u) g_wrv_gi_raw[tp] = float4(0.0, 0.0, 0.0, -1.0);
  WrvWriteNeutralAo(tp);
}

// One cosine-hemisphere cone march. Returns the radiance the cone accumulated; `ao_occlusion` and `alpha_out` are the
// AO distance-limited occupancy and the radiance transmittance the AO/sky terms need. `max_distance` bounds the march
// (GI reach); 0 keeps the full step budget so the AO term can still report sky visibility past its occlusion radius.
// `linear_clamp` and `mip_blend` are the sampling switches WrvSampleAnisoFaces takes: the AO set passes 0/0 for one
// rounded mip and a hard cascade switch, GI keeps the full blend.
float3 WrvMarchCone(float3 origin, float3 direction, float first_step, uint max_steps, float tan_half, float voxel_c0,
                    float ao_radius, float falloff_power, float max_distance, float linear_clamp, float mip_blend,
                    out float ao_occlusion, out float alpha_out)
{
  ao_occlusion = 0.0;
  float acc_alpha = 0.0;
  float3 acc_radiance = 0.0;
  float t = first_step;
  [loop]
  for (uint step = 0u; step < max_steps; ++step) {
    if (max_distance > 0.0 && t > max_distance) break;
    const float diameter = max(2.0 * t * tan_half, 1e-3);
    const float3 sample_world = origin + direction * t;
    uint cascade = 0u;
    bool in_bounds = false;
    const float4 sample =
        WrvSampleAnisoFaces(sample_world, direction, diameter, linear_clamp, g_wrv_face_sampler, cascade, in_bounds,
                            mip_blend);
    if (!in_bounds) break;
    const float voxel_c = max(wrv_cascade_voxel_size[cascade].x, voxel_c0);
    const float step_length = max(voxel_c, diameter * 0.75);
    // Empty voxels contribute no opacity, so they also have no alpha step and no distance falloff to evaluate.
    if (sample.a > kWrvConeMinAlpha) {
      // A thin shell read at a coarse cone footprint has to darken by the ratio of the step to the footprint, or a
      // distant wall sums to black and a near one to white.
      const float alpha_step =
          1.0 - pow(max(1.0 - saturate(sample.a), kWrvConeMinAlpha), step_length / max(diameter, voxel_c));
      acc_radiance += (1.0 - acc_alpha) * sample.rgb * alpha_step;
      acc_alpha += (1.0 - acc_alpha) * alpha_step;
      if (t <= ao_radius) {
        const float falloff = pow(saturate(1.0 - t / max(ao_radius, 1e-3)), max(falloff_power, 0.0));
        ao_occlusion = min(1.0, ao_occlusion + (1.0 - ao_occlusion) * alpha_step * falloff);
      }
    }
    if (acc_alpha >= kWrvConeStopAlpha) break;
    t += step_length;
  }
  alpha_out = acc_alpha;
  return acc_radiance;
}

// Hemisphere direction of cone `index`: 0 is the surface normal, the rest sit on a ring of `count - 1` azimuths.
float3 WrvConeDirection(uint index, uint count, float3 normal, float3 axis_t, float3 axis_b, float ring_sin,
                        float ring_cos)
{
  if (index == 0u) return normal;
  const float azimuth = 6.28318531 * (float)(index - 1u) / (float)max(count - 1u, 1u);
  const float3 ring = axis_t * cos(azimuth) + axis_b * sin(azimuth);
  return normalize(normal * ring_cos + ring * ring_sin);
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

  // Trace pixel tp represents the centre of its divisor x divisor full-resolution block (SVGF convention). With the
  // Full resolution option the divisor is 1 and this is the pixel itself.
  const uint divisor = max(wrv_trace_state.x, 1u);
  const int2 pf = min(int2(tp) * (int)divisor + (int)(divisor / 2u), int2(depth_w, depth_h) - 1);
  const float2 uv = (float2(pf) + 0.5) / float2(depth_w, depth_h);
  const float depth = g_depth.Load(int3(pf, 0)).x;
  const bool sky = (wrv_cone_flags.x != 0u) ? (depth <= 0.0) : (depth >= 1.0);
  const float3 n = DecodeFalcomMrtNormalAsGame(g_mrt_normal.Load(int3(pf, 0)).xy);
  const bool surface = !sky && dot(n, n) >= 0.5 && all(isfinite(n));
  if (!surface) {
    WrvWriteInvalid(tp);
    return;
  }

  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  if (abs(world_h.w) < 1e-6) {
    WrvWriteInvalid(tp);
    return;
  }
  const float3 p = world_h.xyz / world_h.w;
  const float3 normal = normalize(n);

  const bool write_gi = wrv_cone_flags.y != 0u;
  const bool write_ao = wrv_cone_flags.z != 0u;
  const float voxel_c0 = max(wrv_cascade_voxel_size[0].x, 1e-4);
  const float3 to_surface = normalize(p - wrv_camera_pos.xyz);
  // Bias once per pixel instead of once per cone: every cone shares the same origin.
  // to_surface points away from the camera; the bias must go back toward it, or it pushes the origin into the surface.
  const float3 origin = p + normal * (wrv_cone_lists.z * voxel_c0) - to_surface * (0.25 * voxel_c0);

  // Tangent basis rotated per pixel; the ring azimuths stay evenly spaced inside it. Two independent IGN seeds keep the
  // rotation and the per-step jitter from sharing a phase.
  const uint frame = wrv_cone_flags.w;
  const float phi = 6.28318531 * WrvConeIgn(tp, frame);
  const float3 up = abs(normal.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
  const float3 tangent = normalize(cross(up, normal));
  const float3 bitangent = cross(normal, tangent);
  const float3 axis_t = tangent * cos(phi) + bitangent * sin(phi);
  const float3 axis_b = cross(normal, axis_t);
  const float step_seed = WrvConeIgn(tp + uint2(17u, 31u), frame);

  if (write_gi) {
    const uint gi_cones = clamp(wrv_cone_dims.z, 1u, 16u);
    const uint gi_steps = clamp(wrv_cone_dims.w, 1u, 64u);
    const float gi_tan_half = max(wrv_gi_params.x, 1e-3) * max(wrv_cone_misc.x, 0.01);
    const float gi_max_distance = max(wrv_gi_params.w, 0.0);
    const float ring_sin = wrv_gi_params.z;
    const float ring_cos = wrv_gi_params.y;
    float3 gi = 0.0;
    const float gi_weight = 1.0 / (float)gi_cones;
    [loop]
    for (uint cone = 0u; cone < gi_cones; ++cone) {
      const float3 direction =
          WrvConeDirection(cone, gi_cones, normal, axis_t, axis_b, ring_sin, ring_cos);
      // Per-cone golden-ratio offset on top of the per-pixel IGN so neighbouring pixels do not step in lockstep.
      const float jitter = frac(step_seed + (float)cone * 0.61803398875);
      float ignition_ao = 0.0;
      float ignition_alpha = 0.0;
      // The AO terms are unused here (radius 0 skips them); gi_max_distance bounds the GI march.
      const float3 radiance = WrvMarchCone(origin, direction, voxel_c0 * (0.75 + 0.5 * jitter), gi_steps, gi_tan_half,
                                           voxel_c0, 0.0, 1.0, gi_max_distance, 1.0, 1.0, ignition_ao,
                                           ignition_alpha);
      gi += gi_weight * radiance;
    }
    g_wrv_gi_raw[tp] = float4(WrvClampFp16(gi), 1.0);
  }

  if (write_ao) {
    const uint ao_cones = clamp((uint)wrv_cone_lists.x, 1u, 16u);
    const uint ao_steps = clamp((uint)wrv_cone_lists.y, 1u, 64u);
    const float ao_radius = max(wrv_ao_params.x, 0.0);
    const float falloff_power = max(wrv_ao_params.y, 0.0);
    const float ao_tan_half = max(wrv_ao_params.w, 1e-3);
    // Receiver-side foliage exclusion: a marked leaf texel keeps full AO when Foliage AO Value is 1 and none at 0, so a
    // sweep restores occlusion smoothly. GI cones above still run on foliage.
    bool foliage_marked = false;
    if (wrv_trace_state.y != 0u) {
      uint mrt_w = 0u;
      uint mrt_h = 0u;
      g_mrt_normal.GetDimensions(mrt_w, mrt_h);
      const bool use_z = wrv_cone_lists.w >= 1.5;
      foliage_marked = FalcomFoliageMarked(g_mrt_normal, tp, uint2(trace_w, trace_h), uint2(depth_w, depth_h),
                                           uint2(mrt_w, mrt_h), use_z, divisor);
    }
    const float foliage_value = saturate(wrv_ao_params.z);
    if (foliage_marked && foliage_value <= 0.001) {
      WrvWriteNeutralAo(tp);
      return;
    }
    const float ring_elevation = WrvAoRingElevation(ao_cones);
    const float ring_sin = sin(ring_elevation);
    const float ring_cos = cos(ring_elevation);
    float ao = 0.0;
    float sky_vis = 0.0;
    // Sky visibility is weighted by the cone's elevation against the surface normal, normalised by the weights that were
    // used: the normal cone of an upward-facing surface counts 1 while its 60..90 degree ring can only see buildings, so
    // an equal-weight mean under-reports the sky that surface actually sees.
    float sky_weight_sum = 0.0;
    const float ao_weight = 1.0 / (float)ao_cones;
    [loop]
    for (uint cone = 0u; cone < ao_cones; ++cone) {
      const float3 direction =
          WrvConeDirection(cone, ao_cones, normal, axis_t, axis_b, ring_sin, ring_cos);
      const float jitter = frac(step_seed + (float)cone * 0.61803398875);
      float occlusion = 0.0;
      float alpha = 0.0;
      WrvMarchCone(origin, direction, voxel_c0 * (0.75 + 0.5 * jitter), ao_steps, ao_tan_half, voxel_c0, ao_radius,
                   falloff_power, 0.0, 0.0, 0.0, occlusion, alpha);
      ao += ao_weight * (1.0 - occlusion);
      const float sky_weight = max(dot(direction, normal), 0.0);
      sky_vis += sky_weight * (1.0 - alpha) * smoothstep(-0.05, 0.25, direction.y);
      sky_weight_sum += sky_weight;
    }
    const float sky_mean = sky_weight_sum > 1e-6 ? sky_vis / sky_weight_sum : 0.0;
    const float ao_out = foliage_marked ? lerp(1.0, saturate(ao), foliage_value) : saturate(ao);
    const float sky_out = foliage_marked ? lerp(1.0, saturate(sky_mean), foliage_value) : saturate(sky_mean);
    g_wrv_ao_raw[tp] = float2(ao_out, sky_out);
  }
}
