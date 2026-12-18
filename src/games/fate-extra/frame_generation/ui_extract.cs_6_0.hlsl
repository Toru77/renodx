// Ported from marat569/renodx src/games/ue-extended/common.hlsli (ApplyGammaCorrection)
// and swapchainproxy/swap_chain_proxy_pixel_shader.ps_5_x.hlsl.
#include "../../../shaders/colorcorrect.hlsl"

cbuffer EncodeParameters : register(b0) {
  uint encode_mode;
  uint tone_map_type;
  float peak_nits;
  float diffuse_nits;
  float graphics_white_nits;
  uint gamma_correction;
  uint working_space;
  uint tone_map_scaling;
};

Texture2D<float4> hudless_capture : register(t0);
Texture2D<float4> final_capture : register(t1);
RWTexture2D<float4> hudless_output : register(u0);
RWTexture2D<float4> ui_color_alpha_output : register(u1);

float3 ApplyGammaCorrection(float3 color) {
  if (gamma_correction == 0u) return color;

  if (working_space == 0u || tone_map_type == 0u) {
    return renodx::color::correct::GammaSafe(color);
  }

  if (tone_map_scaling == 1u) {
    const float3 white = renodx::color::lms::from::BT709(float3(1.f, 1.f, 1.f));
    const float3 lms = renodx::color::lms::from::BT709(color) / white;
    return renodx::color::bt709::from::LMS(renodx::color::correct::GammaSafe(lms) * white);
  }

  const float blue_correction = 0.6f;
  const float r_scale = lerp(1.f, 0.9387864139f, blue_correction);
  const float g_scale = lerp(1.f, 0.8308209395f, blue_correction);
  const float3 ap1 = renodx::color::ap1::from::BT709(color);
  const float3 corrected = float3(
      lerp(ap1.b, ap1.r, r_scale),
      lerp(ap1.b, ap1.g, g_scale),
      ap1.b);
  const float3 gamma_corrected = renodx::color::correct::GammaSafe(corrected);
  return renodx::color::bt709::from::AP1(float3(
      lerp(gamma_corrected.b, gamma_corrected.r, rcp(r_scale)),
      lerp(gamma_corrected.b, gamma_corrected.g, rcp(g_scale)),
      gamma_corrected.b));
}

float3 Encode(float3 color) {
  if (encode_mode == 0u) return color;

  color = renodx::math::ZeroNaN(color);
  color = renodx::color::srgb::DecodeSafe(color);
  color = ApplyGammaCorrection(color);
  color *= graphics_white_nits;

  const float clamp_nits = tone_map_type != 0u ? peak_nits : diffuse_nits;
  if (encode_mode == 1u) {
    color = renodx::color::bt2020::from::BT709(color);
    color = min(color, clamp_nits);
    color = renodx::color::pq::EncodeSafe(color, 1.f);
  } else {
    color = min(color, clamp_nits) / 80.f;
  }
  return color;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  uint width, height;
  ui_color_alpha_output.GetDimensions(width, height);
  if (any(dispatch_id.xy >= uint2(width, height))) return;

  const float4 hudless = hudless_capture.Load(int3(dispatch_id.xy, 0));
  const float4 final = final_capture.Load(int3(dispatch_id.xy, 0));
  hudless_output[dispatch_id.xy] = float4(Encode(hudless.rgb), 1.f);
  ui_color_alpha_output[dispatch_id.xy] = any(abs(final.rgb - hudless.rgb) > (1.f / 512.f))
                                              ? float4(Encode(final.rgb), 1.f)
                                              : float4(0.f, 0.f, 0.f, 0.f);
}
