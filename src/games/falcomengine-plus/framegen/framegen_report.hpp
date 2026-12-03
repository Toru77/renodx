#pragma once

// Frame generation diagnostics: the "Copy report" button's plain-text report (settings, presenter, inputs and the last
// frame's final-draw trace, camera tracking, DLSS-G, FSR FG, and the recent frame generation log), copied to the Windows
// clipboard so one paste carries everything.

#include <Windows.h>

#include <cstdint>
#include <format>
#include <shared_mutex>
#include <string>

#include "./framegen_camera.hpp"
#include "./framegen_passthrough.hpp"

namespace falcom_framegen::report {

inline void CopyReportToClipboard(const char* game) {
  std::string text = std::format("Falcom Engine+ frame generation report\ngame={} tick={}\n", game, GetTickCount64());
  {
    const std::shared_lock lock(passthrough::g_state.mutex);
    const auto& state = passthrough::g_state;
    const auto& status = state.status;
    const auto& inputs = state.inputs;
    text += std::format("[settings] mode={} dlssg_multiplier={} vsync={} view={} debug={}\n", passthrough::g_framegen_mode,
                        passthrough::g_dlssg_multiplier, passthrough::g_presenter_vsync, passthrough::g_presenter_view,
                        passthrough::g_framegen_debug);
    text += std::format("[game] frame_ms={:.3f} game_gpu_ms={:.3f} between_ms={:.3f} timer_failed={}\n",
                        status.game_frame_ms, status.game_gpu_ms, status.game_between_ms, state.game_timer_failed);
    text += std::format("[presenter] reason={} size={}x{} format={} color_space={} presented={} last_hr=0x{:08x} failure='{}' "
                        "failed={} swapchain_streamline={} swapchain_ffx={} child_hwnd={} game_hwnd={} skip_game_present={} "
                        "game_presents_skipped={} present_hook_failure='{}'\n",
                        passthrough::ReasonName(status.reason), status.width, status.height, static_cast<uint32_t>(status.format),
                        static_cast<uint32_t>(status.color_space), status.presented_frames, status.last_hr, status.failure,
                        state.failed, state.swapchain_from_streamline, state.swapchain_from_ffx,
                        static_cast<const void*>(state.child_hwnd), static_cast<const void*>(state.game_hwnd),
                        passthrough::g_skip_game_present >= 0.5f, passthrough::g_game_presents_skipped.load(),
                        status.present_hook_failure);
    text += std::format("[inputs] hudless_replays={} frames_without_final_draw={} frames_without_tonemap={} replay='{}' "
                        "depth={}x{} format={} source_format={} motion={}x{} format={} generation={} inputs_hr=0x{:08x} "
                        "inputs_failure='{}' compute_failure='{}' hudless_capture={} direct_replays={} snapshot_buffers={} "
                        "snapshot_bytes={}\n",
                        status.hudless_replays, status.frames_without_final_draw, status.frames_without_tonemap,
                        status.replay_detail, status.depth_width, status.depth_height, static_cast<uint32_t>(status.depth_format),
                        static_cast<uint32_t>(status.depth_source_format), status.motion_width, status.motion_height,
                        static_cast<uint32_t>(status.motion_format), inputs.generation, status.inputs_hr, status.inputs_failure,
                        status.compute_failure, (passthrough::g_hudless_direct >= 0.5f ? "direct" : "copy"),
                        status.hudless_direct_replays, status.hudless_snapshot_buffers, status.hudless_snapshot_bytes);
    text += std::format("[final draw] seen={} draws_after_final={} indexed={} count={} instances={} first={} vertex_offset={} "
                        "rtv_format={} srv_format={} viewport={}x{}+{},{} present_bound rtv={} srv={} ps={} back_buffer=0x{:x} "
                        "tonemap_target=0x{:x} draws_after_tonemap={} traced={}\n",
                        inputs.last_final_seen, inputs.last_draws_after_final, inputs.last_final_args.indexed,
                        inputs.last_final_args.count, inputs.last_final_args.instance_count, inputs.last_final_args.first,
                        inputs.last_final_args.vertex_offset, static_cast<uint32_t>(inputs.last_final_rtv_format),
                        static_cast<uint32_t>(inputs.last_final_srv_format), inputs.last_final_viewport.Width,
                        inputs.last_final_viewport.Height, inputs.last_final_viewport.TopLeftX, inputs.last_final_viewport.TopLeftY,
                        inputs.last_present_rtv_bound, inputs.last_present_srv_bound, inputs.last_present_ps_bound,
                        inputs.last_back_buffer, inputs.last_tonemap_target, inputs.last_draws_after_tonemap,
                        inputs.last_trace_count);
    const auto append_trace = [&text](const std::array<passthrough::TraceDraw, passthrough::TRACE_DRAW_LIMIT>& trace,
                                      uint32_t count, uint64_t back_buffer, uint64_t tonemap_target) {
      for (uint32_t index = 0u; index < count; ++index) {
        const passthrough::TraceDraw& draw = trace[index];
        const char* const target_name =
            (draw.target == back_buffer ? " (back buffer)" : (draw.target == tonemap_target ? " (tonemap target)" : ""));
        text += std::format("  draw {} ps=0x{:08x} rt=0x{:x}{} t0=0x{:x}{}{}\n", draw.ordinal, draw.pixel_hash, draw.target,
                            target_name, draw.source, (draw.source == tonemap_target ? " (tonemap target)" : ""),
                            (draw.final_candidate ? " FINAL" : ""));
      }
    };
    append_trace(inputs.last_trace, inputs.last_trace_count, inputs.last_back_buffer, inputs.last_tonemap_target);
    text += std::format("[first draws after tonemap] traced={} hudless_source=0x{:x}\n", inputs.last_head_count,
                        inputs.hudless_source);
    append_trace(inputs.last_head_trace, inputs.last_head_count, inputs.last_back_buffer, inputs.last_tonemap_target);
    text += std::format("[last replay failure] '{}' frame={} reason='{}' draws_after_final={} draws_after_tonemap={} "
                        "back_buffer=0x{:x} tonemap_target=0x{:x} traced={}\n",
                        status.last_replay_failure, state.replay_failure.frame, state.replay_failure.reason,
                        state.replay_failure.draws_after_final, state.replay_failure.draws_after_tonemap,
                        state.replay_failure.back_buffer, state.replay_failure.tonemap_target,
                        state.replay_failure.trace_count);
    append_trace(state.replay_failure.trace, state.replay_failure.trace_count, state.replay_failure.back_buffer,
                 state.replay_failure.tonemap_target);
    text += std::format("[rate] real_fps={:.1f} output_fps={:.1f} view={} hudless_presented={} motion={} overlay_open={} "
                        "presenter_wait_pending={} hudless_input={} present_cpu_ms={:.2f} jitter={} difference_presented={} "
                        "slot_wait={} slot_wait_ms={:.3f}\n",
                        status.real_fps, status.output_fps,
                        (passthrough::g_presenter_view >= 1.5f
                             ? "difference"
                             : (passthrough::g_presenter_view >= 0.5f ? "hudless" : "frame")),
                        status.hudless_presented, (passthrough::g_motion_reversed >= 0.5f ? "reversed" : "game"),
                        passthrough::g_overlay_open.load(), status.presenter_wait_pending,
                        (passthrough::g_hudless_input >= 0.5f), status.present_cpu_ms,
                        (passthrough::g_motion_jittered >= 0.5f ? "jittered" : "unjittered"), status.difference_presented,
                        (passthrough::g_slot_wait_gpu >= 0.5f ? "gpu" : "cpu"), status.slot_wait_ms);
    text += std::format("[gpu] inputs_ms={:.3f} hudless_ms={:.3f} present_work_ms={:.3f} presenter_copy_ms={:.3f} "
                        "presentation={} timer_failed={} presenter_timestamps_failed={} media_qi=0x{:08x} media_stats=0x{:08x} "
                        "frame_stats=0x{:08x}\n",
                        status.gpu_span_ms[0], status.gpu_span_ms[1], status.gpu_span_ms[2], status.gpu_presenter_copy_ms,
                        passthrough::CompositionModeName(status.composition_mode), state.gpu_timer_failed,
                        state.presenter.timestamps_failed, status.media_query_hr, status.media_statistics_hr,
                        status.frame_statistics_hr);
    text += std::format("[dlssg] reason={} streamline_attempted={} ready={} streamline_failure='{}' on={} complete_streak={} "
                        "incomplete_streak={} frames_max={} dynamic={} last_presented={} generated_presents={} status=0x{:x} "
                        "result={} failure='{}' reflex_low_latency={} ui_recomposition={} ui_tagged={} "
                        "mfg_arch=0x{:x} plugin={} plugin_max={} provider={} provider_version='{}' midpoint={} midpoint_detail='{}' "
                        "hold='{}' dynamic_target={:.0f}\n",
                        passthrough::DlssgReasonName(status.dlssg_reason), state.streamline_attempted,
                        state.streamline_device != nullptr, state.streamline.failure, state.dlssg_on, state.complete_streak,
                        state.incomplete_streak, status.dlssg_frames_max, status.dlssg_dynamic_supported,
                        status.dlssg_last_presented, status.dlssg_generated_presents, status.dlssg_status_bits,
                        status.dlssg_last_result, status.dlssg_failure, state.reflex_low_latency,
                        state.applied_ui_recomposition, state.dlssg_ui_tagged,
                        status.mfg_architecture, mfg::PatchStateName(status.mfg_plugin), status.mfg_plugin_maximum,
                        mfg::PatchStateName(status.mfg_provider), status.mfg_provider_version,
                        mfg::PatchStateName(status.mfg_midpoint), status.mfg_midpoint_detail, status.mfg_hold,
                        passthrough::g_dlssg_dynamic_target);
    text += std::format("[fsrfg] reason={} ffx_attempted={} ready={} ffx_failure='{}' enabled={} dispatched={} failed={} "
                        "first_failure={} configure={} prepare={} failure='{}' async={} swapchain_versions='{}' "
                        "fg_versions='{}' swapchain_provider='{}' fg_provider='{}' gpu_kind={}\n",
                        passthrough::FsrfgReasonName(status.fsrfg_reason), state.ffx_attempted, state.ffx_ready,
                        state.ffx.failure, state.fsrfg_enabled, status.fsrfg_dispatched, status.fsrfg_failed,
                        status.fsrfg_first_failure, status.fsrfg_configure_result, status.fsrfg_prepare_result,
                        status.fsrfg_failure, state.ffx_async, status.fsrfg_swapchain_versions,
                        status.fsrfg_fg_versions, status.fsrfg_swapchain_provider, status.fsrfg_fg_provider,
                        passthrough::GpuKindName(static_cast<passthrough::GpuKind>(
                            passthrough::g_gpu_kind.load(std::memory_order_relaxed))));
  }
  {
    const std::shared_lock camera_lock(camera::g_state.mutex);
    const auto& camera_state = camera::g_state;
    const size_t tracked = camera::g_tracked_count.load(std::memory_order_relaxed);
    text += std::format("[camera] prev_register={} lighting_binds={} promotions={} rejected={} last='{}' near={} far={} "
                        "fov={} depth_inverted={} jitter={},{} tracked={}\n",
                        camera_state.prev_view_proj_register, camera_state.lighting_binds, camera_state.promotions,
                        camera_state.rejected, camera_state.last_reason, camera_state.current.near_plane,
                        camera_state.current.far_plane, camera_state.current.fov_y, camera_state.current.depth_inverted,
                        camera_state.current.jitter_x_clip, camera_state.current.jitter_y_clip, tracked);
    for (size_t index = 0u; index < tracked; ++index) {
      text += std::format("  cb 0x{:x} floats={} contents={} maps={} updates={}\n", camera_state.tracked_buffers[index],
                          camera_state.tracked_floats[index], camera_state.content_floats[index],
                          camera_state.map_counts[index], camera_state.update_counts[index]);
    }
  }
  {
    const std::shared_lock ring_lock(passthrough::g_log_ring.mutex);
    const auto& ring = passthrough::g_log_ring;
    text += "[log]\n";
    for (size_t index = 0u; index < ring.count; ++index) {
      text += "  " + ring.lines[(ring.next + ring.lines.size() - ring.count + index) % ring.lines.size()] + "\n";
    }
  }
  // The clipboard takes UTF-16 text; the report is pasted as is.
  const int wide_length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  bool copied = false;
  if (wide_length > 0 && OpenClipboard(nullptr) != FALSE) {
    EmptyClipboard();
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (static_cast<size_t>(wide_length) + 1u) * sizeof(wchar_t));
    auto* const wide = (memory != nullptr ? static_cast<wchar_t*>(GlobalLock(memory)) : nullptr);
    if (wide != nullptr) {
      MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide, wide_length);
      wide[wide_length] = L'\0';
      GlobalUnlock(memory);
      copied = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
    }
    if (!copied && memory != nullptr) {
      GlobalFree(memory);
    }
    CloseClipboard();
  }
  passthrough::NoteLog(std::format("report {} ({} characters)", (copied ? "copied to the clipboard" : "could not be copied"),
                                   text.size()));
}

}  // namespace falcom_framegen::report
