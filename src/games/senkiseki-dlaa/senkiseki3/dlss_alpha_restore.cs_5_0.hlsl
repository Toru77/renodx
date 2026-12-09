// ── DLSS alpha restore ──
// DLSS resolves RGB only; its output alpha is not the game's scene alpha. The
// game's bloom chain reads the scene alpha as its glow mask, so composing the
// resolved RGB with the scene alpha keeps bloom and lamp glow alive when the
// DLSS output replaces the scene.
// Inputs:  t0 = NGX output (resolved RGB), t1 = DLSS input color (scene alpha)
// Output:  u0 = composed texture, copied back over the NGX output
// Push constants (b0): x=width, y=height
// SPDX-License-Identifier: MIT

Texture2D<float4> g_dlss : register(t0);
Texture2D<float4> g_scene : register(t1);
RWTexture2D<float4> g_out : register(u0);

cbuffer cb : register(b0) {
  float4 params;  // x=width, y=height
};

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const uint2 pix = id.xy;
  const uint2 size = uint2((uint)params.x, (uint)params.y);
  if (pix.x >= size.x || pix.y >= size.y) return;

  g_out[pix] = float4(g_dlss.Load(int3(pix, 0)).rgb, g_scene.Load(int3(pix, 0)).a);
}
