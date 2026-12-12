// WRV Tier-3 G-buffer injection, voxel temporal blend variant (M3.9).
//
// The same pass as wrv_inject_gbuf.cs_5_0.hlsl with WRV_VOXEL_BLEND set: a face texel already holding coverage takes a
// fraction of this frame's write instead of the full value, so a voxel that changes its winning radiance texel (M3.10's
// key) settles instead of taking the new value outright. The add-on dispatches this variant only when D3D11 typed UAV
// loads are available and WRV Voxel Temporal Blend is below 1.00; the base file stays the direct write.

#define WRV_VOXEL_BLEND 1

#include "wrv_inject_gbuf.cs_5_0.hlsl"
