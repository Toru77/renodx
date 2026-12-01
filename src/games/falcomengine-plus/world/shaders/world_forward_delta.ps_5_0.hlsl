// world_forward_delta.ps_5_0.hlsl - A74 M4: RT0 += PT replay - cube replay where FRR_char is valid (additive blend, RGB only).
Texture2D<float4> cube_replay : register(t0);
Texture2D<float4> pt_replay : register(t1);
Texture2D<float4> forward_reflection : register(t2);
float4 main(float4 position : SV_Position) : SV_Target {
  const int3 pixel = int3(position.xy, 0);
  if (!(forward_reflection.Load(pixel).a > 0.0)) discard;
  const float3 delta = pt_replay.Load(pixel).rgb - cube_replay.Load(pixel).rgb;
  if (any(isnan(delta)) || any(isinf(delta))) discard;
  return float4(delta, 0.0);
}
