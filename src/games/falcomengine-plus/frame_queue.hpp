#pragma once

// One queued frame: the vendor-neutral equivalent of the low-latency driver modes.
//
// The game queues several frames ahead of a saturated GPU, which reads as a repeating fast/slow present pattern. DXGI's
// maximum frame latency is device state (not per-swapchain), so this header tracks exactly one D3D11 device and
// swapchain and never touches the D3D12 swapchain a frame-generation presenter creates. A swapchain created with
// DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT ignores the device value; it is reported and left alone.
//
// The game's own latency value is the last value read that this add-on did not write itself, so turning the setting
// off, starting frame generation or unloading restores it instead of leaving the game at one frame.

#include <Windows.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>

#include <include/reshade.hpp>

namespace falcom_frame_queue {

enum class Mode : uint32_t {
  Off = 0,
  Active,
  Framegen,
  Waitable,
  Failed,
};

inline const char* ModeName(Mode mode) {
  switch (mode) {
    case Mode::Off: return "off";
    case Mode::Active: return "active";
    case Mode::Framegen: return "framegen";
    case Mode::Waitable: return "waitable";
    case Mode::Failed: return "failed";
  }
  return "failed";
}

struct Status {
  Mode mode = Mode::Off;
  uint32_t current = 0u;
  uint32_t game = 0u;
  HRESULT result = S_OK;
  uint64_t swapchain = 0u;
  uint64_t device = 0u;
};

namespace internal {

inline std::atomic<uint32_t> g_mode{static_cast<uint32_t>(Mode::Off)};
inline std::atomic<uint32_t> g_current{0u};
inline std::atomic<uint32_t> g_game{0u};
inline std::atomic<long> g_result{S_OK};

// Present-thread state: one D3D11 device/swapchain pair is adopted at a time.
inline uint64_t g_swapchain = 0u;
inline uint64_t g_device = 0u;
inline uint32_t g_game_latency = 0u;
inline uint32_t g_last_set = 0u;
inline bool g_have_game = false;

inline Microsoft::WRL::ComPtr<IDXGIDevice1> DxgiDevice(uint64_t device) {
  Microsoft::WRL::ComPtr<IDXGIDevice1> result;
  auto* const unknown = reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(device));  // NOLINT(performance-no-int-to-ptr)
  if (unknown != nullptr) unknown->QueryInterface(IID_PPV_ARGS(&result));
  return result;
}

inline void SetMode(Mode mode, HRESULT result = S_OK) {
  g_mode.store(static_cast<uint32_t>(mode), std::memory_order_relaxed);
  g_result.store(result, std::memory_order_relaxed);
}

}  // namespace internal

inline Status GetStatus() {
  Status status = {};
  status.mode = static_cast<Mode>(internal::g_mode.load(std::memory_order_relaxed));
  status.current = internal::g_current.load(std::memory_order_relaxed);
  status.game = internal::g_game.load(std::memory_order_relaxed);
  status.result = static_cast<HRESULT>(internal::g_result.load(std::memory_order_relaxed));
  status.swapchain = internal::g_swapchain;
  status.device = internal::g_device;
  return status;
}

// Puts the game's own latency back without forgetting the tracked swapchain, so the next present can re-apply.
inline void RestoreLatency() {
  internal::SetMode(Mode::Off);
  if (internal::g_device == 0u || !internal::g_have_game) return;
  const auto dxgi = internal::DxgiDevice(internal::g_device);
  if (!dxgi) {
    internal::SetMode(Mode::Failed, E_NOINTERFACE);
    return;
  }
  UINT current = 0u;
  HRESULT result = dxgi->GetMaximumFrameLatency(&current);
  if (FAILED(result)) {
    internal::SetMode(Mode::Failed, result);
    return;
  }
  // A value that is not the one this add-on wrote means the game changed it since the last present.
  if (current != internal::g_last_set) internal::g_game_latency = current;
  if (current != internal::g_game_latency) result = dxgi->SetMaximumFrameLatency(internal::g_game_latency);
  internal::g_current.store(current, std::memory_order_relaxed);
  if (FAILED(result)) {
    internal::SetMode(Mode::Failed, result);
    return;
  }
  internal::g_last_set = internal::g_game_latency;
  internal::g_game.store(internal::g_game_latency, std::memory_order_relaxed);
}

// Stops tracking the current device/swapchain without touching it. Used when the device is being destroyed, where the
// latency it held dies with it and any COM call into it is unsafe.
inline void Forget() {
  internal::g_swapchain = 0u;
  internal::g_device = 0u;
  internal::g_game_latency = 0u;
  internal::g_last_set = 0u;
  internal::g_have_game = false;
}

// Restores the game's latency and stops tracking the current device/swapchain (unload or swapchain destruction).
inline void Restore() {
  RestoreLatency();
  Forget();
}

// Called once per present on the game's swapchain. `framegen_requested` must come from the frame-generation mode, so the
// game's own latency is restored while a presenter owns the presents.
inline void Update(reshade::api::swapchain* swapchain, bool limit_enabled, bool framegen_requested) {
  if (swapchain == nullptr) return;
  reshade::api::device* device = swapchain->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  const uint64_t swapchain_native = swapchain->get_native();
  const uint64_t device_native = device->get_native();
  if (swapchain_native == 0u || device_native == 0u) return;
  if (swapchain_native != internal::g_swapchain || device_native != internal::g_device) {
    // Another device/swapchain (the frame-generation presenter is D3D12): restore the one being left, adopt the new one.
    Restore();
    internal::g_swapchain = swapchain_native;
    internal::g_device = device_native;
  }
  if (framegen_requested) {
    RestoreLatency();
    if (GetStatus().mode != Mode::Failed) internal::SetMode(Mode::Framegen);
    return;
  }
  if (!limit_enabled) {
    RestoreLatency();
    return;
  }

  // A waitable swapchain owns its own frame queue; changing the device value has no effect and must not be reported as
  // active.
  Microsoft::WRL::ComPtr<IDXGISwapChain1> swapchain1;
  auto* const native_swapchain =
      reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(swapchain_native));  // NOLINT(performance-no-int-to-ptr)
  if (native_swapchain != nullptr) native_swapchain->QueryInterface(IID_PPV_ARGS(&swapchain1));
  DXGI_SWAP_CHAIN_DESC1 desc = {};
  if (swapchain1 != nullptr && SUCCEEDED(swapchain1->GetDesc1(&desc))
      && (desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0u) {
    if (const auto dxgi = internal::DxgiDevice(device_native)) {
      UINT current = 0u;
      if (SUCCEEDED(dxgi->GetMaximumFrameLatency(&current))) {
        internal::g_current.store(current, std::memory_order_relaxed);
        internal::g_game.store(current, std::memory_order_relaxed);
        internal::g_game_latency = current;
        internal::g_last_set = current;
        internal::g_have_game = true;
      }
    }
    internal::SetMode(Mode::Waitable);
    return;
  }

  const auto dxgi = internal::DxgiDevice(device_native);
  if (!dxgi) {
    internal::SetMode(Mode::Failed, E_NOINTERFACE);
    return;
  }
  UINT current = 0u;
  HRESULT result = dxgi->GetMaximumFrameLatency(&current);
  if (FAILED(result)) {
    internal::SetMode(Mode::Failed, result);
    return;
  }
  if (!internal::g_have_game) {
    internal::g_have_game = true;
    internal::g_game_latency = current;
  } else if (current != internal::g_last_set) {
    internal::g_game_latency = current;
  }
  constexpr uint32_t WANTED_LATENCY = 1u;
  if (current != WANTED_LATENCY) result = dxgi->SetMaximumFrameLatency(WANTED_LATENCY);
  internal::g_current.store(FAILED(result) ? current : WANTED_LATENCY, std::memory_order_relaxed);
  internal::g_game.store(internal::g_game_latency, std::memory_order_relaxed);
  if (FAILED(result)) {
    internal::SetMode(Mode::Failed, result);
    return;
  }
  internal::g_last_set = WANTED_LATENCY;
  internal::SetMode(Mode::Active);
}

}  // namespace falcom_frame_queue
