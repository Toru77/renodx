// wrv_probe_capture.ps_5_0.hlsl - WRV M3.22 reflection probe capture.
//
// WrvProbeShadowGS / WrvProbeCameraGS rasterize one face of the target probe per instance, with the clip position built
// from the face basis so hardware clipping removes everything behind the face and everything outside its frustum. This
// shader keeps the nearest surface per texel: it measures the radial distance from the probe centre, drops anything past
// the capture range and folds the distance and the triangle's oriented normal into one word, which InterlockedMin stores.
// The bound RTV has RenderTargetWriteMask 0 and only exists so D3D11 never rasterizes into a null render target.
//
// Inputs: the GS attributes (face, world position, normal), u0 the target probe's six faces, b9 WrvProbe (range, resolution
// and the target probe the GS/PS write to).

#include "wrv_reflection_probe.hlsli"

// The UAV sits at u1: a pixel shader's u0 shares the register namespace with its render-target output.
RWTexture2DArray<uint> g_wrv_probe : register(u1);

cbuffer WrvProbe : register(b9)
{
  float4 wrv_probe_front_centre;  // xyz cube centre, w = 1 when the front probe is valid
  float4 wrv_probe_back_centre;   // xyz cube centre, w = 1 when the back probe is valid
  float4 wrv_probe_params;        // x range (m), y resolution, z target probe (0 front, 1 back)
};

struct WrvProbeOutput
{
  float4 position : SV_Position;
  nointerpolation uint face : TEXCOORD0;
  float3 world : TEXCOORD1;
  float3 normal : TEXCOORD2;
};

void main(WrvProbeOutput input, out float4 dummy : SV_Target0)
{
  dummy = float4(0.0, 0.0, 0.0, 0.0);

  const uint resolution = (uint)round(wrv_probe_params.y);
  const float range = wrv_probe_params.x;
  const int2 pixel = (int2)floor(input.position.xy);
  if (resolution == 0u || pixel.x < 0 || pixel.y < 0 || pixel.x >= (int)resolution || pixel.y >= (int)resolution) {
    return;
  }
  if (input.face >= kWrvProbeFaceCount) return;

  const float4 centre = wrv_probe_params.z >= 0.5 ? wrv_probe_back_centre : wrv_probe_front_centre;
  const float distance = length(input.world - centre.xyz);
  if (!(distance <= range)) discard;

  InterlockedMin(g_wrv_probe[uint3((uint2)pixel, input.face)], WrvProbePack(distance, range, input.normal));
}
