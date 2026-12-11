// wrv_diffuse_ao.cs_5_0.hlsl - WRV M2.1 macro AO cone pass.
//
// One thread per trace pixel traces a small set of cosine-hemisphere cones through the existing anisotropic six-face
// clipmap and produces the raw macro AO + sky visibility (u0 r16g16_float, r = AO, g = sky visibility). Sky, invalid
// normals and points outside every cascade write a neutral pair so the AO chain rejects the texel.
//
// The pass runs at the AO Resolution row's own trace size. The cone basis rotation and the per-cone step seed come from
// the shared IS-FAST volume when the AO IS-FAST toggle has it; without it they are today's interleaved gradient noise.
//
// Nothing here is game-specific: depth polarity comes from flags.x and the G-buffer normal decode is the shared Falcom
// decode used by wrv_radiance, so Kai, Sora 1st and Sora 2nd all run the same arithmetic.
//
// Inputs: t0 depth, t1 mrtTexture0 (normal, foliage marker, character flag), t2 IS-FAST noise (optional),
// t10..t15 previous-frame face radiance, b0 cb_scene, b10 WrvCone, b11 WrvClipmap, b12 WrvPass (trace state, AO tuning),
// s0 linear-wrap-XY/clamp-Z face sampler.

#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"

Texture2D<float4> g_depth : register(t0);
Texture2D<uint4> g_mrt_normal : register(t1);
Texture3D<float2> g_isfast_noise : register(t2);
RWTexture2D<float2> g_wrv_ao_raw : register(u0);

SamplerState g_wrv_face_sampler : register(s0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

cbuffer WrvCone : register(b10)
{
  uint4 wrv_cone_dims;   // x trace_w, y trace_h, z character macro AO, w character micro AO (floats via bit_cast)
  float4 wrv_cone_lists; // x AO cone count, y AO max steps, z normal bias (voxels), w game profile index
  uint4 wrv_cone_flags;  // x depth_inverted, y AO IS-FAST noise, z write_ao, w frame_index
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

// Ring elevation of the AO cone set, in radians, keyed by its cone count.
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

// One cosine-hemisphere cone march. Returns the radiance the cone accumulated; `ao_occlusion` and `alpha_out` are the
// AO distance-limited occupancy and the radiance transmittance the AO/sky terms need. `max_distance` bounds the march
// (0 keeps the full step budget so the AO term can still report sky visibility past its occlusion radius).
// `linear_clamp` and `mip_blend` are the sampling switches WrvSampleAnisoFaces takes: the AO set passes 0/0 for one
// rounded mip and a hard cascade switch.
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

  // Trace pixel tp represents the centre of its divisor x divisor full-resolution block (SVGF convention).
  const uint divisor = max(wrv_trace_state.x, 1u);
  const int2 pf = min(int2(tp) * (int)divisor + (int)(divisor / 2u), int2(depth_w, depth_h) - 1);
  const float2 uv = (float2(pf) + 0.5) / float2(depth_w, depth_h);
  const float depth = g_depth.Load(int3(pf, 0)).x;
  const bool sky = (wrv_cone_flags.x != 0u) ? (depth <= 0.0) : (depth >= 1.0);
  const uint4 mrt = g_mrt_normal.Load(int3(pf, 0));
  const float3 n = DecodeFalcomMrtNormalAsGame(mrt.xy);
  const bool surface = !sky && dot(n, n) >= 0.5 && all(isfinite(n));
  if (!surface) {
    WrvWriteNeutralAo(tp);
    return;
  }

  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  if (abs(world_h.w) < 1e-6) {
    WrvWriteNeutralAo(tp);
    return;
  }
  const float3 p = world_h.xyz / world_h.w;
  const float3 normal = normalize(n);

  const bool write_ao = wrv_cone_flags.z != 0u;
  const float voxel_c0 = max(wrv_cascade_voxel_size[0].x, 1e-4);
  const float3 to_surface = normalize(p - wrv_camera_pos.xyz);
  // Bias once per pixel instead of once per cone: every cone shares the same origin.
  // to_surface points away from the camera; the bias must go back toward it, or it pushes the origin into the surface.
  const float3 origin = p + normal * (wrv_cone_lists.z * voxel_c0) - to_surface * (0.25 * voxel_c0);

  // Tangent basis rotated per pixel; the ring azimuths stay evenly spaced inside it. Two independent seeds keep the
  // rotation and the per-step jitter from sharing a phase. The IS-FAST volume's .r/.g replace both seeds when bound.
  const uint frame = wrv_cone_flags.w;
  float rotation_seed;
  float step_seed;
  if (wrv_cone_flags.y != 0u) {
    const float2 noise = g_isfast_noise.Load(int4(int2(tp & 127u), int(frame) & 31, 0)).rg;
    rotation_seed = noise.r;
    step_seed = noise.g;
  } else {
    rotation_seed = WrvConeIgn(tp, frame);
    step_seed = WrvConeIgn(tp + uint2(17u, 31u), frame);
  }
  const float phi = 6.28318531 * rotation_seed;
  const float3 up = abs(normal.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
  const float3 tangent = normalize(cross(up, normal));
  const float3 bitangent = cross(normal, tangent);
  const float3 axis_t = tangent * cos(phi) + bitangent * sin(phi);
  const float3 axis_b = cross(normal, axis_t);

  if (write_ao) {
    const uint ao_cones = clamp((uint)wrv_cone_lists.x, 1u, 16u);
    const uint ao_steps = clamp((uint)wrv_cone_lists.y, 1u, 64u);
    const float ao_radius = max(wrv_ao_params.x, 0.0);
    const float falloff_power = max(wrv_ao_params.y, 0.0);
    const float ao_tan_half = max(wrv_ao_params.w, 1e-3);
    // Receiver-side foliage exclusion: a marked leaf texel keeps full AO when Foliage AO Value is 1 and none at 0, so a
    // sweep restores occlusion smoothly. GI cones above still run on foliage.
    uint mrt_w = 0u;
    uint mrt_h = 0u;
    g_mrt_normal.GetDimensions(mrt_w, mrt_h);
    const bool use_z = wrv_cone_lists.w >= 1.5;
    // M2.7d character AO: Kai marks character pixels in mrt0.z bit 8, Sora has the inverse test on mrt0.w bit 3, exactly
    // as the lighting shaders classify them. Characters take their own macro and detail amounts from WrvCone.dims.zw and
    // never enter the foliage exclusion or the environment composition.
    const bool character = use_z ? (mrt.z & 0x100u) != 0u : (mrt.w & 8u) == 0u;
    const float char_macro = saturate(asfloat(wrv_cone_dims.z));
    const float char_micro = saturate(asfloat(wrv_cone_dims.w));
    bool foliage_marked = false;
    if (!character && wrv_trace_state.y != 0u) {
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
    // M2.6 detail AO: a short screen-space horizon term for the contact shading the voxels are too coarse to show. It
    // runs on the same dispatch and writes the same raw target, so the existing temporal/filter/upsample chain carries it.
    // M2.7d: characters use their own amount, so the world Detail AO slider never has to run for them.
    const float detail_strength = character ? char_micro : saturate(wrv_micro_params.x);
    float detail = 1.0;
    if (detail_strength > 0.001) {
      const uint detail_slices = clamp((uint)wrv_micro_params.z, 1u, 8u);
      const uint detail_steps = clamp((uint)wrv_micro_params.w, 1u, 16u);
      const float detail_radius = max(wrv_micro_params.y, 1e-3);
      const float pi = 3.14159265358979323846;
      const float half_pi = 0.5 * pi;
      // The camera comes from this draw's viewInv_g, never from wrv_camera_pos: that one is an older CPU readback and
      // would be off while the camera moves.
      const float3 cam = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
      const float3 V = normalize(cam - p);
      const float2 full = float2(depth_w, depth_h);
      // Metres per pixel of this surface: the same depth one pixel to the right lies on the same surface plane.
      const float4 right_h = mul(float4((uv.x + 1.0 / full.x) * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0),
                                 viewProjInv_g);
      const float mpp = abs(right_h.w) > 1e-6 ? length(right_h.xyz / right_h.w - p) : 0.0;
      const float radius_px = mpp > 1e-6 ? min(detail_radius / mpp, 64.0) : 0.0;
      if (radius_px >= 1.5) {
        float detail_sum = 0.0;
        [loop]
        for (uint slice = 0u; slice < detail_slices; ++slice) {
          const float slice_phi = ((float)slice + rotation_seed) * pi / (float)detail_slices;
          const float2 sdir = float2(cos(slice_phi), sin(slice_phi));
          const float2 tuv = uv + sdir / full;
          const float4 t_h = mul(float4(tuv.x * 2.0 - 1.0, 1.0 - tuv.y * 2.0, depth, 1.0), viewProjInv_g);
          const float3 T = t_h.xyz / t_h.w - p;
          const float3 D = normalize(T - V * dot(T, V));
          const float3 A = normalize(cross(D, V));
          const float3 PN = normal - A * dot(normal, A);
          const float plen = length(PN);
          if (!all(isfinite(PN)) || plen < 1e-3) {
            // A degenerate slice carries no horizon to measure; count it as fully visible.
            detail_sum += 1.0;
            continue;
          }
          const float cos_n = saturate(dot(PN, V) / max(plen, 1e-4));
          const float n = sign(dot(D, PN)) * acos(clamp(cos_n, -1.0, 1.0));
          const float low0 = cos(n + half_pi);
          const float low1 = cos(n - half_pi);
          float hc0 = low0;
          float hc1 = low1;
          [unroll]
          for (uint side = 0u; side < 2u; ++side) {
            const float2 direction = side == 0u ? sdir : -sdir;
            const float low = side == 0u ? low0 : low1;
            float horizon = low;
            [loop]
            for (uint step = 0u; step < detail_steps; ++step) {
              const float t = ((float)step + step_seed) / (float)detail_steps;
              const float offset_px = max(1.0, t * t * radius_px) + 0.3;
              const int2 tap = int2(round(float2(pf) + direction * offset_px));
              if (tap.x < 0 || tap.y < 0 || tap.x >= (int)depth_w || tap.y >= (int)depth_h) break;
              const float tap_depth = g_depth.Load(int3(tap, 0)).x;
              const bool tap_sky = (wrv_cone_flags.x != 0u) ? (tap_depth <= 0.0) : (tap_depth >= 1.0);
              if (tap_sky) continue;
              // A leaf texel is not an occluder of the detail term while the exclusion runs, exactly like the volume tap.
              if (wrv_trace_state.y != 0u
                  && FalcomFoliageMarked(g_mrt_normal, uint2(tap), uint2(depth_w, depth_h), uint2(depth_w, depth_h),
                                         uint2(mrt_w, mrt_h), use_z, 1u)) {
                continue;
              }
              const float2 tap_uv = (float2(tap) + 0.5) / full;
              const float4 tap_h = mul(float4(tap_uv.x * 2.0 - 1.0, 1.0 - tap_uv.y * 2.0, tap_depth, 1.0),
                                       viewProjInv_g);
              if (abs(tap_h.w) < 1e-6) continue;
              const float3 delta = tap_h.xyz / tap_h.w - p;
              const float dist = length(delta);
              if (dist < 1e-5) continue;
              const float w = saturate(1.0 - dist * dist / (detail_radius * detail_radius));
              horizon = max(horizon, lerp(low, dot(delta, V) / dist, w));
            }
            if (side == 0u) hc0 = horizon;
            else hc1 = horizon;
          }
          const float h0 = clamp(-acos(clamp(hc1, -1.0, 1.0)), n - half_pi, n + half_pi);
          const float h1 = clamp(acos(clamp(hc0, -1.0, 1.0)), n - half_pi, n + half_pi);
          const float arc0 = (cos_n + 2.0 * h0 * sin(n) - cos(2.0 * h0 - n)) * 0.25;
          const float arc1 = (cos_n + 2.0 * h1 * sin(n) - cos(2.0 * h1 - n)) * 0.25;
          detail_sum += plen * (arc0 + arc1);
        }
        const float mean_detail = detail_sum / (float)detail_slices;
        detail = isfinite(mean_detail) ? saturate(mean_detail) : 1.0;
      }
    }
    float ao_out;
    if (character) {
      ao_out = lerp(1.0, saturate(ao), char_macro) * lerp(1.0, detail, char_micro);
    } else {
      const float ao_detailed = saturate(ao) * lerp(1.0, detail, detail_strength);
      ao_out = foliage_marked ? lerp(1.0, ao_detailed, foliage_value) : ao_detailed;
    }
    const float sky_out = foliage_marked ? lerp(1.0, saturate(sky_mean), foliage_value) : saturate(sky_mean);
    g_wrv_ao_raw[tp] = float2(ao_out, sky_out);
  }
}
