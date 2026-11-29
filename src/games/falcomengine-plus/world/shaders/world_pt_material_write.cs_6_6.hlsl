#define PT_COMMON_PASS 0
#define SHARC_UPDATE 0
#include "world_pt_common.hlsli"
// Material cache (M3): g_mat_mode 1 zeroes every entry; 2 ages every unlocked entry and evicts it at age 15 (A22 M1);
// 0 writes every pixel whose cell is missing and refreshes existing cells from one pixel per rate x rate block (A22.1).
[numthreads(128, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (g_mat_mode == 1u) {
    if (id.x < g_mat_capacity) {
      const uint base = id.x * 4u;
      g_pt_material_keys[id.x] = 0;
      g_pt_material_values[base] = 0; g_pt_material_values[base + 1u] = 0; g_pt_material_values[base + 2u] = 0; g_pt_material_values[base + 3u] = 0;
      g_pt_learned_albedo[id.x] = uint2(0u, 0u);
    }
    // A50 M1: the calibration clears with the cache (the dispatch covers g_mat_capacity >= the albedo material count).
    // A61 P2a: all three uint4 of the 48-byte entry; a stale extra would apply learned scalars to a fresh material.
    uint calib_count;
    uint calib_stride;
    g_pt_atlas_calib.GetDimensions(calib_count, calib_stride);
    if (id.x < calib_count) {
      g_pt_atlas_calib[id.x].ratio = uint4(0u, 0u, 0u, 0u);
      g_pt_atlas_calib[id.x].mean = uint4(0u, 0u, 0u, 0u);
      g_pt_atlas_calib[id.x].extra = uint4(0u, 0u, 0u, 0u);
    }
    return;
  }
  if (g_mat_mode == 2u) {
    // Value word 3 bits 27-30 hold the entry's age in eviction steps; the write pass stores age 0.
    // SharcCommon.h:134 sets HASH_GRID_LIMIT_EMPTY_SLOTS = 2: an eviction hole can shadow a later entry; the re-insert fills the hole and the stale copy ages out.
    // A52: coarse and far cells age on every fourth eviction step (pt_rt12 runs one every 32 frames, about 1920 frames
    // off-screen); the clear above still drops them with the cache.
    if (id.x < g_mat_capacity && g_pt_material_keys[id.x] != 0) {
      const uint level = uint(g_pt_material_keys[id.x] >> HASH_GRID_LEVEL_BIT_OFFSET) & HASH_GRID_LEVEL_BIT_MASK;
      if (level != kPtMaterialFine && ((g_frame >> 5) & 3u) != 0u) return;
      const uint base = id.x * 4u;
      const uint w = g_pt_material_values[base + 3u];
      if ((w & 0x80000000u) != 0u) return;
      const uint age = ((w >> 27) & 15u) + 1u;
      if (age == 15u) {
        g_pt_material_keys[id.x] = 0;
        g_pt_material_values[base] = 0; g_pt_material_values[base + 1u] = 0; g_pt_material_values[base + 2u] = 0; g_pt_material_values[base + 3u] = 0;
      } else {
        g_pt_material_values[base + 3u] = (w & ~(15u << 27)) | (age << 27);
      }
    }
    return;
  }
  const uint2 pixel = uint2(id.x % g_size.x, id.x / g_size.x);
  if (pixel.y >= g_size.y) return;
  const uint rate = max(g_mat_rate, 1u);
  const uint phase = g_frame % (rate * rate);
  const bool refresh = all(pixel % rate == uint2(phase % rate, phase / rate));
  RtxdiSurfaceResult surface;
  if (!PtLoadSurface(pixel, surface)) return;
  const float3 cache_position = PtMaterialCachePosition(surface.world_position, surface.shading_normal);
  const float3 key_normal = PtMaterialKeyNormal(surface.shading_normal);
  const PtMaterial sample = PtGBufferMaterial(pixel);
  // A52: the fine and coarse cells (A53: the fine cell only within kPtMaterialFineWriteDistance, the far cell beyond
  // kPtMaterialFarWriteDistance, so a far cell exists before PtCacheMaterial needs it) of the pixel, each on the same
  // cadence: a missing cell is written at once, an existing one is refreshed from one pixel per rate x rate block.
  const float camera_distance = length(surface.world_position - g_sharc_camera);
  const uint first_level = camera_distance > kPtMaterialFineWriteDistance ? kPtMaterialCoarse : kPtMaterialFine;
  const uint last_level = camera_distance > kPtMaterialFarWriteDistance ? kPtMaterialFar : kPtMaterialCoarse;
  for (uint level = first_level; level <= last_level; ++level) {
    const HashGridParameters grid = PtMaterialGrid(level, cache_position);
    uint64_t key;
    if (!refresh) {
      const uint found = HashGridFindEntry(PtMaterialData(), cache_position, key_normal, grid, key);
      if (found != HASH_GRID_INVALID_CACHE_INDEX && ((PtReadMaterial(found).w >> 24) & 1u) != 0u) continue;
    }
    uint index;
    if (!HashGridInsertEntry(PtMaterialData(), cache_position, key_normal, grid, key, index)) continue;
    const uint base = index * 4u;
    uint previous;
    InterlockedOr(g_pt_material_values[base + 3u], 0x80000000u, previous);
    if ((previous & 0x80000000u) != 0u) {
      PtCount(3u);
      continue;
    }
    DeviceMemoryBarrier();
    const uint4 old = uint4(g_pt_material_values[base], g_pt_material_values[base + 1u],
                            g_pt_material_values[base + 2u], previous);
    PtMaterial m = sample;
    float3 normal = surface.shading_normal;
    if (((old.w >> 24) & 1u) != 0u) {
      const PtMaterial o = PtUnpackMaterial(old);
      m.albedo = lerp(o.albedo, sample.albedo, 0.25);
      m.roughness = lerp(o.roughness, sample.roughness, 0.25);
      m.f0 = lerp(o.f0, sample.f0, 0.25);
      m.spec_scale = lerp(o.spec_scale, sample.spec_scale, 0.25);
      m.lamp_scale = lerp(o.lamp_scale, sample.lamp_scale, 0.25);
      m.glow_mul = lerp(o.glow_mul, sample.glow_mul, 0.25);
      m.emissive_unlit = lerp(o.emissive_unlit, sample.emissive_unlit, 0.25);
      const float3 blended = lerp(o.normal, surface.shading_normal, 0.25);
      if (dot(blended, blended) > 1e-4) normal = blended;
    }
    const uint4 packed = PtPackMaterial(m, normal);
    g_pt_material_values[base] = packed.x;
    g_pt_material_values[base + 1u] = packed.y;
    g_pt_material_values[base + 2u] = packed.z;
    DeviceMemoryBarrier();
    uint ignored;
    InterlockedExchange(g_pt_material_values[base + 3u], packed.w, ignored);
    PtCount(4u);
  }
}
