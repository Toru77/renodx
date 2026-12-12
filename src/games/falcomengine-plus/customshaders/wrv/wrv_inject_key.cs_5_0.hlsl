// WRV Tier-3 inject key variant (M3.10).
//
// The same pass as wrv_inject_gbuf.cs_5_0.hlsl with WRV_INJECT_KEY set: after the shared early-outs it only
// InterlockedMins this texel's key into every Tier-3 voxel it covers, so the inject pass can let exactly one radiance
// texel write each voxel. u0 is the R32_UINT key volume; there is no radiance output. The add-on dispatches this once per
// frame before inject and falls back to the no-key path when it or its volume failed to create.

#define WRV_INJECT_KEY 1

#include "wrv_inject_gbuf.cs_5_0.hlsl"
