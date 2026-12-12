// WRV reflection world-cache reprojection key variant (M3.18).
//
// The same pass as wrv_refl_cache_reproject.cs_5_0.hlsl with WRV_REFL_CACHE_REPROJECT_KEY set: it only InterlockedMins
// each old texel's target texel with its distance from the camera, so the resolve pass can let exactly one surface write
// each texel of the reprojected set. u0 is the R32_UINT key array; there is no colour or position output. The add-on
// dispatches this once before the resolve and skips both when either shader failed to create.

#define WRV_REFL_CACHE_REPROJECT_KEY 1

#include "wrv_refl_cache_reproject.cs_5_0.hlsl"
