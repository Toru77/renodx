// wrv_probe_colour_mips.cs_5_0.hlsl - WRV M3.24a probe colour mip chain.
//
// One thread per destination texel of one mip, for all six faces. The probe colour cube stores premultiplied colour: rgb 0
// and alpha 0 where the screen never saw the texel, and rgb colour * alpha with alpha the coverage confidence the screen
// pass ramps up over a few frames once it sees one (M3.24d). A plain 2x2 box average of the level above therefore keeps the
// chain premultiplied, and the lookup's division by alpha at a positive LOD is the coverage-weighted colour of that
// footprint, which is what makes a rough probe reflection blur like the screen-space hit it replaces.
//
// Inputs: t0 the source mip's SRV. Outputs: u0 the destination mip's UAV. Both sizes come from GetDimensions, so the pass
// needs no constants and the backend only rebinds the pair between levels.

Texture2DArray<float4> g_source : register(t0);
RWTexture2DArray<float4> g_target : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  uint target_w = 0u;
  uint target_h = 0u;
  uint target_faces = 0u;
  g_target.GetDimensions(target_w, target_h, target_faces);
  if (tid.x >= target_w || tid.y >= target_h || tid.z >= target_faces) return;
  uint source_w = 0u;
  uint source_h = 0u;
  uint source_faces = 0u;
  g_source.GetDimensions(source_w, source_h, source_faces);
  const int2 last = int2((int)max(source_w, 1u) - 1, (int)max(source_h, 1u) - 1);
  float4 sum = 0.0;
  [unroll]
  for (uint y = 0u; y < 2u; ++y) {
    [unroll]
    for (uint x = 0u; x < 2u; ++x) {
      sum += g_source.Load(int4(clamp(int2(tid.xy) * 2 + int2((int)x, (int)y), int2(0, 0), last), (int)tid.z, 0));
    }
  }
  g_target[uint3(tid.xy, tid.z)] = sum * 0.25;
}
