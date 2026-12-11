// WRV M2.7c character ambient replace: the character colour the bounce is added to is already lit, so the game's probe
// ambient cannot be removed on its own. Estimate its share from the two terms FalcomExtCharPointShadow already receives
// (lightProbe_g[0] and the sun / chrShadowColor blend) and return the factor that colour keeps.
// Included by the Kai and Sora 1st / 2nd lighting shaders after shared.h (shader_injection_data).
#ifndef WRV_CHARACTER_HLSLI
#define WRV_CHARACTER_HLSLI

// probe: game probe ambient (lightProbe_g[0].xyz). sun: the same shader's sun term. coverage: t51.a, the share of the
// hemisphere the GI trace hit. Returns 1 - replace * coverage * ambient share, so 1 leaves the colour untouched.
float WrvCharacterAmbientKeep(float3 probe, float3 sun, float coverage) {
  const float3 wrvLuma = float3(0.2126, 0.7152, 0.0722);
  const float probeLuma = dot(max(probe, 0.0), wrvLuma);
  const float sunLuma = dot(max(sun, 0.0), wrvLuma);
  const float ambientShare = probeLuma / max(probeLuma + sunLuma, 1e-4);
  return 1.0 - saturate(shader_injection_data.wrv_char_ambient_replace * saturate(coverage) * ambientShare);
}

#endif
