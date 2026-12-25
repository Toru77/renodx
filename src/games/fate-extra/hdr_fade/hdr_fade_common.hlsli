#ifndef SRC_GAMES_FATE_EXTRA_HDR_FADE_COMMON_HLSLI_
#define SRC_GAMES_FATE_EXTRA_HDR_FADE_COMMON_HLSLI_

#include "../../../shaders/color.hlsl"

static const float FADE_WHITE_NITS = 100.f;

float3 SdrFadeColorToNits(float3 sdr_color) {
  const float3 bt709 = renodx::color::srgb::DecodeSafe(max(sdr_color, 0.f));
  return renodx::color::bt2020::from::BT709(bt709) * FADE_WHITE_NITS;
}

float3 BlendPqWithSdrFade(float3 pq_scene, float3 sdr_fade_color, float fade_amount) {
  if (fade_amount <= 0.f) {
    return max(0.f, pq_scene);
  }
  const float3 scene_nits = renodx::color::pq::DecodeSafe(max(pq_scene, 0.f), 1.f);
  const float3 fade_nits = SdrFadeColorToNits(sdr_fade_color);
  return renodx::color::pq::EncodeSafe(lerp(scene_nits, fade_nits, saturate(fade_amount)), 1.f);
}

#endif  // SRC_GAMES_FATE_EXTRA_HDR_FADE_COMMON_HLSLI_
