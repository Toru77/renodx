// wrv_probe_calibrate_apply.cs_5_0.hlsl - WRV reflection probe direct-lit auto-calibration apply.
//
// Reads the 64-byte two-bucket accumulator written by wrv_probe_calibrate_accum (t0) and the front probe depth/normal
// cube (t1). Ceilings (normal.y < -0.4) use Bucket 1 (offsets 32..60) when ceil_count >= 32 with gain clamped to
// [0.6, 3.0] and 0.85 RGB chroma blend; walls/floor (or ceilings without enough samples) use Bucket 0 (offsets 0..28)
// when wall_count >= 64 with gain clamped to [0.6, 2.2] and 0.65 RGB chroma blend. Scales every raw direct-lit texel
// (0 < a <= 0.60) in the front probe colour cube (u0) once, leaving alpha and carried-over screen-lit texels intact.

#include "wrv_common.hlsli"
#include "wrv_reflection_probe.hlsli"

ByteAddressBuffer g_calib_accum : register(t0);
Texture2DArray<uint> g_probe_depth : register(t1);
RWTexture2DArray<float4> g_probe_colour : register(u0);

static const float kWrvCalibScale = 256.0;
static const uint kWrvCalibWallMinSamples = 64u;
static const uint kWrvCalibCeilMinSamples = 32u;
static const float kWrvCalibCeilingNormalY = -0.4;

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  const uint resolution = (uint)round(wrv_probe_params.y);
  if (resolution == 0u || tid.x >= resolution || tid.y >= resolution || tid.z >= kWrvProbeFaceCount) return;

  const uint word = g_probe_depth.Load(int4((int2)tid.xy, (int)tid.z, 0));
  if (word == kWrvProbeEmpty) return;

  const float4 stored = g_probe_colour.Load(int3((int2)tid.xy, (int)tid.z));
  // Only calibrate raw direct-lit texels (capture writes 0.25 or 0.50); leave carried-over screen-lit texels intact.
  if (stored.a <= 0.0 || stored.a > 0.60) return;

  const float3 normal = WrvProbeDecodeNormal(word);
  const uint ceil_count = g_calib_accum.Load(44u);
  const uint wall_count = g_calib_accum.Load(12u);

  const bool use_ceiling = (normal.y < kWrvCalibCeilingNormalY) && (ceil_count >= kWrvCalibCeilMinSamples);
  const uint count = use_ceiling ? ceil_count : wall_count;
  const uint min_samples = use_ceiling ? kWrvCalibCeilMinSamples : kWrvCalibWallMinSamples;
  if (count < min_samples) return;

  const uint base = use_ceiling ? 32u : 0u;
  const float min_gain = 0.6;
  const float max_gain = use_ceiling ? 3.0 : 2.2;
  const float chroma_blend = use_ceiling ? 0.85 : 0.65;

  const float inv_count = 1.0 / ((float)count * kWrvCalibScale);
  const float3 avg_screen =
      float3(g_calib_accum.Load(base + 0u), g_calib_accum.Load(base + 4u), g_calib_accum.Load(base + 8u)) * inv_count;
  const float3 avg_direct = max(
      float3(g_calib_accum.Load(base + 16u), g_calib_accum.Load(base + 20u), g_calib_accum.Load(base + 24u))
          * inv_count,
      0.005);
  const float luma_screen = dot(avg_screen, float3(0.2126, 0.7152, 0.0722));
  const float luma_direct = max(dot(avg_direct, float3(0.2126, 0.7152, 0.0722)), 0.005);
  const float luma_gain = clamp(luma_screen / luma_direct, min_gain, max_gain);
  const float3 rgb_gain = clamp(avg_screen / avg_direct, min_gain, max_gain);
  const float3 gain = lerp(luma_gain.xxx, rgb_gain, chroma_blend);

  const float3 residual = max(avg_screen - avg_direct * gain, 0.0);
  const float3 ambient_offset = min(residual, min(avg_screen * 0.65, 0.15));
  const float3 calibrated = WrvClampFp16(max(stored.rgb * gain + ambient_offset * stored.a, 0.0));
  if (!all(isfinite(calibrated))) return;
  g_probe_colour[uint3(tid.xy, tid.z)] = float4(calibrated, stored.a);
}
