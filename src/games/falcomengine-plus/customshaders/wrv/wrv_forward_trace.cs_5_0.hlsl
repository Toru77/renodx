// wrv_forward_trace.cs_5_0.hlsl - WRV M4.2 unified forward t17 reflection trace.
//
// One thread per internal-resolution pixel of the exported forward glass (u7 lod_transparent) or opaque character/metal
// (u7 lod_opaque) draw. The export packs the game forward shader's depth and its environment-cube mip fraction as
// (depth24 << 8 | lod8), so the trace decodes the world position and tuned roughness from that word. Opaque pixels and
// glass pixels that match g_depth take the opaque MRT normal; transparent glass in front of g_depth reconstructs its
// surface normal from the neighbouring export world positions. The reflection then runs the shared M3 SSSR + probe +
// world-cache pipeline (WrvSsrMarch, WrvSsrTraceHit, WrvTraceReflection). Output u0 stores rgb reflected radiance and
// a = 1 where the export was valid, so the patched forward shaders can read it at t49 with t50 for the export and the
// opaque replay can add (FRR_char - cube) into RT0.
//
// Inputs: t0 u7 export, t1 internal depth, t2 mrt0 normal, t3 depth pyramid, t4 previous-frame scene colour, t5 motion,
// t7 remembered sky, t8 unbound (no cubemap fallback), t10..t15 relit face radiance, t16 world-cache entries, t17/t18
// front reflection probe depth/colour cubes.
// Output: u0 RGBA16F reflected radiance + validity. b0 cb_scene, b9 WrvProbe, b10 WrvReflection, b11 WrvClipmap, b12
// WrvPass (wrv_pass_flags.y: 0 glass, 1 opaque, z: SSR toggle; wrv_ao_params.x: intensity, y: roughness scale). s0 face,
// s1 linear, s2 point.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"
#include "wrv_reflection_common.hlsli"
#include "wrv_reflection_trace.hlsli"

Texture2D<uint> g_lod_export : register(t0);
Texture2D<float4> g_depth : register(t1);
Texture2D<uint4> g_mrt0 : register(t2);
Texture2D<float> g_hiz : register(t3);
Texture2D<float4> g_scene : register(t4);
Texture2D<float4> g_motion : register(t5);
Texture2D<float4> g_sky : register(t7);
TextureCube<float4> g_env_cube : register(t8);
StructuredBuffer<uint4> g_refl_world_cache : register(t16);
Texture2DArray<uint> g_probe_front : register(t17);
Texture2DArray<float4> g_probe_colour : register(t18);
RWTexture2D<float4> g_frr_out : register(u0);

SamplerState g_face_sampler : register(s0);
SamplerState g_linear_sampler : register(s1);
SamplerState g_point_sampler : register(s2);

cbuffer cb_scene : register(b0)
{
  float4x4 view_g : packoffset(c0);
  float4x4 viewInv_g : packoffset(c4);
  float4x4 proj_g : packoffset(c8);
  float4x4 projInv_g : packoffset(c12);
  float4x4 viewProjInv_g : packoffset(c20);
  float2 resolutionScaling_g : packoffset(c49);
};

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  const uint full_w = refl_dims.z;
  const uint full_h = refl_dims.w;
  const bool half_res = wrv_pass_flags.w != 0u;
  const uint2 base = half_res ? p * 2u : p;
  if (full_w == 0u || full_h == 0u || base.x >= full_w || base.y >= full_h) return;

  uint packed = 0u;
  uint quad_mask = 0u;
  uint2 trace_p = base;
  if (half_res)
  {
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
      const uint2 pixel = base + uint2((i & 1u) != 0u ? 1u : 0u, (i >> 1u) != 0u ? 1u : 0u);
      if (pixel.x >= full_w || pixel.y >= full_h) continue;
      const uint value = g_lod_export.Load(int3(pixel, 0));
      if (value == 0u)
      {
        g_frr_out[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        continue;
      }
      quad_mask |= (1u << i);
      if (packed == 0u)
      {
        packed = value;
        trace_p = pixel;
      }
    }
    if (packed == 0u) return;
  }
  else
  {
    packed = g_lod_export.Load(int3(trace_p, 0));
    if (packed == 0u)
    {
      g_frr_out[trace_p] = float4(0.0, 0.0, 0.0, 0.0);
      return;
    }
  }
  const float forward_intensity = max(wrv_ao_params.x, 0.0);
  const float forward_roughness_scale = max(wrv_ao_params.y, 0.0);
  const bool forward_ssr = wrv_pass_flags.z != 0u;
  const float depth = float(packed >> 8u) * (1.0 / 16777215.0);
  const float lod = float(packed & 0xFFu) * (1.0 / 16.0);
  const float roughness = saturate((lod / max(refl_miss.w - 1.0, 1.0)) * forward_roughness_scale);
  const float2 uv = (float2(trace_p) + 0.5) / float2(full_w, full_h);
  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 position = world_h.xyz / max(world_h.w, 1e-6);
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float3 view_dir = normalize(position - camera);

  float3 normal = 0.0;
  if (wrv_pass_flags.y != 0u)
  {
    normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(trace_p, 0)).xy);
  }
  else
  {
    // Transparent glass in front of the opaque depth has no MRT normal; walk up to eight texels outward along each
    // cardinal side while the export stays coplanar, then take 1-sided/2-sided differences of the farthest positions so
    // 24-bit depth quantization cannot band the normal across flat panes. On steep/grazing floors where no neighbour
    // passes the tolerance, fall back to the closer r=1 neighbour on that axis before giving up to the view plane.
    const int2 offsets[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
    float3 neighbours[4] = {position, position, position, position};
    bool valid[4] = {false, false, false, false};
    float3 r1_neighbours[4] = {position, position, position, position};
    float r1_depth_diff[4] = {1e30, 1e30, 1e30, 1e30};
    bool r1_valid[4] = {false, false, false, false};
    const float depth_tolerance = max(depth * 0.12, 2e-4);
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
      for (uint r = 1u; r <= 8u; ++r)
      {
        const int2 coord = int2(trace_p) + offsets[i] * (int)r;
        if (coord.x < 0 || coord.y < 0 || coord.x >= (int)full_w || coord.y >= (int)full_h) break;
        const uint neighbour_packed = g_lod_export.Load(int3(coord, 0));
        if (neighbour_packed == 0u) break;
        const float neighbour_depth = float(neighbour_packed >> 8u) * (1.0 / 16777215.0);
        const float depth_diff = abs(neighbour_depth - depth);
        if (r > 1u && depth_diff > depth_tolerance) break;
        const float2 neighbour_uv = (float2(coord) + 0.5) / float2(full_w, full_h);
        const float4 neighbour_world_h =
            mul(float4(neighbour_uv.x * 2.0 - 1.0, 1.0 - neighbour_uv.y * 2.0, neighbour_depth, 1.0), viewProjInv_g);
        const float3 neighbour_world = neighbour_world_h.xyz / max(neighbour_world_h.w, 1e-6);
        if (r == 1u)
        {
          r1_neighbours[i] = neighbour_world;
          r1_depth_diff[i] = depth_diff;
          r1_valid[i] = true;
          if (depth_diff > depth_tolerance) break;
        }
        neighbours[i] = neighbour_world;
        valid[i] = true;
      }
    }
    // M4.2d: 1-sided finite differences keep a usable normal on glass edges where one neighbour is missing.
    float3 dx = 0.0;
    float3 dy = 0.0;
    bool dx_valid = false;
    bool dy_valid = false;
    if (valid[0] && valid[1])
    {
      dx = neighbours[1] - neighbours[0];
      dx_valid = true;
    }
    else if (valid[1])
    {
      dx = neighbours[1] - position;
      dx_valid = true;
    }
    else if (valid[0])
    {
      dx = position - neighbours[0];
      dx_valid = true;
    }
    else if (r1_valid[0] || r1_valid[1])
    {
      const bool use_right = r1_valid[1] && (!r1_valid[0] || r1_depth_diff[1] <= r1_depth_diff[0]);
      dx = use_right ? (r1_neighbours[1] - position) : (position - r1_neighbours[0]);
      dx_valid = true;
    }
    if (valid[2] && valid[3])
    {
      dy = neighbours[3] - neighbours[2];
      dy_valid = true;
    }
    else if (valid[3])
    {
      dy = neighbours[3] - position;
      dy_valid = true;
    }
    else if (valid[2])
    {
      dy = position - neighbours[2];
      dy_valid = true;
    }
    else if (r1_valid[2] || r1_valid[3])
    {
      const bool use_down = r1_valid[3] && (!r1_valid[2] || r1_depth_diff[3] <= r1_depth_diff[2]);
      dy = use_down ? (r1_neighbours[3] - position) : (position - r1_neighbours[2]);
      dy_valid = true;
    }
    const float3 n = (dx_valid && dy_valid) ? cross(dx, dy) : 0.0;
    if (dot(n, n) > 1e-10)
    {
      normal = normalize(n);
      if (dot(normal, -view_dir) < 0.0) normal = -normal;
      // Stabilize near-horizontal glass planes against 24-bit u7 depth quantization bands.
      const float abs_ny = abs(normal.y);
      if (abs_ny > 0.98)
      {
        const float3 plane_up = float3(0.0, normal.y >= 0.0 ? 1.0 : -1.0, 0.0);
        normal = normalize(lerp(normal, plane_up, smoothstep(0.98, 0.995, abs_ny)));
      }
    }
    else
    {
      normal = -view_dir;
    }
  }

  const float3 reflection_dir = reflect(view_dir, normal);
  float3 ssr_rgb = 0.0;
  float ssr_weight = 0.0;
  if (forward_ssr && refl_ssr.x != 0u && roughness < 0.85)
  {
    float3 screen_origin = float3(uv, depth);
    const float3 view_position = WrvSsrScreenToView(screen_origin, projInv_g);
    const float3 view_normal = normalize(mul(float4(normal, 0.0), view_g).xyz);
    // Offset the march origin slightly along +view_normal so grazing rays clear the surface's own quantized 24-bit
    // u7 depth in g_hiz instead of self-intersecting.
    const float ssr_bias = max(0.02, 0.002 * abs(view_position.z));
    const float3 biased_view = view_position + view_normal * ssr_bias;
    float3 march_view_origin = view_position;
    const float4 biased_clip = mul(float4(biased_view, 1.0), proj_g);
    if (biased_clip.w > 1e-5)
    {
      const float3 biased_ndc = biased_clip.xyz / biased_clip.w;
      const float3 biased_screen =
          float3(biased_ndc.x * 0.5 + 0.5, 0.5 - biased_ndc.y * 0.5, biased_ndc.z);
      if (all(biased_screen.xy >= 0.0) && all(biased_screen.xy <= 1.0))
      {
        march_view_origin = biased_view;
        screen_origin = biased_screen;
      }
    }
    const float3 view_direction = normalize(view_position);
    const float3 view_reflection = reflect(view_direction, view_normal);
    const float3 screen_direction = WrvSsrProjectDirection(march_view_origin, view_reflection, screen_origin, proj_g);
    const uint2 full = uint2(full_w, full_h);
    const uint max_intersections = clamp(refl_ssr_flags.x, 8u, 256u);
    bool exhausted = false;
    bool continued = false;
    const float3 hit = WrvSsrMarch(g_hiz, screen_origin, screen_direction, true, full, 0u, max_intersections,
                                   projInv_g, exhausted, continued);
    const float footprint_half_angle = roughness > 0.0 ? WrvReflectionHalfAngle(roughness) : 0.0;
    const WrvSsrHit trace = WrvSsrTraceHit(
        g_hiz, g_mrt0, g_scene, g_depth, g_motion, g_point_sampler, g_linear_sampler, screen_origin, uv, hit,
        screen_direction, full, full, projInv_g, viewProjInv_g, footprint_half_angle, exhausted, false,
        float2(1.0, 1.0));
    ssr_rgb = trace.radiance;
    ssr_weight = WrvSsrHandoffWeight(uv, normal, view_dir, roughness, trace.confidence);
  }

  float3 probe_radiance = 0.0;
  bool probe_hole = false;
  if (ssr_weight < 0.99)
  {
    const WrvReflectionResult reflection =
        WrvTraceReflection(position, normal, reflection_dir, roughness, camera, g_probe_front, g_probe_colour, g_sky,
                           g_env_cube, g_linear_sampler, g_refl_world_cache);
    probe_radiance = reflection.radiance;
    // M4.2h: a downward probe miss would paint remembered blue sky onto ground reflections, so tag it as a hole too.
    const bool downward_miss = (reflection.probe_result == 1u && reflection_dir.y < -0.02);
    probe_hole = ((reflection.probe_result == 2u || downward_miss) && reflection.cache_weight <= 0.0
                  && reflection.probe_colour_weight <= 0.0);
    // M4.2e: refl_miss.z is zeroed for the forward trace (t8 is unbound), so the miss fallback takes no cubemap sample.
    // On a miss path take the remembered sky directly for both zero and partial sky confidence, giving a smooth sky
    // radiance with no dark seam and no cubemap fallback.
    if ((uint)refl_miss.x != 3u && reflection.fill_source != 1u && reflection.cache_weight <= 0.0
        && reflection.probe_colour_weight <= 0.0)
    {
      const float sky_miss_scale = max(wrv_ao_params.w, 0.0);
      if (sky_miss_scale > 0.0)
      {
        float3 sky_value = 0.0;
        float sky_confidence = 0.0;
        WrvSampleRememberedSky(reflection_dir, g_sky, g_linear_sampler, sky_value, sky_confidence);
        // M4.2f: soft-knee compress extreme HDR sky radiance so glass sky reflections stay crisp without blowing out.
        const float sky_luma = max(dot(sky_value, float3(0.2126, 0.7152, 0.0722)), 1e-4);
        const float sky_scale =
            sky_luma > 1.25 ? (1.25 + (sky_luma - 1.25) / (1.0 + (sky_luma - 1.25))) / sky_luma : 1.0;
        // M4.2h: use a muted ambient fallback for downward misses if hole fill finds no valid neighbour.
        probe_radiance = sky_value * sky_scale * (downward_miss ? 0.15 : 1.0) * max(refl_miss.y, 0.0)
            * sky_miss_scale;
      }
      else
      {
        probe_radiance = 0.0;
      }
    }
  }
  const float3 radiance = lerp(probe_radiance, ssr_rgb, ssr_weight) * forward_intensity;
  const float4 out_color = float4(WrvClampFp16(radiance), probe_hole ? 0.5 : 1.0);
  if (half_res)
  {
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
      if ((quad_mask & (1u << i)) == 0u) continue;
      const uint2 pixel = base + uint2((i & 1u) != 0u ? 1u : 0u, (i >> 1u) != 0u ? 1u : 0u);
      g_frr_out[pixel] = out_color;
    }
  }
  else
  {
    g_frr_out[trace_p] = out_color;
  }
}
