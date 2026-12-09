// Frame Generation proxy pass-through: no tonemap, no encoding change.
Texture2D<float4> source : register(t0);
SamplerState source_sampler : register(s0);

float4 main(float4 position : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET {
  return source.Sample(source_sampler, uv);
}
