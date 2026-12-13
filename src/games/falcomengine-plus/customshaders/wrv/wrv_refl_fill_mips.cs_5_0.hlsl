// wrv_refl_fill_mips.cs_5_0.hlsl - WRV M3.24g probe thick-hit hole fill, pyramid levels.
//
// One thread per destination texel of one mip. Every coarser level is the plain 2x2 box average of the level above, so the
// chain stays premultiplied and the apply pass reads a coverage-weighted colour at any level. Sizes come from
// GetDimensions, so the pass needs no constants and the backend only rebinds the pair between levels.
//
// This stays separate from the probe colour cube's array version (wrv_probe_colour_mips) because one shader cannot declare
// both a Texture2D and a Texture2DArray source and target, and reading the 2D pyramid through array views would make every
// level a six-slice dispatch for one slice of data.
//
// Inputs: t0 the source mip's SRV. Outputs: u0 the destination mip's UAV.

Texture2D<float4> g_source : register(t0);
RWTexture2D<float4> g_target : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  uint target_w = 0u;
  uint target_h = 0u;
  g_target.GetDimensions(target_w, target_h);
  if (tid.x >= target_w || tid.y >= target_h) return;
  uint source_w = 0u;
  uint source_h = 0u;
  g_source.GetDimensions(source_w, source_h);
  const int2 last = int2((int)max(source_w, 1u) - 1, (int)max(source_h, 1u) - 1);
  float4 sum = 0.0;
  [unroll]
  for (uint y = 0u; y < 2u; ++y) {
    [unroll]
    for (uint x = 0u; x < 2u; ++x) {
      sum += g_source.Load(int3(clamp(int2(tid.xy) * 2 + int2((int)x, (int)y), int2(0, 0), last), 0));
    }
  }
  g_target[tid.xy] = sum * 0.25;
}
