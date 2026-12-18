// WRV debug view.
//
// Renders every debug mode into wrv_debug_tex at the internal render resolution (depth_w x depth_h):
//   Voxel Albedo, Voxel Normal, Cascade ID, Voxel Radiance, Aniso Mip, Raymarch Volume,
//   Diffuse GI Raw, Diffuse GI, AO Denoised, Sky Visibility, Sky Light, Reflection Guide, Reflection Trace Raw,
//   Reflection Final, SSR Confidence, Reflection Source, Water Reflection, Reflection Cache, Probe Coverage,
//   Probe Panorama, Probe Trace, Probe Colour, Forward Reflection.
// M3.24e Water Source and M3.24k Water SSR Reject are not rendered here: the water trace paints them into its own
// output, inside the water pixels the game's composite covers.
// A small top-left compass reads g_wrv_octants directly (word 0 = this frame, word 1 = decaying clipmap) and paints
// the eight azimuth sectors, so real behind-camera voxel coverage is visible without any CPU readback.
//
// Every debug image replaces the lighting output at t53 and is therefore still tonemapped, exposed and LUT'd by the
// game. The HDR conditioning at the end keeps it below the game's bloom threshold; it bounds the blowout but cannot
// remove the game's own exposure and colour grade, which happens downstream. Sora's forward clouds, water and glass
// composite over the debug image by design because they draw after t53; kSoraTonemapHash stays untouched.
//
// Inputs: t0 tier, t1 normal, t3 depth, t4 screen radiance, t5 octant mask, t6 raw GI, t7 raw AO/sky openness,
// t8 denoised GI, t9 denoised AO/sky, t10..t15 face radiance, t16 reflection guide, t17 reflection trace,
// t18 reflection final, t19 reflection source (screen-space weight, probe hit, world-cache weight, probe result code),
// t20 water reflection, t21 per-pixel world-cache lookup (radiance, weight), t22 the front reflection probe depth,
// t23 the front reflection probe colour, t24/t25 the traced forward character/glass reflection targets, b0 cb_scene,
// b9 WrvProbe (probe views only), b11 WrvClipmap,
// b12 WrvPass (flags.x = debug view, flags.y = depth inverted).

#include "wrv_common.hlsli"
#include "wrv_reflection_common.hlsli"
#include "wrv_reflection_probe.hlsli"

Texture3D<uint> g_wrv_albedo_tier : register(t0);
Texture3D<uint> g_wrv_normal : register(t1);
Texture2D<float> g_depth : register(t3);
Texture2D<float4> g_wrv_radiance : register(t4);
Buffer<uint> g_wrv_octants : register(t5);
Texture2D<float4> g_wrv_gi_raw : register(t6);
// t7 is the raymarch view's raw AO or the Sky Light view's trace openness; RunDebugPass binds whichever that view reads.
Texture2D<float4> g_wrv_debug_aux : register(t7);
Texture2D<float4> g_wrv_gi : register(t8);
Texture2D<float4> g_wrv_ao_sky : register(t9);
Texture2D<float4> g_wrv_refl_guide : register(t16);
Texture2D<float4> g_wrv_refl_trace : register(t17);
Texture2D<float4> g_wrv_refl_final : register(t18);
Texture2D<float4> g_wrv_refl_source : register(t19);
Texture2D<float4> g_wrv_water : register(t20);
Texture2D<float4> g_wrv_refl_cache : register(t21);
Texture2DArray<uint> g_wrv_probe_front : register(t22);
Texture2DArray<float4> g_wrv_probe_colour : register(t23);
Texture2D<float4> g_wrv_frr_char : register(t24);
Texture2D<float4> g_wrv_frr_glass : register(t25);
RWTexture2D<float4> g_wrv_debug : register(u0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewProjInv_g : packoffset(c20);
};

// b9 WrvProbe is declared by wrv_reflection_probe.hlsli (included above).

static const int kCompassSize = 96;
static const int kCompassCenter = 48;
static const int kCompassRadius = 42;
// Display scale for the albedo and normal views: 1.0 albedo would otherwise sit at the top of the game's tonemap and
// bloom picks it up as a light source.
static const float kWrvDebugHdrScale = 0.25f;

// Same ladder as the debug-view labels: 1 albedo, 2 normal, 3 cascade id, 4 radiance, 5 aniso mip, 6 raymarch,
// 7 raw diffuse GI, 8 denoised diffuse GI, 9 denoised AO, 10 sky visibility, 11 sky light.
static const uint kWrvViewRaymarch = 6u;
static const uint kWrvViewGiRaw = 7u;

float3 WrvCascadeColor(uint cascade)
{
  switch (cascade) {
    case 0u: return float3(0.15, 0.55, 1.0);
    case 1u: return float3(0.20, 1.0, 0.35);
    case 2u: return float3(1.0, 0.70, 0.15);
    default: return float3(1.0, 0.25, 0.55);
  }
}

float3 WrvAnisoSample(uint cascade, int3 local, float3 direction, uint mip)
{
  const uint clamped_mip = min(mip, WRV_ANISO_MIP_COUNT - 1u);
  const int3 mip_grid = max(int3(1, 1, 1), int3(wrv_grid_dim.xyz) >> clamped_mip);
  const int3 cell = int3(WrvWrapInt(local.x >> clamped_mip, (uint)mip_grid.x),
                         WrvWrapInt(local.y >> clamped_mip, (uint)mip_grid.y),
                         WrvWrapInt(local.z >> clamped_mip, (uint)mip_grid.z));
  const uint stack_z = (uint)cell.z + cascade * (uint)mip_grid.z;
  return WrvDirectionalSample(uint3((uint)cell.x, (uint)cell.y, stack_z), direction, clamped_mip).rgb;
}

// Perceptual conditioning applied to the debug image before it reaches the game's tonemap. Albedo and normal views are
// display-space data, so they only need a linear scale; Cascade ID is authored as a perceptual hue and keeps its power
// curve; the raymarch views carry accumulated radiance and get a soft shoulder instead of a hard clip.
float3 WrvDebugCondition(float3 color, uint view)
{
  switch (view) {
    case 1u:
    case 2u:
    case 9u:
    case 10u:
    case 11u:
    case 15u:
    case 16u:
    case 19u:
    case 20u:
    case 21u:
    case 22u:
      // Display-space data: albedo, normals, the AO/sky pair, the sky openness, the SSR weight, the source colours and
      // the probe views are already 0..1 values.
      return saturate(color) * kWrvDebugHdrScale;
    case 3u:
      return pow(saturate(color), 2.2) * kWrvDebugHdrScale;
    default: {
      const float peak = max(max(color.r, color.g), color.b);
      return color * (1.0 / (1.0 + max(peak, 0.0) * 0.5));
    }
  }
}

// Equirectangular direction in world axes for one panorama pixel: u runs a full turn around +Y and v from +Y down to -Y.
float3 WrvProbePanoramaDirection(float2 uv)
{
  const float azimuth = (uv.x * 2.0 - 1.0) * 3.14159265358979323846;
  const float elevation = (0.5 - uv.y) * 3.14159265358979323846;
  const float cos_elevation = cos(elevation);
  return float3(sin(azimuth) * cos_elevation, sin(elevation), cos(azimuth) * cos_elevation);
}

// Screen pixel to the source texel of a target that is smaller than the internal depth size. The mapping is exact and
// normalized (pixel centre -> source frame), so a floor-mip source such as 104x58 at 1664x936 lands edge-to-edge with no
// bottom-row drift, and Views 7..11 stay correct when GI and AO run at different resolutions.
uint2 WrvDebugSourceTexel(uint2 pixel, uint2 full, uint2 source)
{
  if (source.x == 0u || source.y == 0u || full.x == 0u || full.y == 0u) return uint2(0u, 0u);
  return min((uint2)((float2(pixel) + 0.5) * float2(source) / float2(full)), source - 1u);
}

void WrvCompass(uint2 pixel, uint view, inout float3 color)
{
  if (pixel.x >= (uint)kCompassSize || pixel.y >= (uint)kCompassSize) return;
  const int2 offset = int2(pixel) - int2(kCompassCenter, kCompassCenter);
  const int distance = abs(offset.x) + abs(offset.y);  // diamond is enough for sector readability
  if (distance < 6) {
    color = WrvDebugCondition(float3(1.0, 1.0, 1.0), view);
    return;
  }
  if (distance > kCompassRadius) return;
  const uint frame_mask = g_wrv_octants[0];
  const uint clipmap_mask = g_wrv_octants[1];
  const float sector_turns = atan2((float)offset.x, (float)-offset.y) * (1.0 / 6.28318530717958647692) + 0.5;
  const uint sector = (uint)(sector_turns * 8.0) % 8u;
  const bool frame_set = (frame_mask & (1u << sector)) != 0u;
  const bool clipmap_set = (clipmap_mask & (1u << sector)) != 0u;
  if (distance < kCompassRadius - 12) {
    color = WrvDebugCondition(frame_set ? float3(0.20, 1.0, 0.25) : float3(0.18, 0.18, 0.18), view);
  } else {
    color = WrvDebugCondition(clipmap_set ? float3(0.20, 0.60, 1.0) : float3(0.10, 0.10, 0.10), view);
  }
}

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  const uint width = wrv_internal_depth_w;
  const uint height = wrv_internal_depth_h;
  if (width == 0u || height == 0u || p.x >= width || p.y >= height) return;
  const uint view = wrv_pass_flags.x;
  if (view == 0u) {
    g_wrv_debug[p] = float4(0.0, 0.0, 0.0, 1.0);
    return;
  }

  // M2 views 7..10 read the SH trace and the AO chain outputs directly: no voxel selection and no ray march. A missing
  // target (its effect is off) reads black rather than the clipmap centre. The upper bound keeps the M3 reflection views
  // 12..17 out of this block; without it every one of them fell through to the AO/sky else branch below.
  if (view >= kWrvViewGiRaw && view < 12u) {
    float3 value = 0.0;
    uint source_w = 0u;
    uint source_h = 0u;
    if (view == 7u) {
      g_wrv_gi_raw.GetDimensions(source_w, source_h);
      if (source_w != 0u) {
        value = g_wrv_gi_raw
                    .Load(int3(WrvDebugSourceTexel(p, uint2(width, height), uint2(source_w, source_h)), 0))
                    .rgb;
        // The SH chain stores the raw L0 coefficient in .rgb, so View 7 needs the isotropic evaluation weight to match
        // View 8's exposure: E = L0 * Y00, displayed as the 2 * Y00 nominal isotropic term.
        if ((wrv_pass_flags.z & 1u) != 0u) value *= 0.56418958f;
      }
    } else if (view == 8u) {
      g_wrv_gi.GetDimensions(source_w, source_h);
      if (source_w != 0u) {
        value = g_wrv_gi.Load(int3(WrvDebugSourceTexel(p, uint2(width, height), uint2(source_w, source_h)), 0)).rgb;
      }
    } else if (view == 9u) {
      g_wrv_ao_sky.GetDimensions(source_w, source_h);
      if (source_w != 0u) {
        value =
            g_wrv_ao_sky.Load(int3(WrvDebugSourceTexel(p, uint2(width, height), uint2(source_w, source_h)), 0)).rrr;
      }
    } else if (view == 11u) {
      g_wrv_debug_aux.GetDimensions(source_w, source_h);
      if (source_w != 0u) {
        value = g_wrv_debug_aux
                    .Load(int3(WrvDebugSourceTexel(p, uint2(width, height), uint2(source_w, source_h)), 0))
                    .rrr;
      }
    } else {
      g_wrv_ao_sky.GetDimensions(source_w, source_h);
      if (source_w != 0u) {
        value =
            g_wrv_ao_sky.Load(int3(WrvDebugSourceTexel(p, uint2(width, height), uint2(source_w, source_h)), 0)).ggg;
      }
    }
    const float3 debug_color = WrvDebugCondition(value, view);
    g_wrv_debug[p] = float4(max(debug_color, 0.0), 1.0);
    return;
  }

  // M3.1/M3.2 views 12..16 read the reflection chain directly: the guide, the trace-resolution trace result, the resolved
  // full-resolution image, the screen-space hand-off weight and the source split.
  if (view >= 12u && view < 19u) {
    float3 value = 0.0;
    if (view == 12u) {
      const float4 guide = g_wrv_refl_guide.Load(int3(p, 0));
      const uint site = (uint)round(guide.y * 255.0);
      float3 site_color = float3(0.2, 0.2, 0.2);
      if (site == 1u) site_color = float3(0.2, 0.5, 1.0);
      else if (site == 2u) site_color = float3(1.0, 0.3, 0.9);
      else if (site == 3u) site_color = float3(1.0, 0.8, 0.2);
      else if (site == 4u) site_color = float3(0.2, 0.9, 0.9);
      value = site_color * (0.25 + 0.75 * saturate(guide.x)) * saturate(guide.z);
    } else if (view == 13u) {
      uint source_w = 0u;
      uint source_h = 0u;
      g_wrv_refl_trace.GetDimensions(source_w, source_h);
      if (source_w != 0u) {
        value = g_wrv_refl_trace.Load(int3(WrvDebugSourceTexel(p, uint2(width, height), uint2(source_w, source_h)), 0)).rgb;
      }
    } else if (view == 14u) {
      const float4 final_value = g_wrv_refl_final.Load(int3(p, 0));
      value = final_value.rgb * saturate(final_value.a);
    } else if (view == 17u) {
      // The water target follows the water SSR layer, which can be smaller than the screen, so the texel is rescaled.
      uint source_w = 0u;
      uint source_h = 0u;
      g_wrv_water.GetDimensions(source_w, source_h);
      if (source_w != 0u) {
        const float4 water_value =
            g_wrv_water.Load(int3(WrvDebugSourceTexel(p, uint2(width, height), uint2(source_w, source_h)), 0));
        value = water_value.rgb * saturate(water_value.a);
      }
    } else if (view == 18u) {
      // Reflection Cache: one world-cache lookup per guide-covered pixel, the colour the lookup sampled and whether it
      // matched. Magenta marks a covered pixel that took no cached colour (no match, or the ray did not run); black is
      // outside the guide entirely.
      if (g_wrv_refl_guide.Load(int3(p, 0)).z > 0.0) {
        uint source_w = 0u;
        uint source_h = 0u;
        g_wrv_refl_cache.GetDimensions(source_w, source_h);
        const float4 cache =
            source_w != 0u
                ? g_wrv_refl_cache.Load(int3(WrvDebugSourceTexel(p, uint2(width, height), uint2(source_w, source_h)), 0))
                : float4(0.0, 0.0, 0.0, 0.0);
        value = cache.a > 0.0 ? cache.rgb : float3(1.0, 0.0, 1.0);
      }
    } else {
      uint source_w = 0u;
      uint source_h = 0u;
      g_wrv_refl_source.GetDimensions(source_w, source_h);
      const float4 source =
          source_w != 0u
              ? g_wrv_refl_source.Load(int3(WrvDebugSourceTexel(p, uint2(width, height), uint2(source_w, source_h)), 0))
              : float4(0.0, 0.0, 0.0, 0.0);
      if (view == 15u) {
        value = source.xxx;
      } else if (g_wrv_refl_guide.Load(int3(p, 0)).z > 0.0) {
        // Reflection Source: red screen-space, green probe hit, blue world cache (whose weight is how much of that hit
        // took the cached colour), black vanilla (no guide coverage).
        value = float3(source.x >= 0.5 ? 1.0 : 0.0, source.y > 0.02 ? 1.0 : 0.0, saturate(source.z));
      }
    }
    const float3 debug_color = WrvDebugCondition(value, view);
    g_wrv_debug[p] = float4(max(debug_color, 0.0), 1.0);
    return;
  }

  // M3.23 view 21 reads the same source split: SSR-covered pixels are grey, and the rest is coloured by the probe's
  // colour-aware result code stored in its w. M3.24e: the code and its palette come from the shared mapping in
  // wrv_reflection_common.hlsli, which the water trace's Water Source view paints too. Outside the guide stays black, as
  // in the source view.
  if (view == 21u) {
    uint source_w = 0u;
    uint source_h = 0u;
    g_wrv_refl_source.GetDimensions(source_w, source_h);
    const float4 source =
        source_w != 0u
            ? g_wrv_refl_source.Load(int3(WrvDebugSourceTexel(p, uint2(width, height), uint2(source_w, source_h)), 0))
            : float4(0.0, 0.0, 0.0, 0.0);
    float3 value = 0.0;
    if (g_wrv_refl_guide.Load(int3(p, 0)).z > 0.0) {
      value = source.x >= 0.5 ? float3(0.5, 0.5, 0.5) : WrvReflectionSourceColour((uint)round(source.w * 6.0));
    }
    const float3 debug_color = WrvDebugCondition(value, view);
    g_wrv_debug[p] = float4(max(debug_color, 0.0), 1.0);
    return;
  }

  // M4.2d view 25 shows the traced forward reflection targets directly: glass where valid, else the opaque character
  // target, else the empty colour.
  if (view == 25u) {
    const float4 glass = g_wrv_frr_glass.Load(int3(p, 0));
    const float4 ch = g_wrv_frr_char.Load(int3(p, 0));
    const float3 value = glass.a > 0.5 ? glass.rgb : (ch.a > 0.5 ? ch.rgb : float3(0.02, 0.02, 0.04));
    const float3 debug_color = WrvDebugCondition(value, view);
    g_wrv_debug[p] = float4(max(debug_color, 0.0), 1.0);
    return;
  }

  const float depth = g_depth.Load(int3(p, 0)).x;
  const bool sky = (wrv_pass_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  const float2 ndc = float2((float)p.x * 2.0 / (float)width - 1.0, 1.0 - (float)p.y * 2.0 / (float)height);

  // A real view ray is unprojected for every pixel, including sky: the sky ray uses the far plane, which points in the
  // direction of that pixel no matter how the game encodes an infinite background. Every debug view therefore marches
  // the same direction the camera looks.
  const float ray_z = sky ? ((wrv_pass_flags.y != 0u) ? 0.001f : 0.999f) : depth;
  const float4 ray_h = mul(float4(ndc, ray_z, 1.0), viewProjInv_g);
  const bool ray_valid = abs(ray_h.w) > 1e-6;
  const float3 ray_point = ray_valid ? ray_h.xyz / ray_h.w : wrv_camera_pos.xyz;
  const float3 view_dir = ray_valid ? normalize(ray_point - wrv_camera_pos.xyz) : float3(0.0, 0.0, -1.0);
  const float3 world = sky ? (wrv_camera_pos.xyz + view_dir) : ray_point;

  // M3.22 views 19..20 read the front reflection probe: Coverage compares each pixel's own world point against it,
  // green for a captured match and teal for a texel a seed wrote, both shaded by facing, and Panorama shows the whole cube
  // as an equirectangular image in world axes. M3.23b view 22 is the same panorama showing the colour cube where the
  // screen has seen a texel. With no valid front probe all three are magenta. The upper bound keeps view 21 out of this
  // block, which has already painted its own result above.
  if (view >= 19u && view < 23u) {
    const uint resolution = (uint)round(wrv_probe_params.y);
    const float range = wrv_probe_params.x;
    float3 probe_color = float3(1.0, 0.0, 1.0);
    if (wrv_probe_front_centre.w >= 0.5 && resolution != 0u) {
      if (view == 19u) {
        if (sky) {
          probe_color = 0.0;
        } else {
          const float3 offset = world - wrv_probe_front_centre.xyz;
          const float pixel_distance = length(offset);
          uint face = 0u;
          uint2 texel = uint2(0u, 0u);
          WrvProbeTexelFromDirection(offset, resolution, face, texel);
          const uint word = g_wrv_probe_front.Load(int4((int2)texel, (int)face, 0));
          probe_color = float3(0.0, 0.15, 1.0);
          if (pixel_distance <= range && word != kWrvProbeEmpty) {
            const float probe_distance = WrvProbeDistance(word, range);
            const float tolerance = max(0.05, probe_distance * 0.01);
            if (abs(probe_distance - pixel_distance) <= tolerance) {
              // Green, shaded by how squarely the captured surface faces the probe centre. A texel a seed wrote rather
              // than a capture is teal, with the same shade, so seeded and captured surfaces are told apart.
              const float facing = saturate(dot(WrvProbeDecodeNormal(word), -offset / max(pixel_distance, 1e-4)));
              const float3 matching_color =
                  (word & kWrvProbeSeedFlag) != 0u ? float3(0.1, 0.8, 0.8) : float3(0.15, 1.0, 0.15);
              probe_color = matching_color * (0.35 + 0.65 * facing);
            } else if (probe_distance < pixel_distance) {
              probe_color = float3(1.0, 0.15, 0.1);
            } else {
              probe_color = float3(1.0, 0.85, 0.1);
            }
          }
        }
      } else {
        const float2 uv = (float2(p) + 0.5) / float2((float)width, (float)height);
        uint face = 0u;
        uint2 texel = uint2(0u, 0u);
        WrvProbeTexelFromDirection(WrvProbePanoramaDirection(uv), resolution, face, texel);
        const uint word = g_wrv_probe_front.Load(int4((int2)texel, (int)face, 0));
        // View 20's texel: the captured normal shaded by distance. View 22 shows that at a quarter brightness where the
        // colour cube holds geometry the screen never wrote, and the stored colour wherever it has. M3.24d: the stored
        // colour is premultiplied and its alpha is the coverage confidence, so the view un-premultiplies it.
        float3 depth_color = 0.0;
        if (word != kWrvProbeEmpty) {
          depth_color = (WrvProbeDecodeNormal(word) * 0.5 + 0.5)
              * (1.0 - 0.7 * saturate(WrvProbeDistance(word, range) / max(range, 1e-4)));
        }
        if (view == 20u) {
          if (word != kWrvProbeEmpty) {
            probe_color = depth_color;
          }
        } else if (word != kWrvProbeEmpty) {
          const float4 stored = g_wrv_probe_colour.Load(int4((int2)texel, (int)face, 0));
          probe_color = stored.a > 0.0 ? stored.rgb / stored.a : depth_color * 0.25;
        }
      }
    }
    const float3 probe_debug = WrvDebugCondition(probe_color, view);
    g_wrv_debug[p] = float4(max(probe_debug, 0.0), 1.0);
    return;
  }

  uint cascade = 0u;
  int3 window = int3(0, 0, 0);
  const bool inside = !sky && WrvSelectCascade(world, cascade, window);

  float3 color = 0.0;
  if (view != kWrvViewRaymarch) {
    // Views 1-5 read one voxel: a sky pixel or a point outside every cascade has no voxel to show, so it stays dark
    // instead of aliasing the clipmap centre.
    if (inside) {
      const uint3 stacked = WrvStackedFromWindow(window, cascade);
      const uint packed_albedo = g_wrv_albedo_tier[stacked];
      const uint tier = WrvTier(packed_albedo);
      const float3 normal = WrvUnpackNormal24(g_wrv_normal[stacked] & 0x00FFFFFFu);
      switch (view) {
        case 1u:
          color = WrvUnpackRgb8(WrvPackedAlbedo(packed_albedo)) * (tier != 0u ? 1.0 : 0.05);
          break;
        case 2u:
          color = tier != 0u ? normal * 0.5 + 0.5 : float3(0.0, 0.0, 0.0);
          break;
        case 3u:
          color = tier != 0u ? WrvCascadeColor(cascade) : float3(0.02, 0.02, 0.02);
          break;
        case 4u:
          color = WrvDirectionalRadiance(stacked, normal);
          break;
        default: {
          const float distance = length(world - wrv_camera_pos.xyz);
          const uint mip = min((uint)(distance / max(wrv_cascade_voxel_size[cascade].x * 8.0, 1e-3)),
                               WRV_ANISO_MIP_COUNT - 1u);
          color = WrvAnisoSample(cascade, WrvLocalVoxel(world, cascade), normal, mip);
          break;
        }
      }
    }
  } else {
    // March the view ray through whichever cascade currently contains the sample, with the step taken from that
    // cascade's voxel size, so the far cascades are reached without oversampling the near one. Sky rays march the full
    // clipmap reach; surface rays stop one voxel past the visible surface.
    float3 accumulated = 0.0;
    float transmittance = 1.0;
    const uint last_cascade = max(1u, wrv_grid_dim.w) - 1u;
    const float max_reach = length((float3)wrv_grid_dim.xyz * wrv_cascade_voxel_size[last_cascade].xyz * 0.5);
    float march_end = max_reach;
    if (!sky) {
      const float surface_offset = inside ? wrv_cascade_voxel_size[cascade].x * 0.5 : 0.0;
      march_end = min(length(world - wrv_camera_pos.xyz) + surface_offset, max_reach);
    }
    float travel = wrv_cascade_voxel_size[0].x * 0.75;
    [loop]
    for (uint step = 0u; step < 96u; ++step) {
      uint probe_cascade = 0u;
      int3 probe_window = int3(0, 0, 0);
      if (!WrvSelectCascade(wrv_camera_pos.xyz + view_dir * travel, probe_cascade, probe_window)) break;
      const uint3 probe_stacked = WrvStackedFromWindow(probe_window, probe_cascade);
      // Emission is weighted by the coverage the step adds, so a thick surface integrates to 1.0 x L instead of summing
      // every occupied step's radiance into a white blowout. Empty steps contribute nothing and skip six face loads.
      const float step_opacity = WrvTier(g_wrv_albedo_tier[probe_stacked]) != 0u ? 1.0 : 0.0;
      const float step_alpha = step_opacity * 0.35;
      if (step_alpha > 0.0) {
        accumulated += transmittance * step_alpha * WrvDirectionalRadiance(probe_stacked, -view_dir);
        transmittance *= (1.0 - step_alpha);
      }
      if (transmittance < 0.05) break;
      travel += wrv_cascade_voxel_size[probe_cascade].x * 0.75;
      if (travel >= march_end) break;
    }
    color = accumulated;
  }

  color = WrvDebugCondition(color, view);
  WrvCompass(p, view, color);
  g_wrv_debug[p] = float4(max(color, 0.0), 1.0);
}
