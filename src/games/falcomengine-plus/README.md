# Falcom Engine+

Falcom Engine+ is RenoDX's game-specific graphics addon for Falcom-engine games. Use this page to find the implementation, the game or generated resources it reads, and the research or upstream source behind a technique. Each technique description is kept to three sentences or fewer; linked source files remain authoritative for details.

## Technique index

### Framework compatibility

An optional restart-required setting keeps Falcom Engine+'s pipeline-layout tracking separate from other RenoDX add-ons, allowing incompatible tracker layouts to be tested together. It is off by default.

**Code:** [`framework_compat.hpp`](framework_compat.hpp), [`addon.cpp`](addon.cpp).


### World capture and ray tracing

#### Unified path tracing (ReSTIR PT)

Sora 2nd uses one RTXDI ReSTIR PT path tree per pixel to shade direct light, diffuse GI and reflections from the captured world, RTXDI Local lamps and the game sun; that reservoir replaces the game's sun, lamp and ambient terms for environment and characters, whose direct shading uses the PT GGX/Lambert BRDF instead of toon terms, while game-toon characters and pixels without PT direct light receive one world-traced sun visibility sample on top of the game's CSM and toon sun plus shadowed reservoir lamp light through the character reflection channel. Temporal and spatial reservoir reuse, a boiling filter, duplication-based history reduction, stagnancy decorrelation and compatibility-guided neighbours are selectable under Path Tracing Resampling; SHARC, ReGIR, Sparse Rendering, the material cache, the Water Rule and IS-FAST are kept on the unified path; it needs RTXDI Local (scene transfer and lamps) and works with RTXDI Sun off, and turning Path Traced GI off releases the D3D12 ray-tracing state, the BVH and the world pool, which are rebuilt when it is turned on again. Water Surface reflection traces the same design A reflection rays as reflective surfaces from the SSR-time water surface in one pass, without a reservoir. Local and Sun GI Intensity scale lamp/emissive and sun light entering bounced GI, leaving first-hit direct light and sky unchanged.

**Code:** [world/pt](world/pt/), [ReGIR registration](world/shaders/world_regir_register.cs_6_5.hlsl), [ReGIR weights](world/shaders/world_regir_weights.cs_6_5.hlsl), [ReGIR build](world/shaders/world_regir_build.cs_6_5.hlsl), [world/pt/pt_regir_contract.hpp](world/pt/pt_regir_contract.hpp), [world/shaders/world_pt_initial.cs_6_6.hlsl](world/shaders/world_pt_initial.cs_6_6.hlsl), [world/shaders/world_pt_temporal.cs_6_6.hlsl](world/shaders/world_pt_temporal.cs_6_6.hlsl), [world/shaders/world_pt_spatial.cs_6_6.hlsl](world/shaders/world_pt_spatial.cs_6_6.hlsl), [world/shaders/world_pt_duplication.cs_6_6.hlsl](world/shaders/world_pt_duplication.cs_6_6.hlsl), [world/shaders/world_pt_smoothed_duplication.cs_6_6.hlsl](world/shaders/world_pt_smoothed_duplication.cs_6_6.hlsl), [world/shaders/world_pt_neighbor_selection.cs_6_6.hlsl](world/shaders/world_pt_neighbor_selection.cs_6_6.hlsl), [world/shaders/world_pt_final.cs_6_6.hlsl](world/shaders/world_pt_final.cs_6_6.hlsl), [world/shaders/world_pt_water_final.cs_6_6.hlsl](world/shaders/world_pt_water_final.cs_6_6.hlsl), [world/shaders/world_pt_sharc_update.cs_6_6.hlsl](world/shaders/world_pt_sharc_update.cs_6_6.hlsl), [world/shaders/world_pt_sharc_resolve.cs_6_6.hlsl](world/shaders/world_pt_sharc_resolve.cs_6_6.hlsl), [world/shaders/world_pt_material_write.cs_6_6.hlsl](world/shaders/world_pt_material_write.cs_6_6.hlsl).
**Reference:** vendored RTXDI [`README`](world/rtxdi/vendor/rtxdi/README.md), [`license`](licenses/RTXDI-LICENSE.txt); port of NVIDIA FullSample `LightingPasses/PT`.

#### PT AO

PT AO traces short occlusion rays inside the initial path-tracing pass and applies them through the game's own AO tint. Environment AO Strength controls non-character, non-foliage surfaces and Foliage AO Strength controls the mod's foliage, grass and plants. Character self-AO adds a short second ray that includes character meshes beyond a small gap, so chin, hair and arm creases darken without proxy self-hit blotches.

**Code:** [AO rays](world/shaders/world_pt_initial.cs_6_6.hlsl), [Sora 2nd lighting](games/sora2nd/lighting/lighting_0xCA3D8596.ps_5_0.hlsl), [settings](world/world_settings.hpp), [shared fields](shared.h).

#### World capture and scene construction

The addon observes game draws and lighting inputs, classifies geometry from shader contracts, and builds CPU/GPU scene data for ray-traced effects. Static, alpha-tested, deforming, and moving geometry have different capture/admission paths, so start with the roadmap before changing this system.

**Code:** [`world/capture`](world/capture/), [`world/contract`](world/contract/), [`world/bvh`](world/bvh/), [`world/rt12`](world/rt12/), [`world/docs/ROADMAP.md`](world/docs/ROADMAP.md).

#### Forward reflection census

The Forward Reflections tab patches texEnvMap_g/SmplCube_s pixel shaders whose G-buffer flag literal marks a consumer (glass 64, characters 1) at creation while Path Traced GI is on (`world/contract/dxbc_patch.hpp`) so that after each t17 sample they export depth and mip to u7 and take t49 where it is valid and t50 matches their depth. Glass exports at the SSR layer, is traced in the water pass and binds that output when drawn over the scene; characters export before lighting, a forward pass traces FRR_char, and their draws are replayed with the cube and with FRR_char so that the difference is added to RT0 before lighting (`world/pt/pt_forward.hpp`, `world/pt/pt_rt12.hpp`). Patch status is in `world_pool.json` `forward_env` and the forward counters are on the Path Tracing panel.

**Code:** [`world/contract/shader_registry.hpp`](world/contract/shader_registry.hpp), [`world/contract/shader_contract.hpp`](world/contract/shader_contract.hpp), [`world/world_settings.hpp`](world/world_settings.hpp).

#### World Radiance Volume (WRV)

World Radiance Volume (WRV) is the shared world-space radiance representation for ambient occlusion, diffuse GI and reflections. `WRV Quality` (Off by default) builds its toroidal clipmap (six to eight cascades for the presets, one to eight on one shared grid in Custom mode) from wave-amortized rigid static draw reissue, live Tier-3 G-buffer injection and a persistent world-space lamp cache, relights it per voxel slice, and derives six-face RGBA16F anisotropic mips whose per-face coverage keeps far colour and drives cone and bounce attenuation; Custom keeps per-cascade voxel size, relight rate and mip refresh beside the window, capture and relight budgets, and applies them as one validated volume rebuild. `WRV Voxel Temporal Blend` lerps every G-buffer injection and relight slice into the face already in the volume instead of overwriting it, and an inject-key pass elects the radiance texel nearest each voxel's centre so exactly one texel writes a voxel per frame; the blend needs D3D11 typed UAV loads and otherwise keeps the direct write, and the presets rebuild cascades 0 and 1's anisotropic mips every frame while rotating one far cascade. GI runs an Order-1 spherical-harmonics pyramid (packed depth+normal downscale, deterministic Hammersley cone trace with optional IS-FAST rotation, a motion-vector temporal reprojector and a progressive depth-normal-aware upsample fused with a full-resolution SH evaluation) that writes t51 with the share of the hemisphere the trace hit in `.a`, while AO keeps its WRV-owned R16G16 temporal/a-trous/9-tap-bilateral chain at t53 with an optional screen-space Detail AO term, where Hybrid Macro AO only lowers the existing CORTAO/GTVBAO result with `min` and Unified replaces it, and `Character AO` gives characters their own macro and micro amounts through the same t53 pair while the environment keeps the world term. `Sky Lighting` (On by default) captures the sky from the pre-tonemap scene by world direction in a 16x16 hemispherical-octahedral map and adds it to the upward half of each GI cone, blended from the game's environment cube until the sky has been seen in that direction and attenuated by the cone's occlusion (`Sky Occlusion`), so open surfaces keep their sky light when the sky is out of view while voxel walls and ceilings block it. The `General WRV`, `GI`, `AO` and `Reflections` sections expose those controls plus per-effect resolution, cone/denoiser/SH fine-tuning, `WRV Debug View`, `WRV Debug Log`, a clipboard `Copy report` and a `Capture debug views` button, `Foliage Exclusion` keeps marked leaf texels out of the volume and out of AO through the shared `FalcomFoliageMarked` predicate that GTVBAO also calls and also skips the foliage casters it learns from the camera pass, every screen-space WRV target sizes from the internal depth, and `WRV Quality = Off` allocates nothing unless a debug view is selected, which implies `Mid` until the view returns to `Off`. On Kai, `Kai SSGI` (On by default) bypasses the game's own SSGI chain when switched Off — its SSGI-only second lighting pass, 208x118 geometry, march and blur — and clears those targets so the game's t9 result cannot overwrite the WRV bounce, and it works with WRV on or off. `Shadow Fill` (On by default) adds the game's flat shadow-side fill to the voxel bounce and replaces part of the on-screen shadow fill with that bounce, scaled by `Shadow Fill Strength` and `Shadow Fill Replace`. `Character Ambient Replace` (On by default) estimates the share of a character's lit colour that comes from the probe ambient and removes that much before the bounce is added, so characters in shade match the world instead of gaining the bounce on top of a full ambient. `WRV Profiler` (Off by default) draws a floating, always-visible table of each WRV GPU pass, per-cascade relight, per-face mip build, AO/GI sub-pass, sky, debug and copy, plus CPU scope time, counters and VRAM with dedicated reflection and reflection-cache rows, with a 30-second peak column, worst-frame list and a paste-ready `Copy Report`.

**Code:** [`customshaders/wrv/wrv_backend.hpp`](customshaders/wrv/wrv_backend.hpp), [`customshaders/wrv/wrv_common.hlsli`](customshaders/wrv/wrv_common.hlsli), [`customshaders/wrv/wrv_character.hlsli`](customshaders/wrv/wrv_character.hlsli), [`customshaders/wrv/wrv_lighting.hlsli`](customshaders/wrv/wrv_lighting.hlsli), [`customshaders/wrv/wrv_radiance.cs_5_0.hlsl`](customshaders/wrv/wrv_radiance.cs_5_0.hlsl), [`customshaders/wrv/wrv_diffuse_ao.cs_5_0.hlsl`](customshaders/wrv/wrv_diffuse_ao.cs_5_0.hlsl), [`customshaders/wrv/wrv_ao_denoise.cs_5_0.hlsl`](customshaders/wrv/wrv_ao_denoise.cs_5_0.hlsl), [`customshaders/wrv/wrv_ao_filter.cs_5_0.hlsl`](customshaders/wrv/wrv_ao_filter.cs_5_0.hlsl), [`customshaders/wrv/wrv_ao_upsample.cs_5_0.hlsl`](customshaders/wrv/wrv_ao_upsample.cs_5_0.hlsl), [`customshaders/wrv/wrv_gi_sh_common.hlsli`](customshaders/wrv/wrv_gi_sh_common.hlsli), [`customshaders/wrv/wrv_gi_dn_downsample.cs_5_0.hlsl`](customshaders/wrv/wrv_gi_dn_downsample.cs_5_0.hlsl), [`customshaders/wrv/wrv_gi_sh_trace.cs_5_0.hlsl`](customshaders/wrv/wrv_gi_sh_trace.cs_5_0.hlsl), [`customshaders/wrv/wrv_sky_capture.cs_5_0.hlsl`](customshaders/wrv/wrv_sky_capture.cs_5_0.hlsl), [`customshaders/wrv/wrv_sky_resolve.cs_5_0.hlsl`](customshaders/wrv/wrv_sky_resolve.cs_5_0.hlsl), [`customshaders/wrv/wrv_gi_sh_upsample.cs_5_0.hlsl`](customshaders/wrv/wrv_gi_sh_upsample.cs_5_0.hlsl), [`customshaders/wrv/wrv_gi_sh_eval.cs_5_0.hlsl`](customshaders/wrv/wrv_gi_sh_eval.cs_5_0.hlsl), [`customshaders/wrv/wrv_voxelize.ps_5_0.hlsl`](customshaders/wrv/wrv_voxelize.ps_5_0.hlsl), [`customshaders/wrv/wrv_relight.cs_5_0.hlsl`](customshaders/wrv/wrv_relight.cs_5_0.hlsl), [`world/shaders/world_svgf_upsample.cs_5_0.hlsl`](world/shaders/world_svgf_upsample.cs_5_0.hlsl), [`customshaders/wrv/wrv_debug_view.cs_5_0.hlsl`](customshaders/wrv/wrv_debug_view.cs_5_0.hlsl), [`customshaders/wrv/wrv_capture.hpp`](customshaders/wrv/wrv_capture.hpp), [`customshaders/wrv/wrv_report.hpp`](customshaders/wrv/wrv_report.hpp), [`customshaders/wrv/wrv_profiler.hpp`](customshaders/wrv/wrv_profiler.hpp), [`include/mrt_normal.hlsli`](include/mrt_normal.hlsli).
**Inputs:** the lighting draw's `colorTexture` (t0), `mrtTexture0` (t1), `mrtTexture1` (t2), its depth SRV (t3 Kai, t4 Sora), `dynamicLights_g` (t11), `lightIndices_g` (t12) and `cb_scene` (b0), plus `deferredParams_g` (t5) and `shadowMaps` (t16) on Kai and `mrtTexture2` (t3), `deferredParams_g` (t6) and `shadowTexture` (t9 Sora 1st, t7 Sora 2nd) on Sora, the environment cube `texEnvMap_g` (t17) as the sky fallback, with draws admitted through [`world/contract/shader_contract.hpp`](world/contract/shader_contract.hpp); the five lighting shaders read the add-on-bound t51 diffuse GI and t53 macro AO + sky visibility (`games/{sora1st,sora2nd,kai}/lighting`), including Kai's reflective-surface pass that relights the pixels the main pass leaves alone.

#### WRV specular reflections

WRV Reflections replace the game's environment-cube specular at Path A cube and crystal reflection sites with a reflection traced through the camera-anchored reflection probe, using each game's own mip fraction mapped to a Falcom-matched half-angle; a screen-space ray through a two-pass depth pyramid then refines glossy surfaces from a previous-frame copy of the lit scene or the current sender radiance, and the two are composited by hit confidence, roughness, grazing and border fades, where a Mirror ray reads its hit colour from the mip of that copy the surface footprint at the hit spans, the hand-off resolves over a 5x5 normal- and depth-weighted neighbourhood, and a hit that passes behind a foreground surface is either rejected for the probe trace or marches on behind it to the next surface (SSR Occluded Hits). An AMD reflection-denoiser (DNSR) port resolves the trace at its own resolution with a normal/depth spatial pass, a hit-distance-parallax temporal pass with motion-vector fallback whose result is the history pair the next frame reads, and an optional roughness-aware blur, then a guided upsample writes the full-resolution t52 image; Simple keeps the earlier upsample-then-temporal filter and Off upsamples the raw trace, while Mirror Sharpness removes filtering as roughness approaches zero, Temporal Clamp 1.0 is AMD's 2.2-sigma neighbourhood clamp and every guide-covered pixel is denoised, with probe-sourced mirrors still accumulating temporally. The probe is the only hit path: it marches the front reflection probe for an exact surface position on or off screen, fills the hit from the mip chain of the probe's colour cube where the screen has seen the surfaces around it and from the sky or environment cube only where no level has, then recolours it from the world cache and the probe's own colour cube, and a miss, an unavailable probe or a hit the probe cannot see past an occluder takes the miss fallback. Where a thick hit leaves a hole, the trace fills it from the covered reflection texels around it through a premultiplied coverage pyramid instead of the fallback, so the hole takes its neighbours' colour rather than an unrelated patch, and water runs the same fill on its own trace while the probe anchors above the median ground under the camera, with the higher of ground and water winning, so it sees what low reflection rays hit. The temporal pass also writes AMD's variance mask so the next frame's classify pass can trace variance-guided extra rays, and with WRV Reflections off no reflection pass runs and the lighting shaders read the same cube path as before; while it owns both deferred cube classes those draws read the DynCube path as off, its SSR pass is skipped, and the forward t17 glass and characters keep the dynamic cube. A world-space hash cache of the lit scene stores each visible pixel's colour in a small world cell, so a ray or cone hit takes the colour recorded at that world position and off-screen reflections keep SSR-like detail beyond the voxel grid without any reprojection, while characters stay excluded; cells are 0.025 m at the camera and double with distance, each sample is written at its fine level and three levels coarser for rough reflections, an idle entry is taken over after 1800 frames, and any debug view freezes the write. The `Reflection Cache` debug view shows each guide-covered pixel's lookup colour, magenta where the probe took no cached colour, and the lookup uses the roughness-only half-angle, so the fixed minimum aperture cannot blur the cached screen detail. While WRV reflections are bound, the game's post-sample reflection weight clamps its luminance at 1, so HDR reflections cannot run away through that cache's memory. `Reflection Probe` captures the static scene around the camera into two six-face R32_UINT depth cubes by replaying the voxelizer's static draws through a cube-face geometry shader, where the nearest surface wins by `InterlockedMin` with its distance quantized over the probe range and its octahedral normal, the camera re-anchors a fill when it leaves `Probe Re-anchor Distance`, and a new centre is seeded from the previous cube by re-projecting each old point onto the new centre's texel rays, where any surface the new fill captures replaces its seed; each probe also owns an RGBA16F colour cube that a screen pass fills with the lit colour of every captured surface the camera can see, carried into a fresh cube at a swap, so a probe hit reads that surface's exact colour ahead of the world cache, and whose mip chain is rebuilt after every write so `Probe Roughness Blur` reads the footprint the hit's roughness and distance span, matching SSR Roughness Blur at the SSR to probe switch. A probe swap cross-fades through the reflection denoiser over about a quarter second, and the exact colour of a texel the screen has just seen fades in over a few frames. `Probe Coverage`, `Probe Panorama`, `Probe Trace` and `Probe Colour` show it and what a probe hit found per pixel, the trace view colouring each hit by where its colour came from (the colour cube's mip fill in purple, the sky or environment fallback in orange), and every reflection hit is traced through it.

**Code:** [`wrv_reflection_common.hlsli`](customshaders/wrv/wrv_reflection_common.hlsli), [`wrv_refl_guide.cs_5_0.hlsl`](customshaders/wrv/wrv_refl_guide.cs_5_0.hlsl), [`wrv_refl_trace.cs_5_0.hlsl`](customshaders/wrv/wrv_refl_trace.cs_5_0.hlsl), [`wrv_spec_resolve.cs_5_0.hlsl`](customshaders/wrv/wrv_spec_resolve.cs_5_0.hlsl), [`wrv_hiz.cs_5_0.hlsl`](customshaders/wrv/wrv_hiz.cs_5_0.hlsl), [`wrv_sssr_classify.cs_5_0.hlsl`](customshaders/wrv/wrv_sssr_classify.cs_5_0.hlsl), [`wrv_sssr_args.cs_5_0.hlsl`](customshaders/wrv/wrv_sssr_args.cs_5_0.hlsl), [`wrv_sssr_intersect.cs_5_0.hlsl`](customshaders/wrv/wrv_sssr_intersect.cs_5_0.hlsl), [`wrv_dnsr_spatial.cs_5_0.hlsl`](customshaders/wrv/wrv_dnsr_spatial.cs_5_0.hlsl), [`wrv_dnsr_temporal.cs_5_0.hlsl`](customshaders/wrv/wrv_dnsr_temporal.cs_5_0.hlsl), [`wrv_dnsr_blur.cs_5_0.hlsl`](customshaders/wrv/wrv_dnsr_blur.cs_5_0.hlsl), [`wrv_world_cache.hlsli`](customshaders/wrv/wrv_world_cache.hlsli), [`wrv_wcache_write.cs_5_0.hlsl`](customshaders/wrv/wrv_wcache_write.cs_5_0.hlsl), [`wrv_reflection_probe.hlsli`](customshaders/wrv/wrv_reflection_probe.hlsli), [`wrv_probe_capture.ps_5_0.hlsl`](customshaders/wrv/wrv_probe_capture.ps_5_0.hlsl), [`wrv_probe_seed.cs_5_0.hlsl`](customshaders/wrv/wrv_probe_seed.cs_5_0.hlsl), [`wrv_probe_colour.cs_5_0.hlsl`](customshaders/wrv/wrv_probe_colour.cs_5_0.hlsl), [`wrv_probe_colour_gather.cs_5_0.hlsl`](customshaders/wrv/wrv_probe_colour_gather.cs_5_0.hlsl), [`wrv_probe_colour_mips.cs_5_0.hlsl`](customshaders/wrv/wrv_probe_colour_mips.cs_5_0.hlsl), [`wrv_probe_floor.cs_5_0.hlsl`](customshaders/wrv/wrv_probe_floor.cs_5_0.hlsl), [`wrv_refl_fill.hlsli`](customshaders/wrv/wrv_refl_fill.hlsli), [`wrv_refl_fill_seed.cs_5_0.hlsl`](customshaders/wrv/wrv_refl_fill_seed.cs_5_0.hlsl), [`wrv_refl_fill_mips.cs_5_0.hlsl`](customshaders/wrv/wrv_refl_fill_mips.cs_5_0.hlsl), [`wrv_refl_fill_apply.cs_5_0.hlsl`](customshaders/wrv/wrv_refl_fill_apply.cs_5_0.hlsl), [`wrv_water_fill_seed.cs_5_0.hlsl`](customshaders/wrv/wrv_water_fill_seed.cs_5_0.hlsl), [`wrv_water_fill_apply.cs_5_0.hlsl`](customshaders/wrv/wrv_water_fill_apply.cs_5_0.hlsl), [`wrv_backend.hpp`](customshaders/wrv/wrv_backend.hpp), [`wrv_lighting.hlsli`](customshaders/wrv/wrv_lighting.hlsli), [Kai lighting](games/kai/lighting/), [Sora 1st lighting](games/sora1st/lighting/), [Sora 2nd lighting](games/sora2nd/lighting/).
**Inputs:** the lighting draw's mrt0/mrt1/mrt2, depth and `deferredParams_g`, the environment cube `texEnvMap_g` (t17) for the Falcom-matched half-angle and its miss fallback, the M2.8b resolved sky, the WRV six-face anisotropic mip chain, the RTV4 motion vectors, the half-resolution WRV sender radiance, the lit HDR scene copied at the tonemap, the WRV copy of the previous frame's lighting-draw `cb_scene` (the DNSR hit-distance reprojection reads its `viewProj_g`), the front reflection probe at t9 of the trace pass with its colour cube at t5, and the add-on-bound t52 written by the resolve.
**Reference:** AMD FidelityFX SSSR and reflection-denoiser sources in [`customshaders/SSR/ShaderLibDX_AMD_SSSR`](customshaders/SSR/ShaderLibDX_AMD_SSSR) (MIT), whose `ClassifyTiles`, `PrepareIndirectArgs`, `Intersect` and DNSR spatial/temporal/blur passes are ported to CS 5.0 with the license headers retained.

#### WRV water reflections

At each game's water SSR draw, WRV traces the same screen-space ray and probe reflection from that draw's own depth and normals at that layer's own resolution, with water's mirror, game or custom roughness plus its own intensity and confidence, and the SSR shaders emit the result through the game's reflection/confidence contract instead of their march and temporal lerp, writing confidence only in proportion to the screen-space and exact probe hits so misses keep the game's own water. The ray, probe trace and miss fallback are shared with the surface reflections through [`wrv_reflection_trace.hlsli`](customshaders/wrv/wrv_reflection_trace.hlsli), water's misses run the probe trace, then the remembered sky where it was captured, then the lighting draw's environment cube as the last resort (never ahead of the sky), a screen-space hit on another water pixel counts as a miss, and Sora 2nd's path-traced water keeps precedence, while `Water Colour Source` picks the scene copy or the game's own pre-water SSR colour texture, `Water Edge Fade` fades hits toward the screen edge, `Water Insert` either writes Kai's water reflection directly or feeds it through the game's own SSR temporal blend with our jittered ray, `Water Occluded Fill` either leaves what remains on the game's water (Off), fills it from the surrounding reflection (Neighbour Fill), or accepts occluded screen-space hits and temporally blends them like the game's SSR (Game Style), and on Kai `Water Wave Strength` blends the wave normal captured by reissuing the game's forward water Pass-1 draws — detected from their shader reflection — into the trace's reflection normal. `Water Source` shows which source each water reflection took, because the game's later composite overdraws every other view on water: grey is a screen-space hit, and the rest uses the `Probe Trace` palette, while `Water SSR Reject` colours why a water screen-space ray was rejected or continued past an occluder by its first failing test.

**Code:** [`wrv_water_trace.cs_5_0.hlsl`](customshaders/wrv/wrv_water_trace.cs_5_0.hlsl), [`wrv_water_wave_normal.ps_5_0.hlsl`](customshaders/wrv/wrv_water_wave_normal.ps_5_0.hlsl), [`wrv_water_temporal.cs_5_0.hlsl`](customshaders/wrv/wrv_water_temporal.cs_5_0.hlsl), [`wrv_reflection_trace.hlsli`](customshaders/wrv/wrv_reflection_trace.hlsli), [`wrv_backend.hpp`](customshaders/wrv/wrv_backend.hpp), [Kai SSR](games/kai/SSR/), [Sora 1st SSR](games/sora1st/ssr/), [Sora 2nd SSR](games/sora2nd/ssr/), water hooks and settings in [`addon.cpp`](addon.cpp).
**Inputs:** the water SSR draw's own layer (Kai SSRultra/ssrhigh t1 depth, t2 mrt0, t3 mrt1; Sora 1st ssr t1/t2/t3; Sora 2nd ssr2 with the ssr1-captured t1 depth and t2 mrt0), the WRV depth pyramid rebuilt from that depth at the layer's resolution, the previous-frame lit scene, WRV radiance or Kai's water SSR t0 scene colour, the motion vectors, Kai's reissued Pass-1 wave normal, the remembered sky, the front reflection probe at t17 with its colour cube at t18, the lighting draw's environment cube as the last miss fallback, and the add-on-bound t52 those shaders read for water pixels.

#### Bindless albedo mirrors

Bindless albedo mirrors keep fence-safe D3D11 copies of material-atlas source mip chains so the D3D12 path tracer can index them through its bindless SRV heap; they are the default albedo source, with the legacy atlas kept compiled and toggleable for A/B. Shareable formats use zero-copy SHARED_NTHANDLE mirrors; non-shareable BC7/BC4/BC5 textures are staged through a budgeted D3D11 copy and uploaded into native D3D12 BCn textures. A mirror is published to materials only after its upload and SRV are in place, and retired slots are null-scrubbed and quarantined until their fence completes.

**Code:** [`world/bvh/bindless_albedo.hpp`](world/bvh/bindless_albedo.hpp), [`world/bvh/bvh_pool.hpp`](world/bvh/bvh_pool.hpp), [`world/rt12/rt12_backend.hpp`](world/rt12/rt12_backend.hpp), [`world/pt/pt_rt12.hpp`](world/pt/pt_rt12.hpp), [`world/world_settings.hpp`](world/world_settings.hpp).

#### IS-FAST spatio-temporal noise

IS-FAST supplies precomputed blue-noise samples to opted-in effects so spatial samples vary across pixels and frames. Its texture payload is embedded in the addon rather than loaded from a game directory.

**Code:** [`addon.cpp`](addon.cpp); the embedded asset and consumers are listed in the resource map below.

#### NRD RELAX adapter

The world D3D12 path prepares diffuse/specular signals and guide data for NVIDIA NRD's RELAX denoiser. Its input preparation and dispatch are separate from the shared SVGF chain.

**Code:** [`world/rt12/rt12_nrd.hpp`](world/rt12/rt12_nrd.hpp), [`world/rt12/rt12_rtxdi_transfer.hpp`](world/rt12/rt12_rtxdi_transfer.hpp), [`world/shaders`](world/shaders/).
**Context:** [`world/docs/ROADMAP.md`](world/docs/ROADMAP.md) describes its input contract and integration limits.
The NRD 4.17.1 D3D12 adapter (`world/rt12/rt12_nrd.hpp`) and its bridge test with fixture shaders are kept for a future NRD integration; the addon currently denoises with Ray Reconstruction only.

#### SVGF denoising

SVGF reprojects and validates temporal history, estimates variance, then applies an edge-aware a-trous filter. The shared chain serves GTVBAO and VBGI.

**Code:** [`world/shaders/world_svgf.hlsli`](world/shaders/world_svgf.hlsli), [`world/denoise/denoise.hpp`](world/denoise/denoise.hpp).
**Reference:** [`reference/svgf`](reference/svgf/).

#### DLSS Ray Reconstruction

The RR integration observes the game's D3D11 NGX session and initializes a separate D3D12 NGX runtime for the add-on. Its ownership and denoiser-bypass logic is isolated from the effect implementations. It runs only while Path Traced GI is on; with Path Traced GI off the game's DLSS Super Resolution is used.

**Code:** [`world/rr`](world/rr/).

#### Frame generation

The final frame, after ReShade's effects and overlay, is presented through the add-on's own D3D12 flip swapchain on a child window over the game, with frame generation inputs prepared alongside it: a HUD-less image from replaying the game's final pass on the scene before the UI, the internal-resolution depth (converted to R32_FLOAT) and motion vectors, and the camera read from the game's scene constants. DLSS Frame Generation (NVIDIA Streamline) or FSR Frame Generation (AMD FidelityFX) runs on that swapchain and can be switched at runtime; both runtimes load on first use and stay loaded, and when either is missing the presenter continues without generated frames, while Off leaves the game's own presentation untouched. Streamline runs NVIDIA's read-only NGX update check (`nvngx_update.exe -bootstrap`) when it loads; no plugins are downloaded.

**Code:** [`framegen`](framegen/), probe [`framegen/tests/fg_present_probe.cpp`](framegen/tests/fg_present_probe.cpp). **Licenses:** [`Streamline-LICENSE.txt`](licenses/Streamline-LICENSE.txt), [`FidelityFX-SDK-LICENSE.md`](licenses/FidelityFX-SDK-LICENSE.md) (vendored headers, see [`licenses/NOTICE.md`](licenses/NOTICE.md)).

### Screen-space lighting and reflections

#### GTVBAO

GT-VBAO computes screen-space ambient occlusion by evaluating visibility bitmasks from depth and surface data, then filters and upscales the result. Its foliage-mark predicate wraps the shared `FalcomFoliageMarked` helper in [`include/mrt_normal.hlsli`](include/mrt_normal.hlsli), so GTVBAO and WRV cannot disagree about which texels are foliage. The local source identifies the upstream project, paper basis, and MIT license.

**Code:** [`gtvbao`](customshaders/gtvbao/), [`gtvbao/GTVBAO.h`](customshaders/gtvbao/GTVBAO.h).
**Reference:** [GameTechDev/GT-VBAO](https://github.com/GameTechDev/GT-VBAO), linked from the source header.

#### CORTAO

CORTAO ray-traces screen-space circular occluders built from a mipmapped packed depth/normal buffer to compute physically based ambient occlusion. It is selected by AO Technique as an alternative to GTVBAO and writes the same AO output the lighting shaders read. It follows the reference's DX11 workarounds (R32_FLOAT packed buffer, UNORM 16-ray occluder lookup table).

**Code:** [`customshaders/cortao`](customshaders/cortao/); bent-normal ambient (M5): [Sora 1st](games/sora1st/lighting/lighting_0xFDAAF80E.ps_5_0.hlsl), [Sora 2nd](games/sora2nd/lighting/lighting_0xCA3D8596.ps_5_0.hlsl), [Kai](games/kai/lighting/lighting_0x430ED091.ps_5_0.hlsl), [Kai soft](games/kai/lighting/lightingsoft_0xF6C55E5F.ps_5_0.hlsl) (t25); ambient-only AO application (M6c, default since M6g): the same four lighting shaders; Occlude Shadow Fill (M6e): the same four lighting shaders; Specular Occlusion (M7, extension): [cortao_specular_occlusion.hlsli](customshaders/cortao/cortao_specular_occlusion.hlsli) and the four lighting shaders; per-use AO strengths (M8): the same four lighting shaders; Smooth Surface Fade and the specular roughness floor (M9): cortao_specular_occlusion.hlsli; character Ambient AO Strength (M9): the four lighting shaders; effective-roughness specular occlusion (M10): the four lighting shaders; Whole-Colour AO (M11, stylistic): addon.cpp only (the lighting shaders' existing whole-colour path); normal shaping (M12, GTVBAO transcription): cortao_common.hlsl (FalcomCortaoViewNormal), prepass and main pass (t6 depth)
**Reference:** [`reference/CORTAO-main`](reference/CORTAO-main/) (v1.0.1); the vendored CORTAOMainPass.h carries one marked Falcom Engine+ extension (FALCOM_CORTAO_USER_NOISE, Noise Type).
**License:** [`licenses/CORTAO-LICENSE.txt`](licenses/CORTAO-LICENSE.txt).

#### GTVBGI / VBGI

GTVBGI also uses visibility bitmasks to estimate indirect illumination. Far-field and multi-bounce paths have their own passes and history resources.

**Code:** [`gtvbao`](customshaders/gtvbao/), especially [`gtvbao_vbgi_main.cs_5_0.hlsl`](customshaders/gtvbao/gtvbao_vbgi_main.cs_5_0.hlsl), [`vbgi_radiance.cs_5_0.hlsl`](customshaders/gtvbao/vbgi_radiance.cs_5_0.hlsl), and [`vbgi_far_temporal.cs_5_0.hlsl`](customshaders/gtvbao/vbgi_far_temporal.cs_5_0.hlsl).
**Source note:** the main-pass comment credits Mirko Salm's Shadertoy GT-VBGI implementation.

#### Falcom SSGI

Falcom SSGI reshapes Kai's existing screen-space indirect-light signal in supported lighting shaders; it does not run GTVBGI's visibility-bitmask gather.

**Code:** [`games/kai/lighting`](games/kai/lighting/), shared settings in [`shared.h`](shared.h).

#### Character SSGI

Character SSGI adjusts how Falcom's sampled SSGI signal contributes to character lighting. It is part of the Kai lighting shader path, not a separate GI pass.

**Code:** [`games/kai/lighting`](games/kai/lighting/), settings and shared data in [`addon.cpp`](addon.cpp) and [`shared.h`](shared.h).

#### Contact shadows

Contact shadows ray-march the screen-space depth buffer from a shaded surface toward the light and write a visibility term. The compute variant adds local shadowing and a separate denoise stage; TAA can stabilize the jittered samples downstream.

**Code:** [`shadows`](customshaders/shadows/), [`addon.cpp`](addon.cpp) for input capture and dispatch.
**Reference:** [`reference/contact_hardening_soft_shadows.txt`](reference/contact_hardening_soft_shadows.txt) and the source comments.

#### Screen-space reflections

The game-specific SSR shaders trace or sample the screen-space scene for reflections and apply game-specific history logic. Their inputs and reprojection details differ by game, so inspect the matching shader before changing its resource bindings.

**Code:** [`sora1st` SSR](games/sora1st/ssr/), [`sora2nd` SSR](games/sora2nd/ssr/), [`Kai` SSR](games/kai/SSR/).
**Reference:** [`reference/SSR`](reference/SSR/) and [`SSR`](customshaders/SSR/).

#### Vanilla SSR improvements

These controls fix or refine the game's existing SSR march, history blend, and disocclusion checks. The feature is implemented inside the Sora 2nd SSR shader replacement and selected by addon hooks.

**Code:** [`games/sora2nd/ssr`](games/sora2nd/ssr/), control and hook selection in [`addon.cpp`](addon.cpp).

#### Dynamic cubemaps

Dynamic cubemaps capture and filter scene radiance into environment textures used for reflections, including specular irradiance and parallax-corrected sampling. Spatial parallax optionally marches each reflected ray against the captured world-position cubemap, refines a valid hit, and returns the original direction on misses or thickness rejections. This code is a Falcom Engine+ port and modification of Skyrim Community Shaders' Dynamic Cubemaps.

**Code:** [`dyncube`](customshaders/dyncube/), [`dyncube_spatial.hlsli`](customshaders/dyncube/dyncube_spatial.hlsli), [`DynamicCubemapCaptureCS.cs_5_0.hlsl`](customshaders/dyncube/DynamicCubemapCaptureCS.cs_5_0.hlsl).
**Inputs:** `dynCubeHistPosTex` carries captured world positions (`xyz * 0.001`) and validity in `.a`; `dynCube_spatial_*` fields in [`shared.h`](shared.h) set steps, range, thickness and blend and are wired into the Kai, Sora 1st and Sora 2nd lighting and SSR `DynCubeSampleDynamic` sites.
**Source and terms:** [`licenses/dyncube-license.txt`](licenses/dyncube-license.txt), [`reference/Dynamic Cubemaps`](reference/Dynamic%20Cubemaps/).

### Temporal, post-processing, and game-specific techniques

#### Temporal anti-aliasing (TAA)

The custom TAA passes reproject the previous frame, validate history using depth/color information, and accumulate it with a motion-sensitive feedback path. Both Sora games share the reprojection helper while keeping game-specific shader entry points.

**Code:** [`taa`](customshaders/taa/), [`taa/taa_reproject.hlsli`](customshaders/taa/taa_reproject.hlsli), [`games/sora1st/taa`](games/sora1st/taa/), [`games/sora2nd/taa`](games/sora2nd/taa/).
**Reference:** [`reference/taa`](reference/taa/).

#### Motion blur

Motion blur converts the game's motion vectors to UV velocity, reduces the field to tile and neighborhood maxima, then gathers and composites along motion directions. Its motion-source options and capture constraints are mapped below.

**Code:** [`motionblur`](customshaders/motionblur/), input selection and capture in [`addon.cpp`](addon.cpp).
**Reference:** [`reference/motionblur`](reference/motionblur/).

#### Depth of field (DoF)

DoF generates a circle-of-confusion field and gathers nearby color samples to form the bokeh result. Shared shader logic is used by per-game entry points.

**Code:** [`dof`](customshaders/dof/), [`games/sora1st/dof`](games/sora1st/dof/), [`games/sora2nd/dof`](games/sora2nd/dof/), [`games/kai/DOF`](games/kai/DOF/), [`games/daybreak2/dof`](games/daybreak2/dof/).

#### FXAA

FXAA provides three shader variants for edge detection and quality tradeoffs. The game-specific replacement points are selected by shader hash.

**Code:** [`fxaa`](customshaders/fxaa/), game-specific registration in [`addon.cpp`](addon.cpp).

#### RCAS sharpening

RCAS sharpens the post-TAA image and can adapt its strength using captured motion. The resource map below identifies that input.

**Code:** [`rcas`](customshaders/rcas/), setup and motion capture in [`addon.cpp`](addon.cpp).
**Reference:** [`reference/rcas`](reference/rcas/).

#### Volumetric fog

Volumetric fog is implemented through game-specific shader replacements, with IS-FAST jitter and haze anti-aliasing available in supported variants. The game-specific constant-buffer layouts and shader hooks are kept with each game's shader.

**Code:** [`games/sora1st/volfog`](games/sora1st/volfog/), [`games/sora2nd/volfog`](games/sora2nd/volfog/), [`games/kai/volfog`](games/kai/volfog/), [`games/daybreak2/volfog`](games/daybreak2/volfog/), controls in [`addon.cpp`](addon.cpp).

#### Fog color correction

Fog Color Correction adjusts the fog contribution in supported game lighting shaders. Its controls are passed through the add-on shader-injection data.

**Code:** game lighting and fog shaders in [`kai`](games/kai/), [`sora1st`](games/sora1st/), [`sora2nd`](games/sora2nd/), settings in [`addon.cpp`](addon.cpp) and fields in [`shared.h`](shared.h).

#### Character shadowing

Character Shadowing adds a camera-space contact pass and combines its result in supported character-lighting shaders. The mode and input resources are handled by the add-on and per-game lighting replacements.

**Code:** [`addon.cpp`](addon.cpp), [`shadows`](customshaders/shadows/), [`games/sora1st/lighting`](games/sora1st/lighting/), [`games/sora2nd/lighting`](games/sora2nd/lighting/), [`games/kai/charlighting`](games/kai/charlighting/), [`games/daybreak2/char`](games/daybreak2/char/).

#### Game GPU optimizations

The Optimizations tab hosts the in-memory Debug Log, Copy Report, and 1-click Deep Frame Profiler diagnostics, plus hashless cross-game `fdk::` engine optimizations: Shadow Static-Cascade Cache, Zero-CPU OM/VP State Cache & Redundant Clear Elimination, Zero-Copy Virtual RT Aliasing, Hardware Texture Copies, Shadow Depth-Only Raster, G-Buffer Early-Z, and Lighting Shader Specialization. With Debug Log On, Copy Report copies all active optimization counters and per-pass GPU/CPU timings to the Windows clipboard without touching disk.

**Code:** [`falcom_opt/opt_report.hpp`](falcom_opt/opt_report.hpp), [`falcom_opt/opt_state_cache.hpp`](falcom_opt/opt_state_cache.hpp), [`falcom_opt/opt_shadow_cache.hpp`](falcom_opt/opt_shadow_cache.hpp), [`falcom_opt/opt_rt_alias.hpp`](falcom_opt/opt_rt_alias.hpp), [`falcom_opt/opt_hardware_copies.hpp`](falcom_opt/opt_hardware_copies.hpp), [`falcom_opt/opt_timer.hpp`](falcom_opt/opt_timer.hpp), [`falcom_opt/opt_shadow_raster.hpp`](falcom_opt/opt_shadow_raster.hpp), [`falcom_opt/opt_lighting_spec.hpp`](falcom_opt/opt_lighting_spec.hpp), [`falcom_opt/opt_gbuffer.hpp`](falcom_opt/opt_gbuffer.hpp), [`falcom_opt/opt_deep_profile.hpp`](falcom_opt/opt_deep_profile.hpp), [`falcom_opt/findings.md`](falcom_opt/findings.md).

#### Character outline

The character-outline replacement adjusts the Sora 2nd outline pixel shader. Its shader is grouped with other Sora 2nd character passes.

**Code:** [`games/sora2nd/char`](games/sora2nd/char/).

#### Kai hero light

The hero-light feature identifies configured player lights in Kai's light records and patches their contribution. The player-light mapping and patching logic are explicit rather than tied to a shader hash.

**Code:** [`kai_hero_light.hpp`](kai_hero_light.hpp), [`kai_player_light_table.h`](kai_player_light_table.h), settings and light-data handling in [`addon.cpp`](addon.cpp).

#### BRDF improvements

Supported lighting shaders can blend in Hammon diffuse, multiscattering GGX specular, and roughness/highlight limits. These are game-lighting replacements, not a standalone post-process.

**Code:** [`games/sora1st/lighting`](games/sora1st/lighting/), [`games/sora2nd/lighting`](games/sora2nd/lighting/), [`games/kai/lighting`](games/kai/lighting/), [`reference/brdf.hlsli`](reference/brdf.hlsli).

#### Foliage shader replacements

Game-specific foliage shaders adjust alpha-tested, static, and moving foliage materials. This material shading work is separate from world ray-tracing admission and geometry updates.

**Code:** [`games/sora1st/foliage`](games/sora1st/foliage/), [`games/sora2nd/foliage`](games/sora2nd/foliage/), [`games/kai/foliage`](games/kai/foliage/), world path: [`world/bvh`](world/bvh/).

#### Foliage grass AO

A shared helper applies a root-to-tip occlusion gradient to supported grass and clutter shaders. Its base, tip, and curve values are passed through shader-injection data.

**Code:** [`foliage/grass_ao.hlsli`](customshaders/foliage/grass_ao.hlsli), including shaders in [`games/kai/foliage`](games/kai/foliage/) and [`games/sora1st/foliage`](games/sora1st/foliage/).

#### Shadow-map filtering

Game-specific shadow shaders adjust filtering and shadow response while preserving the game's shadow-map passes. Sora shadow shaders and Kai's PCSS shader are kept with their respective game lighting code.

**Code:** [`games/sora1st/shadow`](games/sora1st/shadow/), [`games/sora2nd/shadow`](games/sora2nd/shadow/), [`games/kai/lighting/pcss_0x30190562.ps_5_0.hlsl`](games/kai/lighting/pcss_0x30190562.ps_5_0.hlsl), settings and hooks in [`addon.cpp`](addon.cpp).

#### Game SSAO shader replacements

These replace or modify the games' existing SSAO and combined character-shadow pixel shaders. They are separate from the standalone GTVBAO compute passes.

**Code:** [`games/sora1st/ssao`](games/sora1st/ssao/), [`games/sora2nd/ssao`](games/sora2nd/ssao/), lighting-resource capture in [`addon.cpp`](addon.cpp).

#### Sky shader replacement

The Sora 1st sky pass has a game-specific pixel-shader override. Its shader is isolated from screen-space reflection and dynamic-cubemap code.

**Code:** [`games/sora1st/sky`](games/sora1st/sky/).

#### Extended Shadows (raster point-light cube shadow maps)

Extended Shadows renders depth cube maps for up to 64 nearby unshadowed point lights without ray tracing, and measures the game's shadow passes and lamp buffers (on Sora 1st, Sora 2nd and Kai): each light-view shadow draw is re-issued with `cb_shadow` replaced by an identity matrix through a geometry shader that culls by light radius and fans out to a D16 cube array, depth-only with Light Clearance folded into the near plane. Static casters are captured per draw from both those static shadow maps and opaque rigid camera G-buffer draws (`CubeFanoutCameraGS` unprojecting `cb_scene.viewProjInv_g`), cached and frame-budgeted so steady frames re-issue nothing, while dynamic casters update at most 16 slots per frame (nearest 8 plus 8 round-robin far). The lighting shaders' point-light loops match each lamp to a cube slot by position and apply a cube shadow filtered by hardware `SampleCmpLevelZero` PCF (deep-umbra early-out, distance-scaled sample LOD, cross-face bilinear taps, contact-hardening or fixed radius), fading in per slot and out with camera distance; forward-lit character pixels are scaled by the shadowed luminance share of their lamp term, and `Character Dynamic Shadows` (`Environment Only` default, `Other Characters Only`, `Full Self-Shadow`) selects which layers reach them through `CubeLightConstants::clearance.w`.

**Code:** [`extended_shadows_diag.hpp`](extended_shadows_diag.hpp), [`customshaders/shadows/extended_point_shadows.hlsli`](customshaders/shadows/extended_point_shadows.hlsli), [`games/sora2nd/lighting/lighting_0xCA3D8596.ps_5_0.hlsl`](games/sora2nd/lighting/lighting_0xCA3D8596.ps_5_0.hlsl), [`games/sora1st/lighting/lighting_0xFDAAF80E.ps_5_0.hlsl`](games/sora1st/lighting/lighting_0xFDAAF80E.ps_5_0.hlsl), [`games/kai/lighting/lighting_0x430ED091.ps_5_0.hlsl`](games/kai/lighting/lighting_0x430ED091.ps_5_0.hlsl), [`games/kai/lighting/lightingsoft_0xF6C55E5F.ps_5_0.hlsl`](games/kai/lighting/lightingsoft_0xF6C55E5F.ps_5_0.hlsl), settings in [`addon.cpp`](addon.cpp).
**Inputs:** light-view shaders classified with [`world/contract/shader_contract.hpp`](world/contract/shader_contract.hpp); lamp records from t11/t12 as laid out in [`world/game_lights.hpp`](world/game_lights.hpp); the Sora 1st, Sora 2nd and Kai lighting draws take `CubeLightConstants` at b9, the merged static + dynamic cube depth array at t41, a per-frame t11 record index → cube slot table at t43 (0 = table not built, so the shaders match slots by position), and the hardware comparison sampler at s10; the filter rotation reads the IS-FAST volume at t35.

## Shared game resources

The addon captures resources from specific game shader bindings and draw events; a register number alone is not enough to identify a resource. Capture and validation logic is in [`addon.cpp`](addon.cpp) and [`world/capture`](world/capture/).

| Resource | Where the addon gets it | Main consumers and tracing pointers |
|---|---|---|
| Scene depth | Captured from a recognized lighting shader's depth SRV: t4 in Sora shaders and t3 in Kai shaders. Binding constants and hash-gated capture are in [`addon.cpp`](addon.cpp); world lifetime/size tracking is in [`world/capture/depth_source.hpp`](world/capture/depth_source.hpp). | World ray tracing, GTVBAO/VBGI, CORTAO, contact shadows, and depth-aware temporal validation. Other passes may bind their own depth input; check that pass's shader and hook. |
| G-buffer normal | Captured from t1 (`mrtTexture0`) on recognized lighting shaders. The game resource is held in add-on state and bound to passes that need surface orientation. | GTVBAO/VBGI, CORTAO, contact shadows, and edge-aware filters. Search `captured_mrt_normal_srv` in [`addon.cpp`](addon.cpp). |
| Vanilla SSAO | Captured from t5 for Sora or t4 for Kai on the recognized lighting shader. This lets replacement/composite paths inspect or preserve the game's AO input. | GTVBAO/CORTAO activation and the game-specific lighting paths. See the register constants and `captured_ssao_srv` in [`addon.cpp`](addon.cpp). |
| Scene constants (`cb_scene`) | Captured from b0 on lighting draws; draw-time values and ranges are tracked rather than assuming one stable buffer offset. | Camera transforms and reconstruction in world effects, shadow/fog passes, and game shader replacements. See [`world/capture/cb_tracking.hpp`](world/capture/cb_tracking.hpp), [`world/capture/cb_value_tracker.hpp`](world/capture/cb_value_tracker.hpp), and `captured_scene_cbv` in [`addon.cpp`](addon.cpp). |
| Motion vectors: G-buffer RTV4 | Captured from the engine's RTV4 during render-target binding. `MBMotionRtv4Ensure` validates it, creates an add-on-owned SRV, and checks that dimensions match depth before world temporal passes use it. | GTVBAO/VBGI, Unified PT temporal reuse, and the default motion-blur input. If it conflicts with TAA t3, world temporal reuse is rejected; see `UpdateRtMotion` in [`addon.cpp`](addon.cpp). |
| Motion vectors: TAA t3 | Captured from t3 only on recognized Sora TAA shader draws; this resource is not assumed ready before lighting. | Custom TAA, motion-adaptive RCAS, and the optional Sora motion-blur input. Kai motion blur uses RTV4. See the t3 capture in [`addon.cpp`](addon.cpp), [`taa_reproject.hlsli`](customshaders/taa/taa_reproject.hlsli), and RCAS/motion-blur dispatch setup there. |
| World geometry and transforms | Draw callbacks and per-command-list SRV/constant-buffer tracking observe game vertex/index buffers, instance data, and draw-time transforms. The pool and scene builders copy/convert admitted data into add-on-owned CPU/GPU structures. | World BVH and DXR paths. Start at [`world/capture/draw_census.hpp`](world/capture/draw_census.hpp), [`world/capture/cb_tracking.hpp`](world/capture/cb_tracking.hpp), [`world/bvh/bvh_pool.hpp`](world/bvh/bvh_pool.hpp), and [`world/rt12`](world/rt12/). |
| Sora 2nd lighting and RTXDI inputs | The lighting callback gathers depth, normal, scene constants, color, MRT material buffers, motion, tiled-light indices, local-light records, and deferred data. It validates and packs these views for the separate D3D12 path. | Unified PT scene/light-table transfer and final shading. Follow input assembly in [`addon.cpp`](addon.cpp), resource transfer in [`world/rt12/rt12_rtxdi_transfer.hpp`](world/rt12/rt12_rtxdi_transfer.hpp), and shader input contracts in [`world/rtxdi`](world/rtxdi/). |
| Local-light records | The Sora 2nd lighting path exposes `dynamicLights_g` and `lightIndices_g`; the RTXDI input bridge snapshots the game data for its D3D12 work. | RTXDI direct-light sampling and the game lamp layouts in [`world/game_lights.hpp`](world/game_lights.hpp). Kai hero-light records are handled separately by [`kai_hero_light.hpp`](kai_hero_light.hpp) and the Kai lighting path. |
| IS-FAST blue noise | The precomputed `fast_noise_ea.dds` data is embedded in [`fast_noise_ea.h`](fast_noise_ea.h), so no external game-folder texture is needed. Add-on helpers create/bind the texture for features that opt in. | Contact shadows, DoF, fog, VBGI/GTVBAO, SSR, shadows, and other sampling passes; search `isfast_noise_srv` and `IS-FAST` in [`addon.cpp`](addon.cpp) for a consumer's exact binding. |
| Effect histories and intermediate outputs | Allocated by the effect that owns them; they are not game-provided textures. Per-feature resource headers define their formats, lifetime, and ping-pong/history slots. | See `*_resources.hpp` beside each world effect, [`world/compute/compute_resources.hpp`](world/compute/compute_resources.hpp) for the shared pass layout, [`world/denoise/denoise.hpp`](world/denoise/denoise.hpp) for shared denoising resources, [`world/shaders/world_svgf_upsample.cs_5_0.hlsl`](world/shaders/world_svgf_upsample.cs_5_0.hlsl) for the shared upsample, and each effect's resource setup in [`addon.cpp`](addon.cpp). |

### Motion vectors versus camera reprojection

Do not assume every temporal effect samples the same motion texture. World temporal effects, including RTXDI paths, use validated RTV4; motion blur can select RTV4 or TAA t3, and RCAS reads TAA t3 for motion-adaptive sharpening. SSR shader variants reproject with previous view/projection constants, so they do not consume either shared motion texture for that step.

## Reference library

General papers, research notes, and reference implementations are grouped under [`reference`](reference/) and [`SSR`](customshaders/SSR/). Each technique entry above points to its specific source or license when one is tracked; game shader evidence is under [`world/reference`](world/reference/) and [`world/research`](world/research/).

## Where to continue

- Read [`AGENTS.md`](AGENTS.md) for the required workflow, scope rules, and the README maintenance rules.
- Read [`world/docs/ROADMAP.md`](world/docs/ROADMAP.md) for current world-ray-tracing state, open work, invariants, and subsystem design notes; [`world/docs/HISTORY.md`](world/docs/HISTORY.md) preserves prior decisions and evidence.
- Read [`settings_ui.h`](settings_ui.h) for settings categories and [`addon.cpp`](addon.cpp) for feature registration, resource capture, and dispatch wiring.

This README is a navigation and data-flow index, not a status log or a replacement for subsystem documentation.
