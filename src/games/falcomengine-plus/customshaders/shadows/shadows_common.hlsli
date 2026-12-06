#ifndef SRC_GAMES_FALCOMENGINE_PLUS_SHADOWS_SHADOWS_COMMON_HLSLI_
#define SRC_GAMES_FALCOMENGINE_PLUS_SHADOWS_SHADOWS_COMMON_HLSLI_

// ── falcomengine-plus screen-space shadow passes — shared core ──
//
// The contact compute pass (contact_shadows.cs_5_0.hlsl) consumes this, and the lighting pixel shaders include it again
// to run the same contact march per local light. Everything here is therefore
// free of stage-specific assumptions: no compute-only intrinsics, no
// pixel-only intrinsics, and no globals of its own -- every entry point takes
// the textures, samplers and parameters it needs.
//
// The scene constant buffer subset below is deliberately the MINIMUM both
// consumers need. Its packoffsets are identical in every Falcom title this mod
// supports (Sora 1st, Sora 2nd, Kai, Kyoto Xanadu, Daybreak 2), which is why
// there is no per-game #ifdef here -- unlike prevViewProj_g / sceneTime_g /
// resolutionScaling_g, which all differ and which nothing in this file reads.
// Anything added to that cbuffer must be re-verified against all five shaders
// before it is relied on.

// User settings via push constants at b13 (shared.h).
#include "../../shared.h"

// Falcom MRT world-normal decode, shared with the GTVBAO passes.
#include "../../include/mrt_normal.hlsli"

// ── Game's scene constant buffer (b0) ──
// Must match the register layout of the game's own lighting shader. See the
// table in src/games/AGENTS.md before changing any packoffset here.
//
// Declared ONLY for translation units that do not already have it. The lighting
// pixel shaders include this file to reuse the march and the strength blend, and
// they each declare their own cb_scene from the game's real layout -- a second
// declaration of the same register in one translation unit is a hard HLSL error,
// not a redefinition the compiler folds. The compute passes have no such
// declaration, so they define RENODX_SHADOWS_DECLARE_CB_SCENE before including
// this file. Every member used below (proj_g, viewProj_g, lightDirection_g) is
// declared at the same offset in all five games' lighting shaders, so either
// declaration satisfies the helpers.
#if defined(RENODX_SHADOWS_DECLARE_CB_SCENE)
cbuffer cb_scene : register(b0)
{
  float4x4 view_g          : packoffset(c0);
  float4x4 viewInv_g       : packoffset(c4);
  float4x4 proj_g          : packoffset(c8);
  float4x4 projInv_g       : packoffset(c12);
  float4x4 viewProj_g      : packoffset(c16);
  float4x4 viewProjInv_g   : packoffset(c20);
  float2 vpSize_g          : packoffset(c24);
  float2 invVPSize_g       : packoffset(c24.z);
  float3 lightColor_g      : packoffset(c25);
  float3 lightDirection_g  : packoffset(c26);
};
#endif

// ── Direction TOWARD the main light ──
//
// lightDirection_g is the direction the light TRAVELS, i.e. from the light toward
// the scene. Everything that needs "which way is the light" must negate it. Three
// independent confirmations in the engine's own code:
//
//   games/sora1st/lighting/lighting_0xFDAAF80E:811  dot(N, -lightDirection_g.xyz)
//   games/sora2nd/lighting/lighting_0xCA3D8596:859  dot(N, -lightDirection_g.xyz)
//   games/kai/lighting/lighting_0x430ED091:263-272
//     GetMainLightDirectionViewToLight(), whose comment reads "lightDirection_g
//     points from the light to the scene; invert to get direction TO light" and
//     which returns -light_dir_view * rsqrt(len2).
//
// This is a named function rather than a bare negation at each call site because
// the sun pass got it wrong: contact marched AWAY from the light, which reported
// occlusion when looking one way and none when looking the other. The local-light
// path never had the bug because it derives the direction from lightPos - worldPos,
// where the sign is fixed by the definition of the subtraction.
//
// Returns a zero vector when there is no light this frame; callers must treat that
// as "no light", not as a direction.
float3 FalcomDirectionToLight()
{
  return -FalcomSafeNormalize3(lightDirection_g, float3(0.0, 0.0, 0.0));
}

// ── Device depth -> linear eye depth ──
// The engine renders reversed-Z, so a single formula covers both conventions:
// the handedness is entirely in proj_g, and the sign guard below normalises it.
// mul = -proj[3][2], add = proj[2][2], linear = mul / (add - deviceZ).
// This is the same pair gtvbao_common.hlsl (BuildGTAOConstants) and
// customshaders/dyncube/dyncube_common.hlsli (DynCubeGetDepthUnpackConsts) derive; they
// cannot include this file because gtvbao declares its own b13 block.
float2 FalcomDepthUnpackConsts()
{
  const float mul_c = -proj_g[3][2];
  float add_c = proj_g[2][2];
  if (mul_c * add_c < 0.0) add_c = -add_c;
  return float2(mul_c, add_c);
}

// Returns a huge finite value for sky rather than inf/NaN, so every downstream
// comparison and lerp stays well defined without a per-call guard.
float FalcomLinearDepth(float deviceZ, float2 unpack)
{
  const float denom = unpack.y - deviceZ;
  const float z = (abs(denom) > 1e-8) ? (unpack.x / denom) : 0.0;
  if (!isfinite(z) || z <= 0.0) return 1.0e9;
  return z;
}

// ── IS-FAST blue noise ──
// One spatio-temporal lookup, in [0,1). The volume is 128x128x32 RG8_UNORM
// (fast_noise_ea.dds); the modulo is done here because the descriptor is bound
// to a point-CLAMP sampler, unlike the wrap sampler the pixel path uses.
//
// The temporal slice is frame_index % 32 so consecutive frames walk the volume
// and the game's TAA averages the jitter away. The spatial scale lets a user
// make the dither finer or coarser than one texel per pixel, and the temporal
// speed lets them freeze it (0) when TAA is off and the noise would otherwise
// crawl.
//
// The texture and sampler are parameters rather than globals so this works from
// both the compute passes and the lighting pixel shaders, which bind different
// volumes and samplers.
//
// volumeLoaded is the "is there a real volume here" flag. When it is 0 the
// function returns the fixed midpoint 0.5 rather than sampling: there is
// deliberately no IGN fallback, so a caller that ignores this flag and samples
// anyway would read an unbound 2D stand-in as a 3D texture.
float FalcomSampleISFAST(Texture3D<float2> volume, SamplerState noiseSampler,
                         uint2 pixel, uint frame, float volumeSize,
                         float temporalSlices, float spatialScale,
                         float temporalSpeed, float seedOffset,
                         float volumeLoaded)
{
  if (volumeLoaded < 0.5f) return 0.5f;
  const float3 uvw = float3(
      (float)(pixel.x % (uint)volumeSize) / volumeSize,
      (float)(pixel.y % (uint)volumeSize) / volumeSize,
      (float)((frame + (uint)seedOffset) % (uint)temporalSlices) / temporalSlices);
  return volume.SampleLevel(noiseSampler,
                            float3(uvw.xy * spatialScale, uvw.z * temporalSpeed), 0).x;
}

// ── Screen-Space Contact Shadows, clip space ──
// Marches from a surface point toward the light, testing the reconstructed
// scene depth at each step. The whole march stays in the space the depth buffer
// is already in, so the per-step work is one texture fetch, two divides and a compare --
// no world-to-screen projection and no position reconstruction inside the loop,
// which is what makes this affordable at full resolution.
//
// The march counts how much of the ray falls inside the thickness band, and scales
// that coverage into a shadow term. Jittering the starting offset by the IS-FAST
// value breaks the visible stepping that a fixed step produces; without a temporal
// resolve that trade would be a loss, so the consumer is expected to run under TAA.
//
// ── why coverage, and why a scale ──
//
// The previous form asked a yes/no question: "did ANY sample land inside the band?"
// and returned a hard 0.0 on the first one. If the band covers a fraction f of the
// ray, an N-sample lattice intersects it with probability 1-(1-f)^N, so the answer
// saturates towards yes as N rises. Measured at f=0.12: 0.49 of shadowed pixels at
// N=4, 0.96 at N=8, 1.00 at N=16. Two consequences, both reported from play. At low
// N roughly half the pixels that should be shadowed are missed and WHICH half changes
// every frame, which reads as noise. At high N every pixel with even a sliver of
// overlap goes fully black, so the contact region visibly grows simply because the
// sample count was raised. Both are artifacts of the combiner, not of the geometry.
//
// Counting the fraction removes the yes/no decision entirely: the result is a
// continuous function of f, and f is a property of the pixel that does not depend on
// N. Measured at f=0.12, the mean term is 0.458 / 0.452 / 0.451 / 0.451 for
// N=4/8/16/32 -- flat -- while the old form ran 0.458 / 0.903 / 0.969 / 0.984, i.e. it
// saturated almost everything to solid black.
//
// The coverage is then multiplied by `responseScale`. That factor is not arbitrary:
// 4 is the sample count whose average response the pass is being asked to reproduce.
// It gives the invariant term(N=4, scale=4) == the old binary test exactly, because
// 1 - saturate(4*hits/4) is 1 - saturate(hits), which is 0 or 1 precisely as before.
// So Sample Count becomes purely a quality/noise control and Response Scale purely a
// strength control, instead of one slider setting all three of noise, width and
// darkness. Measured at N=32, f=0.145: scale 3 gives a term of 0.597, 4 gives 0.463,
// 5 gives 0.329.
//
// The `inside` test is deliberately a hard 0/1 and NOT a penetration ramp. The band
// does two jobs -- nearness (the assumed occluder thickness) and validity (rejecting
// samples whose screen position has drifted out of register with the depth they are
// compared against, which can otherwise read a surface arbitrarily nearer than the
// ray point and register as full occlusion). A ramp softens the second job and
// measured out as "the average kills the shadows", because it also halves the weight
// of every legitimate hit. Keeping the test binary leaves the validity filter exactly
// as strict as it has always been.
//
// Note the early-out on leaving the screen under-counts coverage, since the remaining
// samples never contribute. That is the conservative direction and was already the
// documented behaviour of this loop: a ray that leaves the screen loses shadow rather
// than gaining it.
//
// `clipStart`/`clipEnd` are the ray's world endpoints already projected by the
// caller, which is also where the normal bias is applied: the biased point is
// part of the caller's world position (it also feeds NdotL and any local-light
// reuse), and threading it through separately would mean two subtly different
// notions of "the surface point".
//
// `unpack` comes from FalcomDepthUnpackConsts. The world-space ray length is
// deliberately NOT a parameter: in clip space the step size follows from the two
// endpoints, so passing it would only create a second thing to keep consistent.
//
// `depthUvScale` exists because the games disagree about what space the depth
// buffer's own UVs live in. The compute pass and all four lighting shaders sample
// the same buffer unscaled, because the shadow targets are already sized to it.
// The character and SSAO passes sample the game's own depth binding as
// resolutionScaling_g.xy * uv, i.e. the depth buffer is at render resolution while
// the interpolants are not. Marching with the wrong one tests the ray against the
// wrong texels, so the caller states its convention and the default keeps every
// existing call site byte-identical. Pass resolutionScaling_g.xy from the
// character/SSAO passes, nothing from the compute and lighting paths.
//
// The depth texture is taken as Texture2D<float4>. The element type is irrelevant
// (only .x is read) but the games disagree on it -- Kai declares depthTexture as
// Texture2D<float> at t3, Sora and Kyoto declare Texture2D<float4> at t4 -- and
// fxc will not accept a template here, so one concrete type has to win. The
// consumer declares its OWN depth binding for the shadow path (t36) rather than
// reusing the game's, which is what makes a single type possible without editing
// a register the game owns. The host pushes the same SRV to both.
float FalcomContactShadowMarch(float4 clipStart, float4 clipEnd, float2 unpack,
                               Texture2D<float4> depthTex, SamplerState depthSampler,
                               float thickness, float bias,
                               float sampleCount, float jitter, float responseScale,
                               float2 depthUvScale = float2(1.0, 1.0))
{
  if (sampleCount < 1.0) return 1.0;
  const float invSamples = rcp(sampleCount);

  // Clip space is linear in world space, so a ray whose end crosses the camera plane is cut with a lerp
  // where w reaches kMinClipW; dividing by w <= 0 would mirror the end point through the camera.
  const float kMinClipW = 1e-3;
  if (clipStart.w <= kMinClipW) return 1.0;
  if (clipEnd.w < kMinClipW) {
    clipEnd = lerp(clipStart, clipEnd, (clipStart.w - kMinClipW) / (clipStart.w - clipEnd.w));
  }

  const float3 ndcStart = clipStart.xyz / clipStart.w;
  const float3 ndcEnd = clipEnd.xyz / clipEnd.w;
  if (!isfinite(ndcStart.z) || !isfinite(ndcEnd.z)) return 1.0;

  // Device Z is affine in screen space (a linear function of 1/w); linear depth is not. Stepping linear
  // depth alongside the screen-space uv puts every interior sample deeper than the ray really is, which
  // reads as occlusion on any surface the ray grazes. Step device Z and linearise per sample.
  // Jitter advances the first step by a fraction of the step size, so the whole ray is offset.
  float rayDeviceZ = ndcStart.z + (ndcEnd.z - ndcStart.z) * jitter * invSamples;
  const float rayDeviceStep = (ndcEnd.z - ndcStart.z) * invSamples;

  // The engine's clip Y is inverted relative to the D3D UV convention, so the
  // y scale is negative. Every Falcom shader in this repo uses this exact form.
  const float2 uvScale = float2(0.5, -0.5);
  const float2 uvStep = (ndcEnd.xy - ndcStart.xy) * (invSamples * uvScale);
  float2 uv = mad(ndcStart.xy, uvScale, 0.5) + uvStep * jitter;

  float hits = 0.0;

  [loop]
  for (int i = 0; i < (int)sampleCount; i++) {
    // Break rather than clamp: past the screen edge there is no depth data, and
    // a clamped fetch would test against the frame's border geometry instead.
    if (any(uv < 0.0) || any(uv > 1.0)) break;

    const float sceneDepth = FalcomLinearDepth(
        depthTex.SampleLevel(depthSampler, uv * depthUvScale, 0).x, unpack);
    const float penetration = FalcomLinearDepth(rayDeviceZ, unpack) - sceneDepth;
    hits += (penetration > bias && penetration < thickness) ? 1.0 : 0.0;

    rayDeviceZ += rayDeviceStep;
    uv += uvStep;
  }

  return 1.0 - saturate(hits * invSamples * responseScale);
}

// ── Character shadow axis: rayMarchShadowDir_g is PRE-SCALED ──
//
// cb_local2's rayMarchShadowDir_g is not a unit direction. The engine uses it
// directly as `dir * (0.0005 + 0.0015 * |dot(N, camAxis)|)` across 10 steps
// (games/kai/charlighting/char_0x445A1838:220-225, and the same block in both Sora SSAO
// passes), so the effective world-space march length is an engine constant scaled by
// a view-angle term. The custom character pass therefore has to NORMALISE it and take
// its own length from a user setting, or every "Ray Length" value would be multiplied
// by a constant nobody can read and cannot be tuned.
//
// `camAxis` there is viewInv_g._m20/_m21/_m22, the camera's own Z axis in world
// space -- NOT a right vector. The three rows of viewInv are the camera basis in world
// space, and this one is the third; the same convention is what makes
// viewInv_g._m30..32 the camera POSITION, which FalcomCameraWorldPosition relies on.
//
// It is also the axis the engine calls camera-facing, and that is the whole point of
// reusing it: the custom camera pass has to keep producing the same family of shadow,
// only better resolved. Picking a different axis here would silently turn the camera
// pass into a second sun pass.
//
// Returns a zero vector when the engine did not supply a direction; callers must
// treat that as "no march" rather than as a direction.
float3 FalcomCameraFacingAxis(float3 rayMarchShadowDir)
{
  return FalcomSafeNormalize3(rayMarchShadowDir, float3(0.0, 0.0, 0.0));
}

// ── Custom character camera pass: diagnostic view ──
//
// Renders the camera march's internals as a colour for the "Camera Debug View"
// setting.
//
// A function rather than an inline block for two reasons. Three passes need it --
// the Kai character pass and both Sora SSAO passes -- so one definition is the only
// way the three cannot disagree about what a view means. And each of those passes
// has more than one exit (the Sora pair shortcut out early when GTVBAO is on), so a
// view reachable from only one exit would look like a broken setting whenever the
// other was active, which is exactly when someone is diagnosing.
//
// Returns false when the view is off, in which case the caller must leave its own
// output alone. `valid` is 0 when the march never ran for a reason -- no engine
// axis, no usable MRT normal, a degenerate clip w -- and reports magenta, because
// "did nothing" and "correctly found no occlusion" otherwise both render light.
bool FalcomCharCamDebugView(float rawTerm, float axisLength, float valid,
                            int view, float responseScale, out float3 colour)
{
  colour = float3(0.0, 0.0, 0.0);
  if (view <= 0) return false;
  if (valid < 0.5f) {
    colour = float3(1.0, 0.0, 1.0);
    return true;
  }
  if (view == 1) {
    colour = rawTerm;
    return true;
  }
  if (view == 2) {
    // Hit fraction. The marcher returns 1 - saturate(coverage * responseScale), so
    // dividing the dark fraction back out recovers the coverage the samples actually
    // agreed on, which is the quantity Sample Count controls.
    colour = saturate((1.0f - rawTerm) / max(responseScale, 1e-3f)).xxx;
    return true;
  }
  // view == 3: |rayMarchShadowDir_g|, the engine constant the Ray Length default has
  // to be measured against, on a log scale because nothing in the engine pins its
  // magnitude. The same symbol is used as a UNIT direction by Daybreak 2's 39-step
  // character march (multipliers 0.002..0.078, which only read as world distances if
  // it is ~1) and as a PRE-SCALED vector by the Sora/Kai 10-step march (whose 9 steps
  // of 0.0005..0.002 only give a sane silhouette reach if it is also ~1, but would
  // give 0.02 if it were 0.002). A linear greyscale cannot show a four-decade spread,
  // and guessing wrong here is what a wrong Ray Length default is.
  //
  // The scale is log2 over the range [1e-4, 2] mapped to [0, 1], so the two hypotheses
  // are readable straight off the screen: about 0.00 means 0.002, 0.34 means 0.02,
  // 0.67 means 0.2, 0.90 means 1.0, and 1.00 means 2.0 or more.
  colour = saturate((log2(max(axisLength, 1e-4f)) + 9.0f) * 0.1f).xxx;
  return true;
}

// ── Output channel layout ──
// Both passes write an rgba8_unorm target. RGBA8_UNORM is in the D3D11.0
// guaranteed UAV type-write set (R8_UNORM is not -- it only joins that set at
// feature level 11_1, so it cannot be relied on here), and the spare channels
// buy a self-diagnosis the console cannot give us.
//
//   .x  the term itself: 1 = lit, 0 = fully occluded. The only channel read in
//       the normal path.
//   .y  WHY the term is what it is. A march that finds nothing and a march that
//       never ran produce the same .x, and from outside the shader they are
//       indistinguishable -- which is exactly the trap this layout exists to
//       remove. See the decode in FalcomApplyShadowTerms.
//   .z  the linearised scene depth.
//   .w  1 whenever the pass ran at all. 0 means the target was never written,
//       which points at resource creation rather than at the algorithm.

// Contact .y codes. kContactDiagMarched must stay 0 so a healthy frame is the
// default state rather than something the shader has to opt into.
#define kContactDiagMarched      0u  // the march ran to completion
#define kContactDiagNoNormal     1u  // MRT0 decoded to a zero vector
#define kContactDiagBadProjection 2u // viewProj_g produced a degenerate clip w
#define kContactDiagSky          3u  // linear depth beyond the sky cutoff
#define kContactDiagBadDepth     4u  // device depth or the unpack consts are not finite
#define kContactDiagNoLightDir  5u  // lightDirection_g was zero-length (no sun this frame)
#define kContactDiagNoLocalKind  6u  // local pass: the pixel's material path has no local lamp kind on (nothing marched)
#define kContactDiagNoCandidates 7u  // local pass: no local light candidate survived (e.g. all covered by cube shadows or zero weight)

// ── Per-pixel strength selection ──
// The two techniques share this because the environment/character split is a
// tuning decision, not a per-technique one, and every consumer (five lighting
// shaders plus the two character passes) needs the identical blend. The passes
// themselves emit the raw term; deciding how much of it applies to this pixel
// happens where the character mask is already decoded, which is the only place
// that can decode it correctly per game.
//
// The passes emit rawTerm = 1 for lit and 0 for fully occluded, so the dark
// fraction is (1 - rawTerm). The multiplier returned here is therefore built from
// that dark fraction, and max_darkening CAPS how dark a shadowed pixel may get:
// 1 permits fully black, 0 removes the effect.
//
// Note the sign: blending the raw term directly (lerp(1, rawTerm, s)) would make
// a fully lit pixel return 1 but an occluded one return 1 - s, i.e. a weak
// shadow, and blending 1 - rawTerm*maxDarkening returns 0 for a lit pixel, which
// renders the whole frame black. Both were tried; only the form below is right.
float FalcomShadowStrength(float rawTerm, float strength, bool isCharacter,
                           float envStrength, float charStrength, float maxDarkening)
{
  const float w = isCharacter ? charStrength : envStrength;
  const float s = saturate(strength) * saturate(w);
  // 1 - rawTerm is 0 for a lit pixel, so the multiplier below is exactly 1.0 there
  // and can never brighten anything.
  const float darkening = (1.0 - saturate(rawTerm)) * saturate(maxDarkening);
  return 1.0 - darkening * s;
}

// ── Sun-contact range gate ──
//
// Contact shadows are a sun technique, so they must only darken light the sun
// actually delivered. There are two distinct reasons a pixel must be skipped, and
// they are not the same test:
//
//   1. The CSM says this pixel is not sunlit. There is no sun term to shadow, so
//      contact is meaningless.
//   2. The pixel is BEYOND the CSM's coverage. Past the last cascade split the
//      engine clamps to the outermost cascade instead of falling off, so the
//      visibility it reports there is a clamp artefact, not a measurement. The
//      engine then treats the pixel as lit. This is the case that put contact
//      shadows on interior walls: an apartment sits at distances the CSM was
//      never fitted for, so every interior surface reads as "sunlit" and the
//      contact term darkens it.
//
// The engine measures cascade coverage against the RADIAL distance from the camera
// to the surface -- Kai/lighting_0x430ED091:1180-1193 takes the camera position
// from viewInv_g and does `length(worldPos - camPos)`. That is NOT the same
// quantity as the linear eye depth FalcomLinearDepth returns (which is the
// perpendicular distance along the view axis), so the reconstruction below is
// deliberately radial. Comparing eye depth against the split would underestimate
// distance by up to the field of view and let interior pixels through the gate.
//
// viewInv_g and viewProjInv_g are declared at the same packoffsets in all five
// titles' lighting shaders (c4 and c20 of cb_scene), which is what lets this
// shared file reference them with no per-game #ifdef.
float3 FalcomCameraWorldPosition()
{
  // Same indexing the engine uses at kai/lighting_0x430ED091:1180-1182.
  return float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
}

// Radial distance from the camera to whatever surface this pixel shades, matched
// to the engine's own cascade metric. Reconstructed from the depth buffer rather
// than read from a register: the registers that hold it are clobbered long before
// the sun composite in every one of the four call sites (Kai's r7.w is rewritten
// eight times between the cascade select and the contact call), so a register-based
// version would be correct on paper and wrong in practice.
float FalcomRadialDistance(Texture2D<float4> depthTex, SamplerState samp,
                           float2 screenUV, float2 unpack)
{
  const float deviceDepth = depthTex.SampleLevel(samp, screenUV, 0).x;
  if (!isfinite(deviceDepth)) return 1.0e9;
  const float4 clip = float4(screenUV.x * 2.0 - 1.0, 1.0 - screenUV.y * 2.0, deviceDepth, 1.0);
  const float4 worldH = mul(clip, viewProjInv_g);
  if (!isfinite(worldH.w) || abs(worldH.w) <= 1e-6) return 1.0e9;
  return length(worldH.xyz / worldH.w - FalcomCameraWorldPosition());
}

// 1 inside the CSM's coverage, falling to 0 across the last 15% of the range so the
// boundary does not draw a line across the scene. A range of 0 means "unknown" and
// passes through, which is the correct behaviour for a title whose split we could
// not read: gating on a wrong number would be worse than not gating.
float FalcomSunRangeFade(float radialDist, float rangeMax)
{
  if (rangeMax <= 0.0) return 1.0;
  return saturate((rangeMax - radialDist) / max(rangeMax * 0.15, 1.0));
}

// ── Contact Shadows: applied to the SUN'S OWN contribution ──
//
// Call this at the point where the sun diffuse is multiplied by the light colour
// and BEFORE ambient/GI is added. All three games share that shape:
//
//   Kai      r8.xyz = r8.xyz * lightColor_g.xyz + r12.xyz;
//   Sora 2nd r9.xyz = r9.xyz * lightColor_g.xyz + r13.xyz;
//   Sora 1st r7.xyz = r7.xyz * lightColor_g.xyz + r11.xyz;
//
// so each call site is a one-line change that scales the sun and leaves the
// ambient term untouched.
//
// `sunVis` is the CSM visibility already in a register at every one of those sites
// (Sora 1st r0.w, Sora 2nd r3.z, Kai and Kai soft r8.w); each was checked to be
// unwritten between its last read and the call. `csmRangeMax` is that game's
// outermost cascade split. Both gates are applied HERE rather than at the call
// sites so that all four stay identical and none can silently lose one.
//
// The gate is the whole point of this function. An earlier version applied contact
// only to the sun term and relied on the sun term being ~0 indoors, which it is
// not: the engine's directional term stays non-zero wherever the CSM fails to
// report occlusion, and indoors that is most surfaces. Scaling it by the contact
// term then darkened interiors. Gating on real sun visibility is what makes the
// multiply a no-op where there is no sun.
float3 FalcomApplyContactToSun(float3 sunDiffuse, bool isCharacter, float4 contact,
                               float sunVis, float csmRangeMax,
                               Texture2D<float4> depthTex, SamplerState pointSampler,
                               float2 screenUV)
{
  if (shader_injection_data.cs_contact_dedicated_bound < 0.5f) return sunDiffuse;

  float gate = saturate(sunVis);
  const float rangeMax = shader_injection_data.cs_contact_sun_range > 0.0
      ? shader_injection_data.cs_contact_sun_range : csmRangeMax;
  if (rangeMax > 0.0) {
    gate *= FalcomSunRangeFade(
        FalcomRadialDistance(depthTex, pointSampler, screenUV, FalcomDepthUnpackConsts()),
        rangeMax);
  }

  // lerp toward a fully lit term, so a gated pixel is a bit-exact no-op rather than
  // a multiply by zero that could still perturb a zero-valued register.
  contact.x = lerp(1.0, contact.x, gate);

  return sunDiffuse * FalcomShadowStrength(
      contact.x, shader_injection_data.cs_contact_strength, isCharacter,
      shader_injection_data.cs_contact_env_strength,
      shader_injection_data.cs_contact_char_strength,
      shader_injection_data.cs_contact_max_darkening);
}

// ── Diagnostic views, for the final output site ──
//
// Runs at the end of the lighting shader, after every contribution is summed.
// The views override the colour outright so a broken pass can never hide behind a
// strength of 0, and each mode maps a diagnostic code to a colour that cannot be
// confused with any other, so one screenshot identifies the failing stage.
//
// The term textures are float4 rather than float for the same reason the passes
// write four channels: a pass that bails early, a pass whose inputs never bound
// and a pass that legitimately finds nothing all produce .x = 1.0, and only .y
// tells them apart. Without that, "the effect does nothing" and "the effect is
// correctly reporting no occlusion" are the same observation.
//
// SamplerState is a parameter because no new pixel-stage sampler may be bound:
// pushing one to the pixel stage is documented as causing heap corruption (see
// the IS-FAST push in OnBeforeLightingShaderDraw), so this reuses the game's own
// samPoint_s at s0.
float3 FalcomApplyShadowTerms(float3 lit, float2 screenUV, bool isCharacter,
                              SamplerState pointSampler, Texture2D<float4> contactTex)
{
  const bool contact_on = shader_injection_data.cs_contact_dedicated_bound > 0.5f;
  const float4 contact = contact_on ? contactTex.SampleLevel(pointSampler, screenUV, 0) : float4(1, 0, 1, 1);

  // ---- diagnostic views ----
  const int contactDbg = (int)shader_injection_data.cs_contact_debug;
  float3 result = lit;
  if (contactDbg == 1 && contact_on) {
    // Stage ladder. See the kContactDiag* block above.
    const uint code = (uint)(contact.y * 255.0 + 0.5);
    if (contact.w < 0.5) result = float3(0.15, 0.15, 0.15);
    else if (code == kContactDiagNoNormal) result = float3(1.0, 0.0, 1.0);
    else if (code == kContactDiagBadProjection) result = float3(1.0, 1.0, 0.0);
    else if (code == kContactDiagSky) result = float3(0.0, 1.0, 1.0);
    else if (code == kContactDiagBadDepth) result = float3(1.0, 0.5, 0.0);
    else if (code == kContactDiagNoLightDir) result = float3(0.0, 0.0, 1.0);
    else if (contact.x < 0.5) result = float3(1.0, 0.0, 0.0);
    else result = contact.xxx;
  } else if (contactDbg == 2 && contact_on) {
    // Linearised scene depth, 0..1 over 1000 world units. A uniformly white
    // frame means the linearisation is wrong; a uniformly black frame means it
    // is returning 0 for everything.
    result = contact.zzz;
  } else if (contactDbg >= 3) {
    // Character mask, independent of either pass: the per-game flag-bit
    // convention is the one input here that no other shader in the repo can
    // corroborate for every game, and an all-one-colour frame is the unambiguous
    // symptom of getting it wrong.
    result = isCharacter ? float3(1.0, 0.0, 1.0) : float3(0.0, 0.0, 0.0);
  }
  return result;
}

// ── Local (point / spot) contact shadows ──
// The march toward one local light. Sora 1st, Sora 2nd and Kai run it in a compute pass (contact_local.cs_5_0.hlsl)
// that calls FalcomApplyLocalContactShadow with a unit colour per lamp; Kyoto still calls it inside its dynamic light
// loops. Local lights in this engine mostly have shadow casting disabled, so the march is the only shadow detail they get.
//
// Which loops are marched is a CALLER-SIDE decision (cs_contact_local_point /
// _spot / _env_point / _env_spot), not one made in here: the engine evaluates
// each light class in two separate material-path loops, and each one simply has
// to decide whether to call this. The march is identical for every loop,
// because each derives its direction from lightPos - worldPos and neither the
// cone nor the range enters the march. A loop the caller skips also spends none
// of the per-pixel budget, so the loops left enabled get all of it. Do not look
// for a light-type test in this file; there is deliberately none, and adding
// one here would have to be undone by every caller.
struct FalcomContactParams
{
  float rayLength;    // world units toward the light
  float lightClearance; // world units to stop before the light
  float thickness;    // assumed occluder thickness
  float bias;         // minimum penetration before a hit counts
  float sampleCount;  // march steps
  float strength;     // blend of the resulting term
};

// Returns the light's colour scaled by its own contact shadow.
//
// Scaling the colour rather than a later attenuation term is deliberate: the
// shader applies that colour to both the diffuse and the specular lobe, and a
// shadow has to affect both. Anything applied to only one of them would make the
// shadowed surface change hue as the light's roughness moved.
//
// The direction is derived HERE from the light position rather than taken from
// the caller. Every one of these call sites sits in decompiled code where the
// register holding the normalised direction differs per loop and per game, and
// picking the wrong one would silently march along an unrelated axis. The light
// position and the world position are the two values every loop states
// explicitly (`lightPos - worldPos` is how NdotL is computed in all of them), so
// taking only those makes the call site immune to that.
//
// `lightPos == worldPos` and a degenerate projection both return the colour
// unchanged, so a light at the shading point cannot take its own contribution
// with it.
float3 FalcomApplyLocalContactShadow(float3 lightColor, float3 lightPos, float3 worldPos,
                                     FalcomContactParams p,
                                     float2 unpack, float jitter,
                                     Texture2D<float4> depthTex, SamplerState pointSampler)
{
  float3 toLight = lightPos - worldPos;
  const float len2 = dot(toLight, toLight);
  if (len2 < 1e-8) return lightColor;
  const float lightDistance = sqrt(len2);
  const float marchLength = min(max(p.rayLength, 0.0), max(lightDistance - max(p.lightClearance, 0.0), 0.0));
  if (marchLength <= 0.0) return lightColor;
  toLight /= lightDistance;

  const float4 clipA = mul(float4(worldPos, 1.0), viewProj_g);
  const float4 clipB = mul(float4(worldPos + toLight * marchLength, 1.0), viewProj_g);
  if (abs(clipA.w) <= 1e-6 || abs(clipB.w) <= 1e-6) return lightColor;
  const float term = FalcomContactShadowMarch(clipA, clipB, unpack, depthTex, pointSampler,
                                              p.thickness, p.bias, p.sampleCount, jitter,
                                              shader_injection_data.cs_contact_response_scale);
  return lightColor * lerp(1.0, term, saturate(p.strength));
}

#endif  // SRC_GAMES_FALCOMENGINE_PLUS_SHADOWS_SHADOWS_COMMON_HLSLI_
