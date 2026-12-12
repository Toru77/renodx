// WRV amortized slice relight, voxel temporal blend variant (M3.9).
//
// The same pass as wrv_relight.cs_5_0.hlsl with WRV_VOXEL_BLEND set: a face texel already holding coverage takes a
// fraction of this slice's lighting, so a voxel's face no longer jumps when its relight slice returns. The empty-voxel
// clear stays a direct write. The add-on dispatches this variant only when D3D11 typed UAV loads are available and WRV
// Voxel Temporal Blend is below 1.00; the base file stays the direct write.

#define WRV_VOXEL_BLEND 1

#include "wrv_relight.cs_5_0.hlsl"
