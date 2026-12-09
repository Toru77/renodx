// ── DOF depth stabilization ──
// The game's DOF blend derives its sharp/blurred lerp factor from the depth
// buffer. DLAA jitters the projection every frame, so those silhouettes move
// and the factor flips between sharp and blurred. Filter the depth along the
// velocity field and feed the filtered depth to that blend instead.
// Inputs:  t0 = live depth, t1 = velocity (prev - cur, pixels), t2 = history
// Output:  u0 = stabilized depth
// Push constants (b0): x=width, y=height, z=history_weight, w=reset
// SPDX-License-Identifier: MIT

Texture2D<float> g_depth : register(t0);
Texture2D<float2> g_velocity : register(t1);
Texture2D<float> g_history : register(t2);
RWTexture2D<float> g_out : register(u0);
SamplerState g_linear_clamp : register(s0);

cbuffer cb : register(b0) {
  float4 params;  // x=width, y=height, z=history_weight, w=reset
};

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const uint2 pix = id.xy;
  const uint2 size = uint2((uint)params.x, (uint)params.y);
  if (pix.x >= size.x || pix.y >= size.y) return;

  const float d = g_depth.Load(int3(pix, 0));

  // Clamp the reprojected history to the local depth range so stale history
  // cannot smear across a depth discontinuity.
  float mn = d;
  float mx = d;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      const int2 p = clamp(int2(pix) + int2(x, y), int2(0, 0), int2(size) - 1);
      const float s = g_depth.Load(int3(p, 0));
      mn = min(mn, s);
      mx = max(mx, s);
    }
  }

  const float2 vel = g_velocity.Load(int3(pix, 0));
  // 100000 is the velocity compute's "no history" sentinel (effect mask or
  // failed depth reprojection).
  bool invalid = params.w > 0.5 || any(abs(vel) >= 10000.0);
  const float2 uv = (float2(pix) + 0.5 + vel) / float2(size);
  invalid = invalid || any(uv < 0.0) || any(uv > 1.0);

  const float history = g_history.SampleLevel(g_linear_clamp, uv, 0);
  g_out[pix] = invalid ? d : lerp(d, clamp(history, mn, mx), params.z);
}
