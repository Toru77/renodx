#ifndef SRC_GAMES_FATE_EXTRA_HDR_FADE_COMMON_HLSLI_
#define SRC_GAMES_FATE_EXTRA_HDR_FADE_COMMON_HLSLI_

#include "../../../shaders/color.hlsl"

static const float FADE_WHITE_NITS = 100.f;

float3 SdrFadeColorToPq(float3 sdr_color) {
  const float3 bt709 = renodx::color::srgb::DecodeSafe(max(sdr_color, 0.f));
  const float3 bt2020_nits = renodx::color::bt2020::from::BT709(bt709) * FADE_WHITE_NITS;
  return renodx::color::pq::EncodeSafe(bt2020_nits, 1.f);
}

float3 BlendPqWithSdrFade(float3 pq_scene, float3 sdr_fade_color, float fade_amount) {
  if (fade_amount <= 0.f) {
    return max(0.f, pq_scene);
  }
  return max(0.f, lerp(pq_scene, SdrFadeColorToPq(sdr_fade_color), fade_amount));
}

#endif  // SRC_GAMES_FATE_EXTRA_HDR_FADE_COMMON_HLSLI_
