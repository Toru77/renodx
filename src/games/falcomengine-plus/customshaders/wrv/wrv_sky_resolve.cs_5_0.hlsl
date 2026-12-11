// wrv_sky_resolve.cs_5_0.hlsl - WRV M2.8b sky lighting resolve.
//
// Blends the sixteen by sixteen capture into the single hemispherical-octahedral map the GI trace reads. Each of its 256
// texels sums the whole capture with a narrow cosine lobe plus a small constant, so a texel that only carries confidence
// still contributes, and writes the weighted mean colour and the global confidence. Saturation is applied in the trace so
// that it also covers the environment-cube fallback.
//
// Inputs: t0 the current capture (rgb sky colour, a confidence). Output: u0 the resolved sky, a = global confidence.

#define WRV_GI_SH_NO_CBUFFER
#include "wrv_gi_sh_common.hlsli"

Texture2D<float4> g_capture : register(t0);
RWTexture2D<float4> g_resolved : register(u0);

static const uint kWrvSkySize = 16u;
// Mean confidence at which the resolved sky counts as fully known; the capture adds 0.1 per sighting, so this is about
// one third of a sighting on every texel.
static const float kWrvSkyConfidence = 0.03;

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  if (tp.x >= kWrvSkySize || tp.y >= kWrvSkySize) return;
  const float3 direction = WrvHemiOctDecode(((float2(tp) + 0.5) / (float)kWrvSkySize) * 2.0 - 1.0);
  float3 sum_rgb = 0.0;
  float sum_weight = 0.0;
  float sum_confidence = 0.0;
  [loop]
  for (uint y = 0u; y < kWrvSkySize; ++y) {
    [loop]
    for (uint x = 0u; x < kWrvSkySize; ++x) {
      const float4 capture = g_capture.Load(int3(int2(x, y), 0));
      const float3 capture_dir = WrvHemiOctDecode(((float2(x, y) + 0.5) / (float)kWrvSkySize) * 2.0 - 1.0);
      const float weight = capture.a * (pow(saturate(dot(direction, capture_dir)), 8.0) + 0.001);
      sum_rgb += capture.rgb * weight;
      sum_weight += weight;
      sum_confidence += capture.a;
    }
  }
  const float3 rgb = sum_weight > 1e-6 ? max(sum_rgb / sum_weight, 0.0) : float3(0.0, 0.0, 0.0);
  g_resolved[tp] =
      float4(rgb, smoothstep(0.0, kWrvSkyConfidence, sum_confidence / (float)(kWrvSkySize * kWrvSkySize)));
}
