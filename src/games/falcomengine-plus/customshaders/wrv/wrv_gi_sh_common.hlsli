// wrv_gi_sh_common.hlsli - WRV M2.2 Order-1 spherical-harmonics GI downscaling helpers.
//
// Shared by wrv_gi_dn_downsample, wrv_gi_sh_trace, wrv_gi_sh_upsample and wrv_gi_sh_eval. It carries the b10 WrvSh
// constant buffer, the exact Order-1 SH basis and render-target packing from David Matos's "Global Illumination
// Downscaling", the packed linear-depth + octahedral-normal codec, the deterministic stratified hemisphere sequence and
// the shared 9-tap Gaussian depth-and-normal-aware upsample kernel.
//
// The octahedral codec is WRV-owned (WrvOctEncode / WrvOctDecode) rather than the shared world_rt_denoise.hlsli one: that
// variant multiplies by HLSL sign(), and sign(0.0) == 0.0, so a -Z normal with a zero X or Y component loses its -Z lobe.
// Here it maps (0, 0, -1) to (0, 0) and back to +Z, a 180 degree flip on every axis-aligned -Z surface, and tilts every
// other -Z wall by 45-90 degrees; the trace then offsets its cone origin into the wall along that wrong normal.
//
// CPU mirror of the cbuffer: WrvShCb in wrv_types.hpp. Keep every row in lockstep.

#ifndef WRV_GI_SH_COMMON_HLSLI
#define WRV_GI_SH_COMMON_HLSLI

// The temporal pass declares its own b10 cbuffer (WrvGiShTemporal), so it includes this file with the guard defined to
// reuse the SH packing and octahedral codec without a duplicate register binding.
#ifndef WRV_GI_SH_NO_CBUFFER
cbuffer WrvSh : register(b10)
{
  uint4 sh_dims;       // x dst_w, y dst_h, z src_w, w src_h
  uint4 sh_flags;      // x flag bits, y cone count, z step count, w frame index (IS-FAST)
  float4 sh_trace;     // x cone tan_half, y max march distance (m), z origin normal bias (voxels), w deringing
  float4 sh_upscale;   // x normal power, y depth epsilon, z 1/256 depth normalisation, w sky fallback strength
  // M2.8b sky lighting: strength, replace, saturation and the occlusion power that opens each cone toward the sky.
  float4 sh_sky;
};
#endif  // WRV_GI_SH_NO_CBUFFER

// Mirrors the kWrvShFlag* bits in wrv_types.hpp.
static const uint WRV_SH_FLAG_LUMA_L1 = 1u << 0u;
static const uint WRV_SH_FLAG_DOWNSAMPLE_SHIFT = 1u;
static const uint WRV_SH_FLAG_DOWNSAMPLE_MASK = 0x6u;
static const uint WRV_SH_FLAG_PAPER_RAW = 1u << 3u;
static const uint WRV_SH_FLAG_DEPTH_INVERTED = 1u << 4u;
static const uint WRV_SH_FLAG_DOWNSAMPLE_FROM_GBUF = 1u << 5u;
static const uint WRV_SH_FLAG_ISFAST_NOISE = 1u << 6u;
// The trace writes the cosine-weighted mean of the openness it used into u4 while the Sky Light debug view is selected.
static const uint WRV_SH_FLAG_SKY_OPEN_VIEW = 1u << 7u;

static const float WRV_SH_PI = 3.14159265358979323846;

// ---------------------------------------------------------------- Order-1 SH basis (Matos, exact constants)

static const float kShY00 = 0.282094791773878;
static const float kShY1 = 0.48860251190292;

float WrvShBasis0()
{
  return kShY00;
}

float WrvShBasis1(float3 dir)
{
  return kShY1 * dir.y;
}

float WrvShBasis2(float3 dir)
{
  return kShY1 * dir.z;
}

float WrvShBasis3(float3 dir)
{
  return kShY1 * dir.x;
}

// ---------------------------------------------------------------- SH pack / unpack

// The four Order-1 coefficients: one isotropic L0 lobe and three directional L1 lobes.
struct WrvShL1
{
  float3 l0;
  float3 l1x;
  float3 l1y;
  float3 l1z;
};

// Rec.709 luma weights from the article's Luma L1 packing.
float WrvShLuma(float3 color)
{
  return dot(color, float3(0.2126, 0.7152, 0.0722));
}

// Color L1: three RGBA16F targets, swizzled exactly as in the article's packing table.
void WrvShPackColorL1(WrvShL1 sh, out float4 sha, out float4 shb, out float4 shc)
{
  sha = float4(sh.l0, sh.l1x.r);
  shb = float4(sh.l1x.g, sh.l1x.b, sh.l1y.r, sh.l1y.g);
  shc = float4(sh.l1y.b, sh.l1z.r, sh.l1z.g, sh.l1z.b);
}

void WrvShUnpackColorL1(float4 sha, float4 shb, float4 shc, out WrvShL1 sh)
{
  sh.l0 = sha.rgb;
  sh.l1x = float3(sha.a, shb.r, shb.g);
  sh.l1y = float3(shb.b, shb.a, shc.r);
  sh.l1z = float3(shc.g, shc.b, shc.a);
}

// Luma L1: one RGBA16F target with the full L0 colour plus L1X luma, and one RG16F target with L1Y/L1Z luma.
void WrvShPackLumaL1(WrvShL1 sh, out float4 sha, out float2 shb)
{
  sha = float4(sh.l0, WrvShLuma(sh.l1x));
  shb = float2(WrvShLuma(sh.l1y), WrvShLuma(sh.l1z));
}

// `.b`/`.a` of the Luma SHB target do not exist; the read returns 0/1 and is never consumed.
void WrvShUnpackLumaL1(float4 sha, float2 shb, out float3 l0_rgb, out float3 l1_luma)
{
  l0_rgb = sha.rgb;
  l1_luma = float3(sha.a, shb.x, shb.y);
}

// ---------------------------------------------------------------- packed Depth + Normal

// Octahedral codec with a sign that never returns zero: the -Z fold's `1 - abs(...)` term is only correct when the
// dominant axis keeps its sign, and HLSL sign(0.0) == 0.0 would erase it on axis-aligned -Z surfaces.
float2 WrvOctSignNotZero(float2 v)
{
  return float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

float2 WrvOctEncode(float3 n)
{
  n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
  return n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * WrvOctSignNotZero(n.xy);
}

float3 WrvOctDecode(float2 e)
{
  float3 v = float3(e.xy, 1.0 - abs(e.x) - abs(e.y));
  if (v.z < 0.0) v.xy = (1.0 - abs(v.yx)) * WrvOctSignNotZero(v.xy);
  return normalize(v);
}

// Hemispherical octahedral layout of the upper hemisphere (dir.y >= 0, y is up), rotated 45 degrees so the hemisphere
// fills the whole square: no corner texel falls outside the hemisphere, so the whole capture carries sky directions and
// the equator is not over-weighted. Capture and resolve both use this decode on the same grid.
float2 WrvHemiOctEncode(float3 dir)
{
  dir = normalize(dir);
  const float2 p = dir.xz / max(abs(dir.x) + abs(dir.y) + abs(dir.z), 1e-6);
  return float2(p.x + p.y, p.x - p.y);
}

float3 WrvHemiOctDecode(float2 e)
{
  const float2 p = float2(e.x + e.y, e.x - e.y) * 0.5;
  return normalize(float3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y));
}

// `dn_pyramid` texel: .r = linear view distance / 256, .g = geometry validity, .ba = octahedral world normal. The
// normal is always unpacked to a float3 before any filter touches it, so octahedral coordinates are never averaged
// across the fold seam.
float4 WrvShPackDepthNormal(float z_norm, float valid, float3 normal)
{
  return float4(z_norm, valid, WrvOctEncode(normal));
}

float3 WrvShUnpackNormal(float4 dn)
{
  return WrvOctDecode(dn.ba);
}

// ---------------------------------------------------------------- linear depth reconstruction

// World position from a screen UV and the game's (reversed or forward) depth, then the camera-relative distance the
// pyramid stores. The 1/256 normalisation keeps FP16's ULP below 12.5 cm out to 256 m.
float3 WrvShWorldFromDepth(float2 uv, float depth, float4x4 view_proj_inv)
{
  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), view_proj_inv);
  return world_h.xyz / max(world_h.w, 1e-6);
}

// The FP16 ceiling is 65504; an unclamped near-zero reversed-Z depth can push the distance to +Inf, and Inf - Inf in the
// upsample plan's depth stop turns into NaN. 65000 leaves the pack a finite value that still reads as "very far".
// Callers must pass this frame's viewInv_g translation, never a CPU readback: the world position came from the same
// draw's viewProjInv_g, and mixing the two snapshots shifts every trace origin by the camera delta of a fast pan.
float WrvShLinearDepthNorm(float3 world, float3 camera_pos, float depth_norm_inv)
{
  return min(length(world - camera_pos) * depth_norm_inv, 65000.0);
}

// ---------------------------------------------------------------- deterministic hemisphere sampling

// Duff 2017 branchless orthonormal basis (Building an Orthonormal Basis, Revisited).
void WrvShBuildTangentBasis(float3 normal, out float3 tangent, out float3 bitangent)
{
  const float sign = normal.z >= 0.0 ? 1.0 : -1.0;
  const float a = -1.0 / (sign + normal.z);
  const float b = normal.x * normal.y * a;
  tangent = float3(1.0 + sign * normal.x * normal.x * a, sign * b, -sign * normal.x);
  bitangent = float3(b, sign + normal.y * normal.y * a, -normal.y);
}

// Stratified cosine-hemisphere direction `index` of `count`. With `noise = (0.5, 0)` it is fully deterministic: the
// cosine layer is (i + 0.5) / count, whose discrete mean is exactly 0.5 for every count, and the azimuth comes from the
// Hammersley Van der Corput radical inverse. With the IS-FAST volume, `.r` shifts the layer and `.g` shifts the azimuth;
// the layer is clamped so no cone runs along the surface.
float3 WrvShHammersleyHemisphere(uint index, uint count, float3 normal, float2 noise)
{
  const float n = float(max(count, 1u));
  const float cos_theta = max((float(index) + noise.x) / n, 0.25 / n);
  const float sin_theta = sqrt(max(0.0, 1.0 - cos_theta * cos_theta));
  const float phi =
      2.0 * WRV_SH_PI * frac(float(reversebits(index)) * 2.3283064365386963e-10 + noise.y);
  float3 tangent;
  float3 bitangent;
  WrvShBuildTangentBasis(normal, tangent, bitangent);
  return tangent * (sin_theta * cos(phi)) + bitangent * (sin_theta * sin(phi)) + normal * cos_theta;
}

// ---------------------------------------------------------------- shared 9-tap upsample kernel

// Article kernel: 4 * exp2(-dot(delta, delta)) reproduces the exact (1,2,1; 2,4,2; 1,2,1) sub-texel centred weights,
//  rcp(abs(dH - dL) + eps) is the depth stop, and pow(saturate(dot(nH, nL)), power) is the normal stop (the 4.0 power
//  is the article's 4-multiply fast path). Invalid low-res taps are skipped; `best` is the strongest surviving tap and,
//  when every weight is zero, the valid tap closest in depth. The taps and weights are returned through out arrays
//  because fxc cannot write a struct-member array through a dynamic index.
void WrvShBuildUpsamplePlan(float2 dst_px, int2 dst_dims, int2 src_dims, float depth_high, float3 normal_high,
                            Texture2D<float4> dn_low, float normal_power, float depth_epsilon, out int2 taps[9],
                            out float weights[9], out int best)
{
  const float2 lp = (dst_px + 0.5) * (float2(src_dims) / float2(max(dst_dims, int2(1, 1)))) - 0.5;
  const int2 center = (int2)floor(lp + 0.5);
  const int2 source_max = max(src_dims, int2(1, 1)) - 1;
  float best_weight = -1.0;
  int nearest = 0;
  float nearest_delta = 1e30;
  best = 0;
  [unroll]
  for (int tap = 0; tap < 9; ++tap)
  {
    const int2 q = clamp(center + int2(tap % 3 - 1, tap / 3 - 1), int2(0, 0), source_max);
    const float4 dn = dn_low.Load(int3(q, 0));
    taps[tap] = q;
    weights[tap] = 0.0;
    if (dn.g < 0.5) continue;
    const float2 delta = float2(q) - lp;
    const float depth_delta = abs(depth_high - dn.r);
    if (depth_delta < nearest_delta) {
      nearest_delta = depth_delta;
      nearest = tap;
    }
    const float spatial = 4.0 * exp2(-dot(delta, delta));
    const float depth_weight = spatial * rcp(depth_delta + max(depth_epsilon, 1e-6));
    const float nd = saturate(dot(normal_high, WrvOctDecode(dn.ba)));
    float normal_weight;
    if (abs(normal_power - 4.0) < 1e-3) {
      const float n2 = nd * nd;
      normal_weight = n2 * n2;
    } else {
      normal_weight = pow(nd, normal_power);
    }
    weights[tap] = depth_weight * normal_weight;
    if (weights[tap] > best_weight) {
      best_weight = weights[tap];
      best = tap;
    }
  }
  if (best_weight <= 1e-6) best = nearest;
}

#endif  // WRV_GI_SH_COMMON_HLSLI
