#ifndef WRV_REFL_FILL_HLSLI
#define WRV_REFL_FILL_HLSLI

// WRV M3.24h reflection hole-fill tap shared by the surface and water apply passes.
//
// The fill pyramid holds premultiplied coverage (`rgb * weight`, `weight`). Walking from level 1 upward and taking the
// first level whose bilinear tap carries coverage returns the coverage-weighted colour around a hole texel and that
// level's coverage; no level with coverage returns false so the caller keeps its Miss Fallback.
bool WrvFillTap(Texture2D<float4> fill, SamplerState s, float2 uv, out float3 colour, out float coverage)
{
  colour = 0.0;
  coverage = 0.0;
  uint fill_w = 0u;
  uint fill_h = 0u;
  uint fill_levels = 0u;
  fill.GetDimensions(0u, fill_w, fill_h, fill_levels);
  for (uint level = 1u; level < fill_levels; ++level) {
    const float4 tap = fill.SampleLevel(s, uv, (float)level);
    if (tap.a <= 0.01) continue;
    colour = tap.rgb / tap.a;
    coverage = tap.a;
    return true;
  }
  return false;
}

#endif  // WRV_REFL_FILL_HLSLI
