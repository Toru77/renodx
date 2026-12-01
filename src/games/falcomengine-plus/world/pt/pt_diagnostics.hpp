#pragma once
#include <algorithm>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>
#include "../../../../utils/log.hpp"
#include "../bvh/bvh_pool.hpp"
#include "../contract/shader_registry.hpp"
#include "../rtxdi/rtxdi_state.hpp"
#include "pt_state.hpp"
namespace falcom_world::pt {
inline void SetPtDiagnosticCapture(bool enabled) {
  std::lock_guard lock(g_pt_event_mutex);
  const uint64_t previous = g_pt_capture_state.load();
  if (static_cast<bool>(previous & 1u) == enabled) return;
  if (enabled) {
    g_pt_event_next = 0u;
    g_pt_event_size = 0u;
    g_pt_event_overwritten = 0u;
  }
  g_pt_capture_state.store(((previous & ~uint64_t{1}) + 2u) | uint64_t{enabled});
}
inline bool PtDiagnosticCaptureEnabled() { return (g_pt_capture_state.load() & 1u) != 0u; }
inline void SyncPtDiagnosticCapture(bool enabled) {
  if (PtDiagnosticCaptureEnabled() != enabled) {
    SetPtDiagnosticCapture(enabled);
  }
}
inline void PtLogWarn(const std::string& text) {
  const uint64_t capture_state = g_pt_capture_state.load();
  if ((capture_state & 1u) != 0u) {
    RecordPtEvent(g_state.frame.load(std::memory_order_relaxed), text, capture_state);
  } else {
    renodx::utils::log::w(text);
  }
}
inline std::string SerializePtReport() {
  PtPanel p;
  {
    std::lock_guard lock(g_pt_panel_mutex);
    p = g_pt_panel;
  }
  std::ostringstream out;
  out << std::boolalpha;
  out << "reason: " << PtReasonName(p.reason) << "\n";
  out << "traced: " << p.frames[static_cast<uint32_t>(PtReason::Tracing)] << "\n";
  out << "lamps: " << p.lamps << "\n";
  static const char* resampling_names[] = {"None", "Temporal", "Spatial", "Temporal+Spatial"};
  out << "resampling: " << resampling_names[(std::clamp)(p.resampling_mode, 0u, 3u)]
      << " | direct: " << (p.direct_enabled ? "on" : "off")
      << " | light table: " << rtxdi::DiStatusName(static_cast<rtxdi::DiStatus>(p.light_table_status)) << "\n";
  out << "debug view: " << kRtxdiDebugViewNames[(std::min)(p.debug_view, PT_DEBUG_VIEW_FORWARD_REFLECTION)]
      << " | channel: "
      << ((p.debug_view == PT_DEBUG_VIEW_REFLECTION_WORLD || p.debug_view == PT_DEBUG_VIEW_FORWARD_REFLECTION)
              ? kPtReflWorldChannelNames[(std::min)(p.debug_channel, PT_REFL_WORLD_CHANNEL_GBUFFER_ALBEDO)]
              : kPtDebugChannelNames[(std::min)(p.debug_channel, PT_DEBUG_CHANNEL_INITIAL_VS_REUSED)])
      << "\n";
  out << "width: " << p.width << "\n";
  out << "height: " << p.height << "\n";
  out << "sparse requested mode: " << (!p.sparse_requested ? "off" : p.sparse_adaptive ? "adaptive" : "fixed") << "\n";
  out << "sparse reflections requested: " << p.sparse_reflections_requested << "\n";
  out << "sparse reflections effective: " << p.sparse_reflections_effective << "\n";
  out << "sparse effective levels: " << (p.sparse_policy.dense_reason == PtSparseDenseReason::None ? p.sparse_policy.levels : 256u) << " / 256\n";
  out << "sparse dense reason: " << PtSparseDenseReasonName(p.sparse_policy.dense_reason) << "\n";
  out << "sparse counter available: " << p.gpu_available << "\n";
  out << "sparse sample active: " << p.sparse_sample_active << "\n";
  out << "sparse counter frame: " << p.gpu_frame << "\n";
  out << "sparse counter age: " << (static_cast<uint32_t>(g_state.frame.load()) - static_cast<uint32_t>(p.gpu_frame)) << "\n";
  out << "sparse selected: " << p.sparse_selected << "\n";
  out << "sparse valid: " << p.sparse_valid << "\n";
  out << "slot waits: " << p.waits << "\n";
  out << "max wait ms: " << p.wait_ms_max << "\n";
  out << "sharc on: " << p.sharc_on << "\n";
  out << "sharc clears: " << p.sharc_clears << "\n";
  out << "sharc last reason: " << p.sharc_clear_reason << "\n";
  out << "sharc capacity log2: " << p.sharc_capacity_log2 << "\n";
  out << "sharc downscale: " << p.sharc_downscale << "\n";
  out << "sharc window: " << p.sharc_window << "\n";
  out << "material on: " << p.mat_on << "\n";
  out << "material clears: " << p.mat_clears << "\n";
  out << "material last reason: " << p.mat_clear_reason << "\n";
  out << "material capacity log2: " << p.mat_capacity_log2 << "\n";
  out << "material rate: " << p.mat_rate << "\n";
  out << "gpu_exact: " << p.gpu_exact << "\n";
  out << "gpu_hits: " << p.gpu_hits << "\n";
  out << "gpu_misses: " << p.gpu_misses << "\n";
  out << "gpu_atlas_hits: " << p.gpu_atlas_hits << "\n";
  out << "gpu_atlas_cache_hits: " << p.gpu_atlas_cache_hits << "\n";
  out << "gpu_dynamic_lookups: " << p.gpu_dynamic_lookups << "\n";
  out << "gpu_unsliced_lookups: " << p.gpu_unsliced_lookups << "\n";
  out << "gpu_unsliced_shadow_only: " << p.gpu_unsliced_shadow_only << "\n";
  out << "gpu_unsliced_alpha: " << p.gpu_unsliced_alpha << "\n";
  out << "gpu_unsliced_no_uv: " << p.gpu_unsliced_no_uv << " (includes uv over cap; see atlas: uv over cap)\n";
  out << "gpu_unsliced_unmapped_key: " << p.gpu_unsliced_unmapped_key << "\n";
  out << "gpu_layered_modulated: " << p.gpu_layered_modulated << "\n";
  out << "gpu_calib_skip_low_samples: " << p.gpu_calib_skip_low_samples << "\n";
  out << "gpu_calib_skip_disagree: " << p.gpu_calib_skip_disagree << "\n";
  out << "gpu_calib_skip_layered: " << p.gpu_calib_skip_layered << "\n";
  out << "gpu_calib_scalar_only: " << p.gpu_calib_scalar_only << "\n";
  out << "gpu_learned_writes: " << p.gpu_learned_writes << "\n";
  out << "gpu_learned_static: " << p.gpu_learned_static << "\n";
  out << "gpu_learned_dynamic: " << p.gpu_learned_dynamic << "\n";
  out << "gpu_atlas_characters: " << p.gpu_atlas_characters << "\n";
  out << "gpu_gbuffer_rejected_character: " << p.gpu_gbuffer_rejected_character << "\n";
  out << "gpu_gbuffer_rejected_normal: " << p.gpu_gbuffer_rejected_normal << "\n";
  out << "gpu_gbuffer_rejected_layer: " << p.gpu_gbuffer_rejected_layer << "\n";
  bvh::PoolAlbedoGpuStats atlas;
  uint64_t refused_cap = 0u, refused_frame = 0u, refused_bytes = 0u, refused_type = 0u;
  uint64_t retries = 0u, uv_over_cap = 0u, live_sources = 0u;
  uint64_t uv_refresh_queued = 0u, uv_refresh_done = 0u, uv_refresh_mismatch = 0u, uv_refresh_skipped = 0u;
  uint64_t unready_freed = 0u, meshes_with_uvs = 0u, meshes_total = 0u;
  uint64_t meshes_with_normals = 0u, live_meshes_with_normals = 0u, normal_refresh_pool = 0u, normal_refresh_done = 0u;
  uint64_t normals_cpu_smooth = 0u, normals_vb = 0u;
  std::string normal0_verdicts;
  uint64_t sliced_freed = 0u, dead_textures = 0u, dead_freed = 0u;
  uint64_t mirror_reblits = 0u;  // A55 M3
  uint64_t jobs = 0u, can_blit_false = 0u, acquired = 0u, blit_ok = 0u, blit_fail = 0u, purged_unused = 0u,
           post_blit_freed = 0u;
  uint64_t planar_trait_draws = 0u, planar_fail_cb_offset = 0u, planar_fail_read = 0u, planar_fail_density = 0u,
           planar_fail_swizzle = 0u, planar_registered = 0u, planar_keys = 0u, multilayer_keys = 0u, planar_ready = 0u,
           planar_materials = 0u, multilayer_ready = 0u, multilayer_materials = 0u;
  {
    std::lock_guard lock(bvh::g_pool.mutex);
    atlas = bvh::g_pool.albedo_gpu;
    const bvh::PoolStats& stats = bvh::g_pool.stats;
    refused_cap = stats.albedo_refused_sources_cap;
    refused_frame = stats.albedo_refused_frame_cap;
    refused_bytes = stats.albedo_refused_bytes;
    refused_type = stats.albedo_refused_type;
    retries = stats.albedo_retries;
    uv_over_cap = stats.albedo_uv_over_cap;
    live_sources = stats.albedo_live_sources;
    uv_refresh_queued = stats.uv_refresh_queued;
    uv_refresh_done = stats.uv_refresh_done;
    uv_refresh_mismatch = stats.uv_refresh_mismatch;
    uv_refresh_skipped = stats.uv_refresh_skipped;
    unready_freed = stats.albedo_unready_freed;
    sliced_freed = stats.albedo_sliced_copies_freed;
    dead_textures = stats.albedo_dead_textures;
    dead_freed = stats.albedo_dead_freed;
    meshes_with_uvs = stats.albedo_meshes_with_uvs;
    meshes_total = stats.albedo_meshes_total;
    meshes_with_normals = stats.meshes_with_normals;
    live_meshes_with_normals = stats.live_meshes_with_normals;
    normal_refresh_pool = stats.normal_refresh_pool;
    normal_refresh_done = stats.normal_refresh_done;
    normals_cpu_smooth = stats.normals_cpu_smooth;
    normals_vb = stats.normals_vb;
    for (size_t v = 0; v < stats.normal_verdicts.size(); ++v) {
      normal0_verdicts += (v != 0u ? " " : "") + std::string(bvh::PoolNormalVerdictName(static_cast<bvh::PoolNormalVerdict>(v)))
                          + "=" + std::to_string(stats.normal_verdicts[v]);
    }
    jobs = stats.albedo_jobs;
    can_blit_false = stats.albedo_can_blit_false;
    acquired = stats.albedo_acquired;
    blit_ok = stats.albedo_blit_ok;
    mirror_reblits = stats.albedo_mirror_reblits;
    blit_fail = stats.albedo_blit_fail;
    purged_unused = stats.albedo_purged_unused;
    post_blit_freed = stats.albedo_post_blit_freed;
    planar_trait_draws = stats.planar_trait_draws;
    planar_fail_cb_offset = stats.planar_fail_cb_offset;
    planar_fail_read = stats.planar_fail_read;
    planar_fail_density = stats.planar_fail_density;
    planar_fail_swizzle = stats.planar_fail_swizzle;
    planar_registered = stats.planar_registered;
    planar_keys = static_cast<uint64_t>(bvh::g_pool.albedo_planar_keys.size());
    multilayer_keys = static_cast<uint64_t>(bvh::g_pool.albedo_multilayer_keys.size());
    planar_ready = stats.planar_ready;
    planar_materials = stats.planar_materials;
    multilayer_ready = stats.multilayer_ready;
    multilayer_materials = stats.multilayer_materials;
  }
  out << "atlas: sources " << atlas.sources << "; slices " << atlas.slices_used << "/" << atlas.slices_total << " @" << atlas.slice_size << "px"
      << "; materials " << atlas.materials_used << "/" << kAlbedoMaterials
      << "; keys " << atlas.keys_mapped << "; tlas_instances " << atlas.tlas_albedo_instances << " (alpha " << atlas.tlas_alpha_albedo_instances << ")" << "; characters " << atlas.character_keys << "/" << atlas.character_uses
      << "; copies " << atlas.copies << "; refused " << atlas.refused
      << "; cap_refused " << atlas.cap_refused_slices << "/" << atlas.cap_refused_materials
      << "; refused cap/frame/bytes/type " << refused_cap << "/" << refused_frame << "/" << refused_bytes << "/"
      << refused_type << "; retries " << retries << "; live " << live_sources << "/" << kAlbedoSourcesMax
      << "; uv over cap " << uv_over_cap << "; uv refresh " << uv_refresh_queued << "/" << uv_refresh_done << "/"
      << uv_refresh_mismatch << "/" << uv_refresh_skipped << "; unready freed " << unready_freed
      << "; sliced freed " << sliced_freed << "; dead textures " << dead_textures << "; dead freed " << dead_freed
      << "; jobs " << jobs << "; acquired " << acquired << "; blit ok/fail " << blit_ok << "/" << blit_fail
      << "; purged " << purged_unused << "; post-blit freed " << post_blit_freed << "; can_blit false "
      << can_blit_false
      << "; static meshes with UVs " << meshes_with_uvs << "/" << meshes_total
      << "; with normals " << meshes_with_normals << "/" << meshes_total << " (live " << live_meshes_with_normals
      << ", refreshed pool/live " << normal_refresh_pool << "/" << normal_refresh_done
      << "; cpu smooth/vb " << normals_cpu_smooth << "/" << normals_vb << "; normal0_verdicts " << normal0_verdicts << ")\n";
  out << "planar: draws " << planar_trait_draws
      << "; fail offset/read/density/swizzle " << planar_fail_cb_offset << "/" << planar_fail_read << "/"
      << planar_fail_density << "/" << planar_fail_swizzle
      << "; registered " << planar_registered
      << "; keys " << planar_keys << "; ready " << planar_ready << "; materials " << planar_materials
      << "; multi-layer keys " << multilayer_keys << "; multi-layer ready " << multilayer_ready
      << "; multi-layer materials " << multilayer_materials << "\n";
  const auto forward_env = contract::SnapshotForwardEnv();
  out << "forward env: shaders " << forward_env.size() << "; hashes";
  for (const auto& info : forward_env) { out << " " << renodx::utils::log::AsHex(info.hash) << " [" << info.patch << "]"; }
  out << "\n";
  {
    // A55 M1: bindless albedo mirrors. A55 M3: the default albedo source; the legacy atlas is retired while they are used.
    std::shared_lock bindless_lock(g_bindless_albedo.mutex);
    const BindlessAlbedoStats& bindless = g_bindless_albedo.stats;
    uint32_t slots_used = 0u;
    uint32_t slots_quarantined = 0u;
    for (const BindlessSlotState state : g_bindless_albedo.slot_state) {
      slots_used += (state != BindlessSlotState::FREE ? 1u : 0u);
      slots_quarantined += (state == BindlessSlotState::RETIRED || state == BindlessSlotState::QUARANTINED ? 1u : 0u);
    }
    out << "bindless: supported " << (p.bindless_supported ? 1 : 0) << "; mirrors live "
        << g_bindless_albedo.mirror_of_texture.size() << "; created " << bindless.created << "; retired " << bindless.retired
        << " (destroyed " << bindless.retired_destroyed << ", unreferenced " << bindless.retired_unreferenced << ", reset "
        << bindless.retired_reset << ")"
        << "; slots " << slots_used << "/" << kBindlessAlbedoCapacity << " (quarantined " << slots_quarantined << ")"
        << "; vram " << bindless.vram_bytes << " B; mip cap "
        << kBindlessMipCaps[static_cast<size_t>(std::clamp(g_pt_bindless_mip_cap, 0.f, 3.f) + 0.5f)]
        << "; copies " << bindless.copies << "; rejected format " << bindless.rejected_format << "; immutable "
        << bindless.immutable_sources << "; create/handle/open failures " << bindless.create_failures << "/"
        << bindless.handle_failures << "/" << bindless.open_failures << "; capacity refused " << bindless.capacity_refused
        << "\n";
    out << "bindless transport: created shared " << bindless.created_shared << "; created staged " << bindless.created_staged
        << "; staging pending " << bindless.staging_pending << " (" << bindless.staging_bytes << " B); staging deferred "
        << bindless.staging_deferred << "; upload failures " << bindless.upload_failures << "; cooldown skipped "
        << bindless.cooldown_skipped << "; first failure format " << static_cast<uint32_t>(bindless.first_failure_format)
        << " hr 0x" << std::hex << static_cast<uint32_t>(bindless.first_failure_hr) << std::dec << "\n";
    out << "albedo mode: " << (p.bindless_active ? "bindless" : "legacy atlas") << " (setting " << g_pt_albedo_mode
        << "); lod bias " << g_pt_bindless_lod_bias << "; bindless hits " << p.gpu_bindless_hits << "; legacy hits "
        << p.gpu_legacy_hits << "; invalid slot " << p.gpu_bindless_invalid << "; mean lod "
        << (p.gpu_bindless_hits != 0u ? static_cast<double>(p.gpu_bindless_lod_sum) / (256.0 * p.gpu_bindless_hits) : 0.0)
        << "; water bindless/legacy/invalid " << p.water_bindless_hits << "/" << p.water_legacy_hits << "/"
        << p.water_bindless_invalid << "; water mean lod "
        << (p.water_bindless_hits != 0u ? static_cast<double>(p.water_bindless_lod_sum) / (256.0 * p.water_bindless_hits) : 0.0)
        << "\n";
    // A55 M3: dual reporting. The D3D11 legacy atlas is the same size as its D3D12 mirror (both 0 while retired).
    out << "legacy atlas: " << (p.legacy_atlas_retired ? "retired" : "active") << "; bindless capability "
        << g_pt_bindless_capability.load(std::memory_order_relaxed) << " (0 unknown, 1 unsupported, 2 supported)"
        << "; legacy vram " << 2u * p.legacy_atlas_bytes << " B (D3D11 + D3D12); bindless vram " << bindless.vram_bytes
        << " B; mirror re-blits " << mirror_reblits << "\n";
  }
  out << "refl ao: rays " << p.gpu_refl_ao_rays << "; occluded " << p.gpu_refl_ao_occluded << "; open "
      << p.gpu_refl_ao_open << "\n";
  out << "refl sun: rays " << p.gpu_refl_sun_rays << "; visible " << p.gpu_refl_sun_visible << "\n";
  out << "refl gi: rays " << p.gpu_refl_gi_rays << "; sharc " << p.gpu_refl_gi_sharc << "; nee "
      << p.gpu_refl_gi_nee << "\n";
  out << "refl lamp: rays " << p.gpu_refl_lamp_rays << "; visible " << p.gpu_refl_lamp_visible << "\n";
  out << "atlas calib: writes " << p.gpu_calib_writes << "; applied " << p.gpu_calib_applied << "; rejected "
      << p.gpu_calib_rejects << "; planar cache " << p.gpu_planar_cache_hits << "; steep planar "
      << p.gpu_planar_steep_rejects << "\n";
  out << "material cache hits: fine " << p.gpu_cache_fine_hits << "; coarse " << p.gpu_cache_coarse_hits << "; far "
      << p.gpu_cache_far_hits << "; emissive refl hits " << p.gpu_emissive_hits << "\n";
  out << "atlas calib: dark skips " << p.gpu_calib_dark_skips << "; mean tint applied " << p.gpu_mean_tint_applied
      << "; layered cache misses " << p.gpu_layered_cache_misses << "\n";
  out << "refl normal: gbuffer " << p.gpu_refl_normal_gbuffer << "; cache " << p.gpu_refl_normal_cache << "; vertex "
      << p.gpu_refl_normal_vertex << "; geo "
      << p.gpu_refl_normal_geo << "\n";
  out << "water trace: exact " << p.water_gpu_exact << "; misses " << p.water_gpu_misses << "; atlas " << p.water_atlas_hits
      << "; atlas cache " << p.water_atlas_cache_hits << "; calib applied " << p.water_calib_applied << "; layered cache "
      << p.water_planar_cache_hits << "; steep layered " << p.water_planar_steep_rejects << "; gi rays " << p.water_refl_gi_rays
      << "; sun rays " << p.water_refl_sun_rays << "; lamp rays " << p.water_refl_lamp_rays << "; cache fine/coarse/far "
      << p.water_cache_fine_hits << "/" << p.water_cache_coarse_hits << "/" << p.water_cache_far_hits << "; emissive "
      << p.water_emissive_hits << "; unsliced " << p.water_unsliced_lookups << " (shadow-only " << p.water_unsliced_shadow_only
      << ", alpha " << p.water_unsliced_alpha << ", no UV (incl. over-cap) " << p.water_unsliced_no_uv << ", unmapped key "
      << p.water_unsliced_unmapped_key << "); layered modulated " << p.water_layered_modulated << "; calib skips low/disagree/layered "
      << p.water_calib_skip_low_samples << "/" << p.water_calib_skip_disagree << "/" << p.water_calib_skip_layered
      << "; calib scalar only " << p.water_calib_scalar_only << "\n";
  out << "water learning: exact " << p.water_gpu_exact << ", mixed-layer exact " << p.water_mixed_exact
      << ", learned albedo writes " << p.water_learned_writes << ", calib ratio updates " << p.water_calib_learned
      << ", calib disagree " << p.water_calib_disagree << "\n";
  out << "gpu_lock_drops: " << p.gpu_lock_drops << "\n";
  out << "gpu_writes: " << p.gpu_writes << "\n";
  out << "gpu_frame: " << p.gpu_frame << "\n";
  out << "gpu_available: " << p.gpu_available << "\n";
  out << "initial_valid: " << p.gpu_initial_valid << "\n";
  out << "path_len2: " << p.gpu_path_len2 << "\n";
  out << "path_len3plus: " << p.gpu_path_len3plus << "\n";
  out << "nee_connected: " << p.gpu_nee_connected << "\n";
  out << "sharc_terminated: " << p.gpu_sharc_terminated << "\n";
  out << "sharc_terminal_rc: " << p.gpu_sharc_terminal_rc << "\n";
  out << "sharc_replay_rejected: " << p.gpu_sharc_replay_rejected << "\n";
  out << "d2_lamp: " << p.gpu_d2_lamp << "\n";
  out << "d2_sun: " << p.gpu_d2_sun << "\n";
  out << "shade_transmitted: " << p.gpu_shade_transmitted << "\n";
  out << "ao_rays: " << p.gpu_ao_rays << "\n";
  out << "ao_occluded: " << p.gpu_ao_occluded << "\n";
  const float ao_sky_visibility = p.gpu_ao_rays != 0u
      ? 100.0f * (1.0f - static_cast<float>(p.gpu_ao_occluded) / static_cast<float>(p.gpu_ao_rays)) : 100.0f;
  out << "ao_sky_visibility: " << ao_sky_visibility << "\n";
  out << "energy_len2: " << p.gpu_energy_len2 << "\n";
  out << "energy_len3: " << p.gpu_energy_len3 << "\n";
  out << "energy_len4_5: " << p.gpu_energy_len4_5 << "\n";
  out << "energy_len6plus: " << p.gpu_energy_len6plus << "\n";
  out << "sharc_first_hit_cached_lum: " << p.gpu_sharc_first_hit_cached_lum << "\n";
  out << "first_hit_traced_lum: " << p.gpu_first_hit_traced_lum << "\n";
  out << "temporal_selected: " << p.temporal_selected << "\n";
  out << "spatial_selected: " << p.spatial_selected << "\n";
  out << "history_valid: " << p.history_valid << "\n";
  out << "history_reason: " << p.history_reason << "\n";
  out << "material cell scale: " << g_pt_material_cell_scale << "\n";
  out << "samples: " << g_pt_samples << "\n";
  out << "regir requested: " << p.regir_requested << "\n";
  out << "regir active: " << p.regir_active << "\n";
  out << "regir uniform fallback: " << p.regir_fallback_reason << "\n";
  out << "regir per-hit main counts available: " << p.gpu_available << "\n";
  out << "regir main eligible calls: " << p.regir_eligible << "\n";
  out << "regir main lookup attempts: " << p.regir_lookups << "\n";
  out << "regir main valid-cell matches: " << p.regir_matches << "\n";
  out << "regir main misses: " << p.regir_misses << "\n";
  out << "regir main invalid headers: " << p.regir_invalid_headers << "\n";
  out << "regir main invalid slots: " << p.regir_invalid_slots << "\n";
  out << "regir main successful selections: " << p.regir_selections << "\n";
  out << "regir main uniform fallback disabled: " << p.regir_fallback_disabled << "\n";
  out << "regir main uniform fallback key: " << p.regir_fallback_key << "\n";
  out << "regir main uniform fallback miss: " << p.regir_fallback_miss << "\n";
  out << "regir main uniform fallback header: " << p.regir_fallback_header << "\n";
  out << "regir main uniform fallback slots: " << p.regir_fallback_slots << "\n";
  for (uint32_t pass = 0u; pass < 2u; ++pass) {
    const char* pass_name = pass == 0u ? "main" : "water";
    for (uint32_t interval = 0u; interval < 4u; ++interval) {
      out << "pt " << pass_name << " interval " << interval << " valid: "
          << ((p.pt_interval_valid[pass] & (1u << interval)) != 0u) << "\n";
      if ((p.pt_interval_valid[pass] & (1u << interval)) != 0u) {
        out << "pt " << pass_name << " interval " << interval << " last ms: " << p.pt_interval_last_ms[pass][interval] << "\n";
        out << "pt " << pass_name << " interval " << interval << " average ms: " << p.pt_interval_average_ms[pass][interval] << "\n";
      }
    }
  }
  out << "regir owner generation: " << p.regir_owner_generation << "\n";
  out << "regir transfer configuration: " << p.regir_transfer_configuration << "\n";
  out << "regir counts available: " << p.regir_counts_available << "\n";
  if (p.regir_counts_available) {
    out << "regir counts frame: " << p.regir_counts_frame << "\n";
    out << "regir counts completion fence: " << p.regir_counts_fence << "\n";
    out << "regir registered cells: " << p.regir_cell_count << "\n";
    out << "regir rejected positions: " << p.regir_rejected_count << "\n";
    out << "regir overflow positions: " << p.regir_overflow_count << "\n";
    out << "regir valid cells: " << p.regir_valid_count << "\n";
  }
  out << "regir source frame: " << p.regir_frame << "\n";
  out << "regir transfer slot: " << p.regir_transfer_slot << "\n";
  out << "regir lamp count: " << p.regir_light_count << "\n";
  out << "regir source table fence: " << p.regir_source_fence << "\n";
  out << "regir build fence: " << p.regir_build_fence << "\n";
  out << "regir last-use fence: " << p.regir_last_use_fence << "\n";
  out << "max bounces: " << g_pt_max_bounces << "\n";
  out << "russian roulette: " << g_pt_russian_roulette << "\n";
  out << "roulette min bounce: " << g_pt_roulette_min_bounce << "\n";
  out << "ray max: " << g_pt_ray_max << "\n";
  out << "env bias: " << g_pt_env_bias << "\n";
  out << "char bias: " << g_pt_char_bias << "\n";
  out << "lamp clearance: " << g_pt_lamp_clearance << "\n";
  out << "sun casters: " << g_pt_sun_casters << "\n";
  out << "sky intensity: " << g_pt_sky_intensity << "\n";
  out << "intensity: " << g_pt_intensity << "\n";
  out << "local gi intensity: " << g_pt_local_gi_intensity << "\n";
  out << "sun gi intensity: " << g_pt_sun_gi_intensity << "\n";
  out << "char intensity: " << g_pt_char_intensity << "\n";
  out << "sharc enabled: " << g_pt_sharc_enabled << "\n";
  out << "sharc capacity log2 setting: " << g_pt_sharc_capacity_log2 << "\n";
  out << "accumulation frames: " << g_pt_sharc_accumulation_frames << "\n";
  out << "stale frames: " << g_pt_sharc_stale_frames << "\n";
  out << "scene scale: " << g_pt_sharc_scene_scale << "\n";
  out << "sharc downscale setting: " << g_pt_sharc_downscale << "\n";
  out << "sharc radiance scale: " << g_pt_sharc_radiance_scale << "\n";
  out << "sharc firefly clamp enabled: " << g_pt_sharc_firefly_clamp_enabled << "\n";
  out << "sharc firefly clamp: " << g_pt_sharc_firefly_clamp << "\n";
  out << "material enabled: " << g_pt_material_enabled << "\n";
  out << "material rate setting: " << g_pt_material_rate << "\n";
  out << "material cell scale setting: " << g_pt_material_cell_scale << "\n";
  out << "material capacity log2 setting: " << g_pt_material_capacity_log2 << "\n";
  out << "char roughness: " << g_pt_char_roughness << "\n";
  out << "char f0: " << g_pt_char_f0 << "\n";
  out << "reflection enabled: " << g_pt_reflection_enabled << "\n";
  out << "reflection on: " << (p.refl_on ? "true" : "false") << "\n";
  out << "reflection intensity: " << g_pt_reflection_intensity << "\n";
  out << "reflection roughness scale: " << g_pt_reflection_roughness_scale << "\n";
  out << "reflection sample clamp: " << g_pt_reflection_sample_clamp << "\n";
  out << "reflection clamp enabled: " << g_pt_reflection_clamp_enabled << "\n";
  out << "gi clamp enabled: " << g_pt_gi_clamp_enabled << "\n";
  out << "gi clamp: " << g_pt_gi_clamp << "\n";
  out << "reflection cap to one: " << g_pt_reflection_cap_to_one << "\n";
  out << "reflection uses sharc: " << g_pt_reflection_use_sharc << "\n";
  out << "reflection footprint test: " << g_pt_reflection_footprint << "\n";
  out << "water reflection bed test: " << g_pt_reflection_water_rule << "\n";
  out << "water surface on: " << (p.water_on ? "true" : "false") << "\n";
  out << "water surface reason: " << p.water_reason << "\n";
  out << "water surface pixels: " << p.gpu_water_pixels << "\n";
  out << "water surface traces: " << p.gpu_water_traces << "\n";
  out << "forward glass: exports " << p.forward_glass_exports << ", binds " << p.forward_glass_binds << ", skips rtv/size/uav "
      << p.forward_skip_targets << "/" << p.forward_skip_size << "/" << p.forward_skip_uav << ", gpu exported "
      << p.gpu_glass_exported << ", traced " << p.gpu_glass_traced << ", depth moved " << p.gpu_glass_depth_moved
      << ", unflagged " << p.gpu_glass_unflagged << " (front " << p.gpu_glass_unflagged_front << ", behind "
      << p.gpu_glass_unflagged - (std::min)(p.gpu_glass_unflagged_front, p.gpu_glass_unflagged) << "), normal checked "
      << p.gpu_glass_normal_checked << ", disagree " << p.gpu_glass_normal_disagree << "\n";
  out << "forward characters: exports " << p.forward_char_exports << ", gpu exported " << p.gpu_forward_exported << ", traced "
      << p.gpu_forward_traced << ", specular suppressed " << p.gpu_forward_suppressed << ", skips capture "
      << p.forward_skip_capture << ", late " << p.forward_skip_late << ", depth rejected "
      << p.gpu_forward_depth_rejected << "\n";
  out << "forward capture: draws " << p.forward_captured << ", refused " << p.forward_capture_refused << ", last reason "
      << p.forward_capture_reason << "\n";
  out << "forward replay: draws " << p.forward_replayed << " (frame " << p.forward_replay_frame_seen << ")\n";
  out << "water roughness: " << g_pt_reflection_water_roughness << "\n";
  out << "debug logging: " << PtDiagnosticCaptureEnabled() << "\n";
  std::vector<PtEvent> events;
  uint64_t overwritten = 0u;
  {
    std::lock_guard lock(g_pt_event_mutex);
    overwritten = g_pt_event_overwritten;
    const uint32_t oldest = (g_pt_event_next + kPtEventCapacity - g_pt_event_size) % kPtEventCapacity;
    for (uint32_t i = 0u; i < g_pt_event_size; ++i) {
      events.push_back(g_pt_events[(oldest + i) % kPtEventCapacity]);
    }
  }
  out << "overwritten events: " << overwritten << "\n";
  for (const PtEvent& e : events) {
    out << "event frame " << e.frame << ": " << e.text << "\n";
  }
  return out.str();
}
}  // namespace falcom_world::pt
