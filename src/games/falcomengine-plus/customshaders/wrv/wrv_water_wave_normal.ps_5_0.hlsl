// wrv_water_wave_normal.ps_5_0.hlsl - WRV M3.24p Kai water wave normal reissue.
//
// Reissues Kai's half-res forward water Pass 1 draws with the game's own vertex shader and input assembly, so the
// procedural 3D value-noise wave normal that Pass 1 computes and discards into the flat geometric G-buffer normal is
// captured pixel-locked into the half-res WRV texture wrv_water_trace reads at t6. The constants are the game's own
// cb_scene (b0) and cb_local (b5); the inputs are the exact prefix of every Kai forward water vertex shader's outputs,
// and the wave math matches the forward water shaders verbatim.
//
// Output: o0 = float4(world wave normal, 1.0).

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float gameTime_g : packoffset(c26.w);
}

cbuffer cb_local : register(b5)
{
  float waveFreq_g : packoffset(c5.z);
  float waveScale_g : packoffset(c5.w);
  float2 waveVelocity_g : packoffset(c6);
  float waveVerticalNoiseSpeed_g : packoffset(c8.z);
  float waveAttnDistance_g : packoffset(c9.z);
  float waveAttnLimit_g : packoffset(c9.w);
}

float ValueNoise3D(float3 p)
{
  const float3 i = floor(p);
  const float3 f = frac(p);
  const float3 u = f * f * (3.0 - 2.0 * f);
  const float3 k = float3(12.9898005, 78.2330017, 56.7869987);
  const float c000 = frac(sin(dot(i + float3(0.0, 0.0, 0.0), k)) * 43758.5469);
  const float c100 = frac(sin(dot(i + float3(1.0, 0.0, 0.0), k)) * 43758.5469);
  const float c010 = frac(sin(dot(i + float3(0.0, 1.0, 0.0), k)) * 43758.5469);
  const float c110 = frac(sin(dot(i + float3(1.0, 1.0, 0.0), k)) * 43758.5469);
  const float c001 = frac(sin(dot(i + float3(0.0, 0.0, 1.0), k)) * 43758.5469);
  const float c101 = frac(sin(dot(i + float3(1.0, 0.0, 1.0), k)) * 43758.5469);
  const float c011 = frac(sin(dot(i + float3(0.0, 1.0, 1.0), k)) * 43758.5469);
  const float c111 = frac(sin(dot(i + float3(1.0, 1.0, 1.0), k)) * 43758.5469);
  const float x00 = lerp(c000, c100, u.x);
  const float x10 = lerp(c010, c110, u.x);
  const float x01 = lerp(c001, c101, u.x);
  const float x11 = lerp(c011, c111, u.x);
  return lerp(lerp(x00, x10, u.y), lerp(x01, x11, u.y), u.z);
}

float FalcomWaveFbm(float3 p)
{
  float sum = 0.5 * ValueNoise3D(p);
  p = float3(dot(p.yz, float2(-0.8, -0.6)), dot(p, float3(0.8, 0.36, -0.48)),
             dot(p, float3(0.6, -0.48, 0.64))) * 2.02;
  sum += 0.25 * ValueNoise3D(p);
  p = float3(dot(p.yz, float2(-0.8, -0.6)), dot(p, float3(0.8, 0.36, -0.48)),
             dot(p, float3(0.6, -0.48, 0.64))) * 2.03;
  sum += 0.125 * ValueNoise3D(p);
  return sum;
}

void main(float4 v0 : SV_Position0, float3 v1 : NORMAL0, float3 v2 : TANGENT0, float3 v3 : BINORMAL0,
          float4 v4 : TEXCOORD0, float4 v5 : TEXCOORD1, out float4 o0 : SV_Target0)
{
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float dist = length(camera - v4.xyz);
  const float attn = (waveAttnDistance_g > 0.0)
      ? (1.0 - min(1.0 - waveAttnLimit_g, dist / waveAttnDistance_g))
      : 1.0;
  const float3 base = float3((waveVelocity_g * gameTime_g + v5.xy) * waveFreq_g,
                             gameTime_g * waveVerticalNoiseSpeed_g * waveFreq_g)
      + v4.xyz * waveFreq_g * 0.01;
  const float s = waveScale_g * attn;
  const float hx = FalcomWaveFbm(base + float3(s, 0.0, 0.0)) - FalcomWaveFbm(base + float3(-s, 0.0, 0.0));
  const float hy = FalcomWaveFbm(base + float3(0.0, s, 0.0)) - FalcomWaveFbm(base + float3(0.0, -s, 0.0));
  const float3 tn = normalize(float3(hx, hy, 1.0));
  const float3 n1 = length(v1) > 1e-6 ? normalize(v1) : float3(0.0, 1.0, 0.0);
  const float3 n2 = length(v2) > 1e-6 ? normalize(v2) : float3(0.0, 1.0, 0.0);
  const float3 n3 = length(v3) > 1e-6 ? normalize(v3) : float3(0.0, 1.0, 0.0);
  const float3 world_n = normalize(tn.x * n2 + tn.y * n3 + tn.z * n1);
  o0 = float4(world_n, 1.0);
}
