#pragma once

// WRV debug-view capture: saves Off plus the six WRV debug views as 8-bit PNGs without blocking present.
//
// The game renders a debug view by replacing its lighting output, so the only honest capture point is the back buffer
// after the game's own post-processing. This file therefore stages the swapchain's current back buffer with a
// non-blocking D3D11 readback (Map with D3D11_MAP_FLAG_DO_NOT_WAIT, never a flush) and hands the pixels to a worker
// thread that encodes and writes the PNG.
//
// ReShade's own screenshot entry points are deliberately unused: effect_runtime::save_screenshot only writes to its INI
// path template, forces 16-bit HDR/JXL on HDR swapchains and logs to ReShade.log, and both it and capture_screenshot
// read back with a blocking get_texture_data after draw_gui has burned the overlay into the image.
//
// The views are staged through the override atomics in wrv_types.hpp, never through g_quality or g_debug_view, so
// clearing them restores the user's exact settings on completion, cancel, error or device loss.
//
// Lock rule (AGENTS.md): the queue mutex covers the deque and the stop flag only. No lock is held across a D3D11,
// ReShade, Win32, WIC or filesystem call.

#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../../../utils/path.hpp"
#include "../../../../utils/png.hpp"
#include "./wrv_types.hpp"

namespace falcom_wrv {
namespace capture {

// Settle covers a warm view change; Warmup additionally lets the first activation's relight slices, lamp readback and
// static voxelization populate before the first debug view is grabbed.
inline constexpr uint32_t kSettleFrames = 2u;
inline constexpr uint32_t kWarmupMaxFrames = 16u;
inline constexpr uint32_t kWarmupMinFrames = 6u;
// A back-buffer readback should complete within a frame or two; past this many presents the GPU is not going to hand
// the surface back and the capture fails loudly instead of hanging. 180 presents is roughly 1.5 s at 120 Hz, enough for
// a moving scene's copy to drain without turning a slow frame into a silent partial capture.
inline constexpr uint32_t kMaxReadbackRetries = 180u;
inline constexpr uint32_t kMaxUniqueSuffix = 9999u;
inline constexpr float kSdrWhiteNits = 203.0f;
inline constexpr float kScrgWhiteNits = 80.0f;

enum class Phase : uint32_t {
  Idle = 0,
  Settle,
  Warmup,
  WaitReadback,
  DrainingWorker,
  Done,
  Failed,
};

inline bool IsBusy(Phase phase) {
  return phase == Phase::Settle || phase == Phase::Warmup || phase == Phase::WaitReadback
      || phase == Phase::DrainingWorker;
}

// Stable names for the log, the report and the overlay's failure text.
inline const char* PhaseName(Phase phase) {
  switch (phase) {
    case Phase::Idle: return "idle";
    case Phase::Settle: return "settle";
    case Phase::Warmup: return "warmup";
    case Phase::WaitReadback: return "wait_readback";
    case Phase::DrainingWorker: return "draining_worker";
    case Phase::Done: return "done";
    case Phase::Failed: return "failed";
  }
  return "unknown";
}

enum class PixelEncoding : uint8_t {
  Rgba8 = 0,
  Bgra8,
  Linear10,
  Pq10,
  LinearFp16,
};

struct CaptureJob {
  std::filesystem::path path = {};
  uint32_t width = 0u;
  uint32_t height = 0u;
  PixelEncoding encoding = PixelEncoding::Rgba8;
  std::vector<uint8_t> pixels = {};
};

// Published status for the overlay: copied under its own lock, never read while a graphics call is in flight.
struct CapturePublication {
  mutable std::shared_mutex mutex;
  uint32_t view_index = 0u;
  uint32_t enqueued_count = 0u;
  uint32_t saved_count = 0u;
  uint32_t failed_count = 0u;
  std::string label = {};
  std::string output_directory = {};
  std::string error = {};
};
inline CapturePublication g_publication;

struct CaptureStatus {
  Phase phase = Phase::Idle;
  uint32_t view_index = 0u;
  uint32_t view_total = static_cast<uint32_t>(WrvDebugView::COUNT);
  uint32_t enqueued_count = 0u;
  uint32_t saved_count = 0u;
  uint32_t failed_count = 0u;
  std::string label = {};
  std::string output_directory = {};
  std::string error = {};
};

struct CaptureState {
  // Render-thread lifecycle.
  uint32_t settle_frames = 0u;
  uint32_t warmup_frames = 0u;
  uint32_t readback_retries = 0u;
  uint32_t view_index = 0u;
  bool was_active = false;
  bool cold_start = false;
  std::filesystem::path directory = {};

  // Swapchain staging: recreated only when the back buffer's shape changes.
  ID3D11Texture2D* staging_tex = nullptr;
  ID3D11Texture2D* resolve_tex = nullptr;
  uint32_t staging_width = 0u;
  uint32_t staging_height = 0u;
  DXGI_FORMAT staging_format = DXGI_FORMAT_UNKNOWN;
  PixelEncoding staging_encoding = PixelEncoding::Rgba8;

  // Worker queue. The mutex covers the deque and the stop flag only.
  std::mutex queue_mutex;
  std::condition_variable queue_signal;
  std::deque<CaptureJob> queue = {};
  bool stop_worker = false;
  std::atomic<uint32_t> pending_writes{0u};
  std::atomic<uint32_t> enqueued_writes{0u};
  std::atomic<uint32_t> failed_writes{0u};
  std::atomic<uint32_t> saved_writes{0u};
  std::thread worker = {};
  // Present frame the capture last advanced on; diagnostics stamp the ring with it so a failure can be matched to the
  // frame the owner pressed the button on.
  uint64_t last_frame = 0u;
};

inline CaptureState g_capture;
inline std::atomic<uint32_t> g_phase{static_cast<uint32_t>(Phase::Idle)};
inline std::atomic<bool> g_requested{false};

inline Phase CurrentPhase() { return static_cast<Phase>(g_phase.load(std::memory_order_relaxed)); }

inline void ReleaseTexture(ID3D11Texture2D*& texture) {
  if (texture != nullptr) {
    texture->Release();
    texture = nullptr;
  }
}

inline void PublishState(Phase phase, uint32_t view_index, uint32_t saved_count, std::string_view label,
                         std::string_view directory, std::string_view error) {
  {
    const std::unique_lock lock(g_publication.mutex);
    g_publication.view_index = view_index;
    g_publication.enqueued_count = g_capture.enqueued_writes.load(std::memory_order_relaxed);
    g_publication.saved_count = saved_count;
    g_publication.failed_count = g_capture.failed_writes.load(std::memory_order_relaxed);
    g_publication.label.assign(label);
    g_publication.output_directory.assign(directory);
    g_publication.error.assign(error);
  }
  g_phase.store(static_cast<uint32_t>(phase), std::memory_order_relaxed);
}

inline void RequestCapture() { g_requested.store(true, std::memory_order_relaxed); }

inline CaptureStatus GetStatus() {
  CaptureStatus status = {};
  status.phase = CurrentPhase();
  {
    const std::shared_lock lock(g_publication.mutex);
    status.view_index = g_publication.view_index;
    status.enqueued_count = g_publication.enqueued_count;
    status.saved_count = g_publication.saved_count;
    status.failed_count = g_publication.failed_count;
    status.label = g_publication.label;
    status.output_directory = g_publication.output_directory;
    status.error = g_publication.error;
  }
  return status;
}

// ---------------------------------------------------------------- file naming

// Windows rejects < > : " / \ | ? * and control characters in a file name, and strips trailing spaces and dots. A view
// label is display text, so it is sanitized instead of being trusted as a path component.
inline std::string SanitizeFilenameComponent(std::string_view label) {
  constexpr std::string_view illegal = "<>:\"/\\|?*";
  std::string name;
  name.reserve(label.size());
  for (const char character : label) {
    const auto value = static_cast<unsigned char>(character);
    const bool rejected = value < 0x20u || value == 0x7Fu || illegal.find(character) != std::string_view::npos;
    name.push_back(rejected ? '_' : character);
  }
  while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
  if (name.empty()) name = "View";
  return name;
}

// "Name.png", "Name 2.png", ... so a second press never overwrites the first capture.
inline std::filesystem::path AllocateUniquePngPath(const std::filesystem::path& directory, std::string_view label) {
  const std::string name = SanitizeFilenameComponent(label);
  for (uint32_t suffix = 1u; suffix <= kMaxUniqueSuffix; ++suffix) {
    const std::filesystem::path candidate = suffix == 1u
        ? directory / std::format("{}.png", name)
        : directory / std::format("{} {}.png", name, suffix);
    std::error_code error;
    if (!std::filesystem::exists(candidate, error)) return candidate;
  }
  return directory / std::format("{} {}.png", name, kMaxUniqueSuffix);
}

// ---------------------------------------------------------------- pixel conversion

inline uint32_t BytesPerPixel(PixelEncoding encoding) {
  return encoding == PixelEncoding::LinearFp16 ? 8u : 4u;
}

inline bool WriteJob(const CaptureJob& job, std::string* error) {
  const uint32_t bytes_per_pixel = BytesPerPixel(job.encoding);
  if (job.width == 0u || job.height == 0u
      || job.pixels.size() != static_cast<size_t>(job.width) * job.height * bytes_per_pixel) {
    *error = "capture buffer size mismatch";
    return false;
  }

  // SMPTE ST 2084 inverse EOTF: a [0,1] PQ code to absolute nits.
  const auto pq_code_to_nits = [](float code) {
    constexpr float m1 = 2610.0f / 16384.0f;
    constexpr float m2 = 2523.0f / 4096.0f * 128.0f;
    constexpr float c1 = 3424.0f / 4096.0f;
    constexpr float c2 = 2413.0f / 4096.0f * 32.0f;
    constexpr float c3 = 2392.0f / 4096.0f * 32.0f;
    const float powed = std::pow(std::clamp(code, 0.0f, 1.0f), 1.0f / m2);
    return 10000.0f * std::pow(std::max(powed - c1, 0.0f) / (c2 - c3 * powed), 1.0f / m1);
  };
  // Reinhard with a white point, normalised so an SDR white of 1.0 stays 1.0: a hard clamp would flatten every HDR
  // highlight into one white level.
  const auto shoulder = [](float value) {
    constexpr float white = 4.0f;
    constexpr float white_curve = (1.0f + 1.0f / (white * white)) * 0.5f;
    const float x = std::max(value, 0.0f);
    return x * (1.0f + x / (white * white)) / (1.0f + x) / white_curve;
  };
  const auto srgb_oetf = [](float linear) {
    const float x = std::clamp(linear, 0.0f, 1.0f);
    return x <= 0.0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
  };
  const auto to_unorm8 = [](float value) {
    return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
  };
  const auto half_to_float = [](uint16_t value) {
    const uint32_t sign = static_cast<uint32_t>(value & 0x8000u) << 16u;
    const uint32_t exponent = static_cast<uint32_t>(value >> 10u) & 0x1Fu;
    const uint32_t mantissa = static_cast<uint32_t>(value) & 0x3FFu;
    uint32_t bits = 0u;
    if (exponent == 0u) {
      if (mantissa != 0u) {
        uint32_t normalised = mantissa;
        uint32_t biased = 127u - 15u + 1u;
        while ((normalised & 0x400u) == 0u) {
          normalised <<= 1u;
          biased -= 1u;
        }
        bits = sign | (biased << 23u) | ((normalised & 0x3FFu) << 13u);
      } else {
        bits = sign;
      }
    } else if (exponent == 31u) {
      bits = sign | 0x7F800000u | (mantissa << 13u);
    } else {
      bits = sign | ((exponent + (127u - 15u)) << 23u) | (mantissa << 13u);
    }
    float result = 0.0f;
    std::memcpy(&result, &bits, sizeof(result));
    return result;
  };

  std::vector<uint8_t> rgba(static_cast<size_t>(job.width) * job.height * 4u);
  const uint32_t row_bytes = job.width * bytes_per_pixel;
  for (uint32_t row = 0u; row < job.height; ++row) {
    const uint8_t* source = job.pixels.data() + static_cast<size_t>(row) * row_bytes;
    uint8_t* target = rgba.data() + static_cast<size_t>(row) * job.width * 4u;
    for (uint32_t column = 0u; column < job.width; ++column, source += bytes_per_pixel, target += 4u) {
      switch (job.encoding) {
        case PixelEncoding::Rgba8:
          target[0] = source[0];
          target[1] = source[1];
          target[2] = source[2];
          break;
        case PixelEncoding::Bgra8:
          target[0] = source[2];
          target[1] = source[1];
          target[2] = source[0];
          break;
        case PixelEncoding::Linear10:
        case PixelEncoding::Pq10: {
          uint32_t packed = 0u;
          std::memcpy(&packed, source, sizeof(packed));
          float linear[3] = {
              static_cast<float>(packed & 0x3FFu) / 1023.0f,
              static_cast<float>((packed >> 10u) & 0x3FFu) / 1023.0f,
              static_cast<float>((packed >> 20u) & 0x3FFu) / 1023.0f,
          };
          if (job.encoding == PixelEncoding::Pq10) {
            linear[0] = pq_code_to_nits(linear[0]) / kSdrWhiteNits;
            linear[1] = pq_code_to_nits(linear[1]) / kSdrWhiteNits;
            linear[2] = pq_code_to_nits(linear[2]) / kSdrWhiteNits;
            // HDR10 carries BT.2020 primaries; the PNG is BT.709, so the gamut has to come along with the transfer.
            const float bt709_red = 1.660491f * linear[0] - 0.587641f * linear[1] - 0.072850f * linear[2];
            const float bt709_green = -0.124550f * linear[0] + 1.132900f * linear[1] - 0.008350f * linear[2];
            const float bt709_blue = -0.018151f * linear[0] - 0.100579f * linear[1] + 1.118730f * linear[2];
            linear[0] = bt709_red;
            linear[1] = bt709_green;
            linear[2] = bt709_blue;
          }
          for (uint32_t channel = 0u; channel < 3u; ++channel) {
            target[channel] = to_unorm8(srgb_oetf(shoulder(linear[channel])));
          }
          break;
        }
        case PixelEncoding::LinearFp16: {
          uint16_t texel[4] = {};
          std::memcpy(texel, source, sizeof(texel));
          for (uint32_t channel = 0u; channel < 3u; ++channel) {
            const float linear = half_to_float(texel[channel]);
            const float scaled = std::isfinite(linear) ? linear * (kScrgWhiteNits / kSdrWhiteNits) : 0.0f;
            target[channel] = to_unorm8(srgb_oetf(shoulder(scaled)));
          }
          break;
        }
      }
      target[3] = 255u;
    }
  }
  // Write beside the destination and rename into place: a crash, a device loss or a full disk can then never leave a
  // truncated PNG under the final name, and every failure path removes the partial file.
  std::filesystem::path temporary = job.path;
  temporary += ".tmp";
  if (!renodx::utils::png::WriteRgba8(temporary, job.width, job.height, rgba)) {
    std::error_code remove_error;
    std::filesystem::remove(temporary, remove_error);
    *error = std::format("WriteRgba8 failed for {}", temporary.string());
    return false;
  }
  std::error_code rename_error;
  std::filesystem::rename(temporary, job.path, rename_error);
  if (rename_error) {
    std::error_code remove_error;
    std::filesystem::remove(temporary, remove_error);
    *error = std::format("rename failed for {} ({}): {}", job.path.string(), rename_error.value(),
                         rename_error.message());
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- worker

inline void WorkerMain() {
  CaptureState& state = g_capture;
  std::string error;
  for (;;) {
    CaptureJob job;
    {
      std::unique_lock queue_lock(state.queue_mutex);
      state.queue_signal.wait(queue_lock, [&state]() { return !state.queue.empty() || state.stop_worker; });
      if (state.queue.empty()) break;
      job = std::move(state.queue.front());
      state.queue.pop_front();
    }
    // Cleared per job: WriteJob only sets it on an actual failure, so a stale message can never describe this job.
    error.clear();
    if (WriteJob(job, &error)) {
      state.saved_writes.fetch_add(1u, std::memory_order_relaxed);
    } else {
      state.failed_writes.fetch_add(1u, std::memory_order_relaxed);
      if (!error.empty()) {
        const std::unique_lock publication_lock(g_publication.mutex);
        if (g_publication.error.empty()) g_publication.error = error;
      }
    }
    state.pending_writes.fetch_sub(1u, std::memory_order_relaxed);
  }
}

inline void EnqueueJob(CaptureJob&& job) {
  CaptureState& state = g_capture;
  state.pending_writes.fetch_add(1u, std::memory_order_relaxed);
  state.enqueued_writes.fetch_add(1u, std::memory_order_relaxed);
  {
    const std::unique_lock queue_lock(state.queue_mutex);
    state.queue.push_back(std::move(job));
  }
  state.queue_signal.notify_one();
}

// Stops and joins the writer after every queued write has completed, or from device destruction where the join cannot
// be avoided. Never called under a lock.
inline void StopWorker() {
  CaptureState& state = g_capture;
  {
    const std::unique_lock queue_lock(state.queue_mutex);
    state.stop_worker = true;
  }
  state.queue_signal.notify_one();
  // A detached worker (see OnDetach) is not ours to join and must keep seeing the stop flag, so only clear the queue
  // and the flag after an actual join.
  if (!state.worker.joinable()) return;
  state.worker.join();
  {
    const std::unique_lock queue_lock(state.queue_mutex);
    state.stop_worker = false;
    state.queue.clear();
  }
}

// ---------------------------------------------------------------- render-thread state machine

inline void ReleaseCaptureTextures() {
  CaptureState& state = g_capture;
  ReleaseTexture(state.resolve_tex);
  ReleaseTexture(state.staging_tex);
  state.staging_width = 0u;
  state.staging_height = 0u;
  state.staging_format = DXGI_FORMAT_UNKNOWN;
}

inline void AbortCapture(std::string_view reason) {
  CaptureState& state = g_capture;
  g_capture_override_view.store(-1, std::memory_order_relaxed);
  g_capture_keep_tier_alive.store(false, std::memory_order_relaxed);
  // Draining the worker here is what makes a partial capture final: the queued PNGs still land on disk, so the counts
  // reported below are what actually exists, not a guess. The reason, view, label and directory survive the abort.
  StopWorker();
  ReleaseCaptureTextures();
  const uint32_t view = std::min(state.view_index + 1u, static_cast<uint32_t>(WrvDebugView::COUNT));
  const uint32_t enqueued = state.enqueued_writes.load(std::memory_order_relaxed);
  const uint32_t saved = state.saved_writes.load(std::memory_order_relaxed);
  const uint32_t failed = state.failed_writes.load(std::memory_order_relaxed);
  const uint32_t label_index = std::min(state.view_index, static_cast<uint32_t>(WrvDebugView::COUNT) - 1u);
  const std::string label = kWrvDebugViewLabels[label_index];
  const std::string message = std::format("{} (at view {}/{} '{}', enqueued={} saved={} failed={})", reason, view,
                                          static_cast<uint32_t>(WrvDebugView::COUNT), label, enqueued, saved, failed);
  PublishState(Phase::Failed, state.view_index, saved, label, state.directory.string(), message);
  g_log_ring.Push(state.last_frame, "capture", message);
}

inline void StartCapture() {
  CaptureState& state = g_capture;
  state.view_index = 0u;
  state.settle_frames = kSettleFrames;
  state.warmup_frames = 0u;
  state.readback_retries = 0u;
  state.saved_writes.store(0u, std::memory_order_relaxed);
  state.enqueued_writes.store(0u, std::memory_order_relaxed);
  state.failed_writes.store(0u, std::memory_order_relaxed);
  state.directory = renodx::utils::path::GetOutputPath() / "falcomengine-plus" / "wrv";
  std::error_code error;
  std::filesystem::create_directories(state.directory, error);
  if (error) {
    PublishState(Phase::Failed, 0u, 0u, {}, state.directory.string(),
                 std::format("could not create {}", state.directory.string()));
    return;
  }

  // Snapshot whether WRV was already running. Off means the staged views must be released again afterwards, so the tier
  // is kept alive only for a warm capture.
  state.was_active = RequestedQualityTier() != 0u || RequestedDebugView() != 0u;
  state.cold_start = !state.was_active;
  g_capture_keep_tier_alive.store(state.was_active, std::memory_order_relaxed);
  g_capture_override_view.store(0, std::memory_order_relaxed);
  if (!state.worker.joinable()) {
    const std::unique_lock queue_lock(state.queue_mutex);
    state.queue.clear();
    state.stop_worker = false;
    state.worker = std::thread(WorkerMain);
  }
  PublishState(Phase::Settle, 0u, 0u, kWrvDebugViewLabels[0], state.directory.string(), {});
}

// Copies the current back buffer into the readback staging texture. Returns false after latching the failure.
inline bool BeginReadback(ID3D11DeviceContext* context, reshade::api::swapchain* swapchain) {
  CaptureState& state = g_capture;
  const reshade::api::resource back_buffer = swapchain->get_current_back_buffer();
  if (back_buffer.handle == 0u) {
    AbortCapture("no current back buffer");
    return false;
  }
  auto* texture = reinterpret_cast<ID3D11Texture2D*>(static_cast<uintptr_t>(back_buffer.handle));  // NOLINT(performance-no-int-to-ptr)
  D3D11_TEXTURE2D_DESC desc = {};
  texture->GetDesc(&desc);

  PixelEncoding encoding = PixelEncoding::Rgba8;
  switch (desc.Format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      encoding = PixelEncoding::Rgba8;
      break;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
      encoding = PixelEncoding::Bgra8;
      break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      encoding = PixelEncoding::LinearFp16;
      break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
      if (swapchain->get_color_space() == reshade::api::color_space::hdr10_hlg) {
        AbortCapture("unsupported color space hlg");
        return false;
      }
      encoding = swapchain->get_color_space() == reshade::api::color_space::hdr10_pq
          ? PixelEncoding::Pq10
          : PixelEncoding::Linear10;
      break;
    default:
      AbortCapture(std::format("unsupported backbuffer format {}", static_cast<uint32_t>(desc.Format)));
      return false;
  }

  ID3D11Device* device = nullptr;
  context->GetDevice(&device);
  if (device == nullptr) {
    AbortCapture("no D3D11 device");
    return false;
  }
  if (state.staging_tex == nullptr || state.staging_width != desc.Width || state.staging_height != desc.Height
      || state.staging_format != desc.Format || state.staging_encoding != encoding) {
    ReleaseCaptureTextures();
    const D3D11_TEXTURE2D_DESC staging_desc = {
        .Width = desc.Width,
        .Height = desc.Height,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = desc.Format,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Usage = D3D11_USAGE_STAGING,
        .BindFlags = 0u,
        .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
    };
    if (FAILED(device->CreateTexture2D(&staging_desc, nullptr, &state.staging_tex))) {
      device->Release();
      AbortCapture("staging texture creation failed");
      return false;
    }
    state.staging_width = desc.Width;
    state.staging_height = desc.Height;
    state.staging_format = desc.Format;
    state.staging_encoding = encoding;
  }

  if (desc.SampleDesc.Count > 1u) {
    // CopyResource cannot resolve multisampling, so the copy goes through a single-sample resolve target first.
    if (state.resolve_tex == nullptr) {
      const D3D11_TEXTURE2D_DESC resolve_desc = {
          .Width = desc.Width,
          .Height = desc.Height,
          .MipLevels = 1u,
          .ArraySize = 1u,
          .Format = desc.Format,
          .SampleDesc = {.Count = 1u, .Quality = 0u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = 0u,
      };
      if (FAILED(device->CreateTexture2D(&resolve_desc, nullptr, &state.resolve_tex))) {
        device->Release();
        AbortCapture("resolve texture creation failed");
        return false;
      }
    }
    context->ResolveSubresource(state.resolve_tex, 0u, texture, 0u, desc.Format);
    context->CopyResource(state.staging_tex, state.resolve_tex);
  } else {
    context->CopyResource(state.staging_tex, texture);
  }
  device->Release();
  state.readback_retries = 0u;
  return true;
}

// Non-blocking Map. The copy was queued on this frame's command stream, so the first presents usually return
// DXGI_ERROR_WAS_STILL_DRAWING and the state machine retries on the next present.
inline void PollReadback(ID3D11DeviceContext* context) {
  CaptureState& state = g_capture;
  if (state.staging_tex == nullptr) {
    AbortCapture("staging texture was released");
    return;
  }
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  const HRESULT result = context->Map(state.staging_tex, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
    state.readback_retries += 1u;
    if (state.readback_retries > kMaxReadbackRetries) AbortCapture("back buffer readback timed out");
    return;
  }
  if (result != S_OK) {
    AbortCapture(std::format("back buffer map failed hr=0x{:08X}", static_cast<uint32_t>(result)));
    return;
  }

  CaptureJob job = {};
  job.width = state.staging_width;
  job.height = state.staging_height;
  job.encoding = state.staging_encoding;
  job.path = AllocateUniquePngPath(state.directory, kWrvDebugViewLabels[state.view_index]);
  const uint32_t row_bytes = job.width * BytesPerPixel(job.encoding);
  job.pixels.resize(static_cast<size_t>(job.height) * row_bytes);
  for (uint32_t row = 0u; row < job.height; ++row) {
    std::memcpy(job.pixels.data() + static_cast<size_t>(row) * row_bytes,
                static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(row) * mapped.RowPitch, row_bytes);
  }
  context->Unmap(state.staging_tex, 0u);
  EnqueueJob(std::move(job));

  state.view_index += 1u;
  if (state.view_index >= static_cast<uint32_t>(WrvDebugView::COUNT)) {
    // Restore the user's settings before draining, so the staged tier is released on the next present.
    g_capture_override_view.store(-1, std::memory_order_relaxed);
    g_capture_keep_tier_alive.store(false, std::memory_order_relaxed);
    ReleaseCaptureTextures();
    PublishState(Phase::DrainingWorker, state.view_index, state.saved_writes.load(std::memory_order_relaxed),
                 kWrvDebugViewLabels[state.view_index - 1u], state.directory.string(), {});
    return;
  }

  g_capture_override_view.store(static_cast<int32_t>(state.view_index), std::memory_order_relaxed);
  if (state.view_index == 1u && state.cold_start) {
    state.warmup_frames = 0u;
    PublishState(Phase::Warmup, state.view_index, state.saved_writes.load(std::memory_order_relaxed),
                 kWrvDebugViewLabels[state.view_index], state.directory.string(), {});
    return;
  }
  state.settle_frames = kSettleFrames;
  PublishState(Phase::Settle, state.view_index, state.saved_writes.load(std::memory_order_relaxed),
               kWrvDebugViewLabels[state.view_index], state.directory.string(), {});
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain, bool world_settling,
                      uint64_t frame) {
  CaptureState& state = g_capture;
  state.last_frame = frame;
  const Phase phase = CurrentPhase();
  if (phase == Phase::Idle || phase == Phase::Done || phase == Phase::Failed) {
    if (!g_requested.load(std::memory_order_relaxed)) return;
    g_requested.store(false, std::memory_order_relaxed);
    StartCapture();
    return;
  }
  if (queue == nullptr || swapchain == nullptr) return;
  auto* immediate = queue->get_immediate_command_list();
  if (immediate == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return;

  switch (phase) {
    case Phase::Settle: {
      if (state.settle_frames > 0u) {
        state.settle_frames -= 1u;
        if (state.settle_frames > 0u) return;
      }
      if (!BeginReadback(context, swapchain)) return;
      PublishState(Phase::WaitReadback, state.view_index, state.saved_writes.load(std::memory_order_relaxed),
                   kWrvDebugViewLabels[state.view_index], state.directory.string(), {});
      return;
    }
    case Phase::Warmup: {
      state.warmup_frames += 1u;
      const bool still_warming = state.warmup_frames < kWarmupMaxFrames;
      const bool populated = state.warmup_frames >= kWarmupMinFrames && !world_settling;
      if (still_warming && !populated) return;
      if (!BeginReadback(context, swapchain)) return;
      PublishState(Phase::WaitReadback, state.view_index, state.saved_writes.load(std::memory_order_relaxed),
                   kWrvDebugViewLabels[state.view_index], state.directory.string(), {});
      return;
    }
    case Phase::WaitReadback:
      PollReadback(context);
      return;
    case Phase::DrainingWorker: {
      if (state.pending_writes.load(std::memory_order_relaxed) != 0u) return;
      StopWorker();
      ReleaseCaptureTextures();
      const uint32_t saved = state.saved_writes.load(std::memory_order_relaxed);
      const uint32_t failed = state.failed_writes.load(std::memory_order_relaxed);
      if (failed != 0u || saved != static_cast<uint32_t>(WrvDebugView::COUNT)) {
        const std::string error = GetStatus().error;
        AbortCapture(error.empty()
                         ? std::format("{} of {} PNGs written", saved, static_cast<uint32_t>(WrvDebugView::COUNT))
                         : error);
        return;
      }
      const std::string message = std::format("done: saved {}/{} PNGs to {}", saved,
                                              static_cast<uint32_t>(WrvDebugView::COUNT), state.directory.string());
      PublishState(Phase::Done, state.view_index, saved, {}, state.directory.string(), {});
      g_log_ring.Push(state.last_frame, "capture", message);
      return;
    }
    case Phase::Idle:
    case Phase::Done:
    case Phase::Failed:
      return;
  }
}

inline void OnDestroyDevice() {
  g_requested.store(false, std::memory_order_relaxed);
  CaptureState& state = g_capture;
  const Phase phase = CurrentPhase();
  g_capture_override_view.store(-1, std::memory_order_relaxed);
  g_capture_keep_tier_alive.store(false, std::memory_order_relaxed);
  StopWorker();
  ReleaseCaptureTextures();
  if (IsBusy(phase)) {
    // The device went away mid-capture; keep the phase and counts instead of pretending the capture never ran.
    const uint32_t enqueued = state.enqueued_writes.load(std::memory_order_relaxed);
    const uint32_t saved = state.saved_writes.load(std::memory_order_relaxed);
    const uint32_t failed = state.failed_writes.load(std::memory_order_relaxed);
    const uint32_t label_index = std::min(state.view_index, static_cast<uint32_t>(WrvDebugView::COUNT) - 1u);
    const std::string message = std::format("device lost during {} at view {}/{} (enqueued={} saved={} failed={})",
                                            PhaseName(phase),
                                            std::min(state.view_index + 1u, static_cast<uint32_t>(WrvDebugView::COUNT)),
                                            static_cast<uint32_t>(WrvDebugView::COUNT), enqueued, saved, failed);
    PublishState(Phase::Failed, state.view_index, saved, kWrvDebugViewLabels[label_index], state.directory.string(),
                 message);
    g_log_ring.Push(state.last_frame, "capture", message);
    return;
  }
  // A completed capture keeps its phase and counts across device loss so the report still reads capture=done; only a
  // run that never reached a terminal state is reset.
  if (phase != Phase::Idle && phase != Phase::Done) PublishState(Phase::Idle, 0u, 0u, {}, {}, {});
}

// DllMain(DLL_PROCESS_DETACH) fallback, called with the loader lock held. Joining a worker that is inside WIC or a
// first-use std::filesystem module load deadlocks against that lock, so join only when no write is queued or in flight
// (pending_writes == 0, i.e. the Idle/Done/Failed phases). Otherwise detach, so ~std::thread cannot call
// std::terminate. The real teardown stays in the destroy_device handler, which releases the COM objects at a safe point.
inline void OnDetach() {
  g_requested.store(false, std::memory_order_relaxed);
  CaptureState& state = g_capture;
  g_capture_override_view.store(-1, std::memory_order_relaxed);
  g_capture_keep_tier_alive.store(false, std::memory_order_relaxed);
  {
    const std::unique_lock queue_lock(state.queue_mutex);
    state.stop_worker = true;
  }
  state.queue_signal.notify_one();
  if (!state.worker.joinable()) return;
  if (state.pending_writes.load(std::memory_order_relaxed) != 0u) {
    state.worker.detach();
    return;
  }
  state.worker.join();
}

}  // namespace capture
}  // namespace falcom_wrv
