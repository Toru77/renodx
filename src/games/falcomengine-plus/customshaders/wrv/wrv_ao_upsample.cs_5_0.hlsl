// wrv_ao_upsample.cs_5_0.hlsl - WRV macro AO + sky visibility upsample.
//
// Builds the shared SVGF upsample for the WRV AO consumer: the half-res AO + sky pair is reconstructed to the depth
// size as r16g16_float and stays neutral (1, 1) wherever the shared shader has no proven surface (sky, no valid tap,
// dynamic resolution). AO_SKY also skips the Rec.709 saturation tweak, which only applies to radiance.
#define SVGF_UPSAMPLE_AO_SKY
#include "../../world/shaders/world_svgf_upsample.cs_5_0.hlsl"
