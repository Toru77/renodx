#pragma once

// Frame generation presenter: the game's finished frame, after every add-on's present-time work and ReShade's effects,
// is copied into a shared NT-handle texture and presented through the add-on's own D3D12 flip swapchain on a child
// window over the game's client area. The game's own Present is skipped. Frame generation backends attach to this
// present path in later milestones.

#include <Windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/directx.hpp"

#include "./camera.hpp"
#include "./report.hpp"

namespace senkiseki3::fg {

inline constexpr uint32_t PRESENT_BUFFER_COUNT = 3u;
// CLSID_D3D12DeviceFactory from d3d12.h, spelled out so neither dxguid.lib nor INITGUID is needed.
inline constexpr GUID D3D12_DEVICE_FACTORY_CLSID = {0x114863bf, 0xc386, 0x4aee, {0xb3, 0x9d, 0x8f, 0x0b, 0xbb, 0x06, 0x29, 0x55}};
inline constexpr wchar_t CHILD_WINDOW_CLASS[] = L"SenkisekiFgPresenter";
inline constexpr wchar_t CHILD_WINDOW_CREATE_MESSAGE[] = L"SenkisekiFgCreateChild";
// A failed request is sticky and the game's window thread can be busy for seconds while loading, so the timeout is long.
inline constexpr uint64_t CHILD_WINDOW_REQUEST_TIMEOUT_MS = 10000u;

// "Presenter test" in the panel. 0 = off, 1 = present through the presenter without generating frames.
inline float g_mode = 0.f;

struct HandleCloser {
  void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

inline std::string FailureText(const char* step, HRESULT hr) {
  char line[256];
  snprintf(line, sizeof(line), "%s hr=0x%08x", step, static_cast<uint32_t>(hr));
  return line;
}

struct Presenter {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  std::array<Microsoft::WRL::ComPtr<ID3D12CommandAllocator>, PRESENT_BUFFER_COUNT> allocators;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> command_list;
  Microsoft::WRL::ComPtr<ID3D12Fence> frame_fence;
  UniqueHandle frame_event;
  std::array<uint64_t, PRESENT_BUFFER_COUNT> allocator_fence_values = {};
  uint64_t frame_fence_value = 0u;
  Microsoft::WRL::ComPtr<IDXGISwapChain3> swapchain;
  bool allow_tearing = false;
  Microsoft::WRL::ComPtr<ID3D12Resource> shared_texture;
  Microsoft::WRL::ComPtr<ID3D12Fence> shared_fence;
  std::string failure;
};

// D3D12CreateDevice returns one shared device per adapter, so a device created that way would carry NGX/Streamline state
// shared with every other consumer. The presenter device comes from ID3D12DeviceFactory with the singleton disabled.
inline HRESULT CreatePresenterDevice(IDXGIAdapter* adapter, Presenter* presenter) {
  const auto fail = [presenter](const char* step, HRESULT hr) {
    presenter->failure = FailureText(step, hr);
    return hr;
  };
  static HMODULE d3d12_module = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (d3d12_module == nullptr) return fail("load d3d12.dll", E_FAIL);
  const auto get_interface = reinterpret_cast<PFN_D3D12_GET_INTERFACE>(GetProcAddress(d3d12_module, "D3D12GetInterface"));
  if (get_interface == nullptr) return fail("D3D12GetInterface export", E_NOINTERFACE);
  Microsoft::WRL::ComPtr<ID3D12DeviceFactory> device_factory;
  HRESULT hr = get_interface(D3D12_DEVICE_FACTORY_CLSID, IID_PPV_ARGS(device_factory.GetAddressOf()));
  if (FAILED(hr)) return fail("D3D12GetInterface(DeviceFactory)", hr);
  hr = device_factory->SetFlags(D3D12_DEVICE_FACTORY_FLAG_DISALLOW_STORING_NEW_DEVICE_AS_SINGLETON);
  if (FAILED(hr)) return fail("ID3D12DeviceFactory::SetFlags", hr);
  hr = device_factory->CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(presenter->device.GetAddressOf()));
  if (FAILED(hr)) return fail("ID3D12DeviceFactory::CreateDevice", hr);
  const D3D12_COMMAND_QUEUE_DESC queue_desc = {
      .Type = D3D12_COMMAND_LIST_TYPE_DIRECT,
      .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
      .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
      .NodeMask = 0u,
  };
  hr = presenter->device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(presenter->queue.GetAddressOf()));
  if (FAILED(hr)) return fail("CreateCommandQueue", hr);
  for (auto& allocator : presenter->allocators) {
    hr = presenter->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocator.GetAddressOf()));
    if (FAILED(hr)) return fail("CreateCommandAllocator", hr);
  }
  hr = presenter->device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, presenter->allocators[0].Get(), nullptr,
                                            IID_PPV_ARGS(presenter->command_list.GetAddressOf()));
  if (FAILED(hr)) return fail("CreateCommandList", hr);
  hr = presenter->command_list->Close();
  if (FAILED(hr)) return fail("CommandList::Close", hr);
  // Shared: the D3D11 side waits on it before overwriting a shared texture the presenter may still be reading.
  hr = presenter->device->CreateFence(0u, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(presenter->frame_fence.GetAddressOf()));
  if (FAILED(hr)) return fail("CreateFence", hr);
  presenter->frame_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (!presenter->frame_event) return fail("CreateEventW", HRESULT_FROM_WIN32(GetLastError()));
  return S_OK;
}

inline DXGI_SWAP_CHAIN_DESC1 PresenterSwapchainDesc(IDXGIFactory2* factory, uint32_t width, uint32_t height, DXGI_FORMAT format,
                                                    Presenter* presenter) {
  BOOL tearing_supported = FALSE;
  Microsoft::WRL::ComPtr<IDXGIFactory5> factory5;
  if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(factory5.GetAddressOf())))
      && FAILED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing_supported, sizeof(tearing_supported)))) {
    tearing_supported = FALSE;
  }
  presenter->allow_tearing = tearing_supported != FALSE;
  return {
      .Width = width,
      .Height = height,
      .Format = format,
      .Stereo = FALSE,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
      .BufferCount = PRESENT_BUFFER_COUNT,
      .Scaling = DXGI_SCALING_STRETCH,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
      .AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED,
      .Flags = (presenter->allow_tearing ? static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) : 0u),
  };
}

// Mirrors the game swapchain's colour space (SDR or HDR10) at creation and whenever it changes.
inline HRESULT ApplyPresenterColorSpace(DXGI_COLOR_SPACE_TYPE color_space, Presenter* presenter) {
  UINT support = 0u;
  HRESULT hr = presenter->swapchain->CheckColorSpaceSupport(color_space, &support);
  if (SUCCEEDED(hr) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0u) {
    hr = DXGI_ERROR_UNSUPPORTED;
  }
  if (SUCCEEDED(hr)) {
    hr = presenter->swapchain->SetColorSpace1(color_space);
  }
  if (FAILED(hr)) {
    presenter->failure = FailureText("swapchain SetColorSpace1", hr);
  }
  return hr;
}

inline HRESULT CreatePresenterSwapchain(IDXGIFactory2* factory, HWND hwnd, uint32_t width, uint32_t height, DXGI_FORMAT format,
                                        DXGI_COLOR_SPACE_TYPE color_space, Presenter* presenter) {
  const DXGI_SWAP_CHAIN_DESC1 desc = PresenterSwapchainDesc(factory, width, height, format, presenter);
  Microsoft::WRL::ComPtr<IDXGISwapChain1> swapchain1;
  HRESULT hr = factory->CreateSwapChainForHwnd(presenter->queue.Get(), hwnd, &desc, nullptr, nullptr, swapchain1.GetAddressOf());
  if (SUCCEEDED(hr)) {
    hr = swapchain1.As(&presenter->swapchain);
  }
  if (FAILED(hr)) {
    presenter->failure = FailureText("CreateSwapChainForHwnd", hr);
    return hr;
  }
  return ApplyPresenterColorSpace(color_space, presenter);
}

// D3D11 side of the handoff: the texture the frame is copied into and the fence signalled after the copy, both shared
// through NT handles that OpenSharedFrame opens on the presenter device.
inline HRESULT CreateSharedTexture11(ID3D11Device5* device, uint32_t width, uint32_t height, DXGI_FORMAT format, UINT bind_flags,
                                     Microsoft::WRL::ComPtr<ID3D11Texture2D>* texture, UniqueHandle* handle) {
  const D3D11_TEXTURE2D_DESC texture_desc = {
      .Width = width,
      .Height = height,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = format,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = bind_flags,
      .CPUAccessFlags = 0u,
      .MiscFlags = static_cast<UINT>(D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE),
  };
  HRESULT hr = device->CreateTexture2D(&texture_desc, nullptr, texture->ReleaseAndGetAddressOf());
  Microsoft::WRL::ComPtr<IDXGIResource1> shared_resource;
  if (SUCCEEDED(hr)) {
    hr = texture->As(&shared_resource);
  }
  HANDLE shared_handle = nullptr;
  if (SUCCEEDED(hr)) {
    hr = shared_resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &shared_handle);
  }
  handle->reset(shared_handle);
  return hr;
}

struct SharedFrame11 {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11Fence> fence;
  UniqueHandle texture_handle;
  UniqueHandle fence_handle;
  uint64_t fence_value = 0u;
};

inline HRESULT CreateSharedFrame11(ID3D11Device5* device, uint32_t width, uint32_t height, DXGI_FORMAT format,
                                   SharedFrame11* frame) {
  HRESULT hr = CreateSharedTexture11(device, width, height, format,
                                     static_cast<UINT>(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE),
                                     &frame->texture, &frame->texture_handle);
  if (SUCCEEDED(hr)) {
    hr = device->CreateFence(0u, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(frame->fence.ReleaseAndGetAddressOf()));
  }
  HANDLE fence_handle = nullptr;
  if (SUCCEEDED(hr)) {
    hr = frame->fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fence_handle);
  }
  frame->fence_handle.reset(fence_handle);
  frame->fence_value = 0u;
  return hr;
}

inline HRESULT OpenSharedFrame(HANDLE texture_handle, HANDLE fence_handle, Presenter* presenter) {
  HRESULT hr = presenter->device->OpenSharedHandle(texture_handle, IID_PPV_ARGS(presenter->shared_texture.ReleaseAndGetAddressOf()));
  if (FAILED(hr)) {
    presenter->failure = FailureText("OpenSharedHandle texture", hr);
    return hr;
  }
  hr = presenter->device->OpenSharedHandle(fence_handle, IID_PPV_ARGS(presenter->shared_fence.ReleaseAndGetAddressOf()));
  if (FAILED(hr)) {
    presenter->failure = FailureText("OpenSharedHandle fence", hr);
  }
  return hr;
}

// Copies source (the texture shared from D3D11) into the current back buffer and presents it. The GPU waits for the
// D3D11 side's signal of shared_fence_value. The shared texture stays in COMMON and is promoted to COPY_SOURCE
// implicitly. Returns the Present status or the first failure. timing (optional) receives the back buffer wait and the
// Present call.
inline HRESULT PresentSharedFrame(ID3D12Resource* source, uint64_t shared_fence_value, UINT sync_interval, bool tearing,
                                  Presenter* presenter, FrameTiming* timing) {
  const UINT back_buffer_index = presenter->swapchain->GetCurrentBackBufferIndex();
  const uint64_t wait_start = (timing != nullptr) ? CounterNow() : 0u;
  // The allocator of this back buffer may still be in use by a frame the GPU has not finished.
  if (presenter->frame_fence->GetCompletedValue() < presenter->allocator_fence_values[back_buffer_index]) {
    const HRESULT wait_hr = presenter->frame_fence->SetEventOnCompletion(presenter->allocator_fence_values[back_buffer_index],
                                                                        presenter->frame_event.get());
    if (FAILED(wait_hr)) return wait_hr;
    WaitForSingleObject(presenter->frame_event.get(), INFINITE);
  }
  if (timing != nullptr) {
    timing->back_buffer_wait = CounterNow() - wait_start;
  }
  Microsoft::WRL::ComPtr<ID3D12Resource> back_buffer;
  HRESULT hr = presenter->swapchain->GetBuffer(back_buffer_index, IID_PPV_ARGS(back_buffer.GetAddressOf()));
  if (SUCCEEDED(hr)) {
    hr = presenter->allocators[back_buffer_index]->Reset();
  }
  if (SUCCEEDED(hr)) {
    hr = presenter->command_list->Reset(presenter->allocators[back_buffer_index].Get(), nullptr);
  }
  if (FAILED(hr)) return hr;
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = back_buffer.Get();
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
  barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
  presenter->command_list->ResourceBarrier(1u, &barrier);
  presenter->command_list->CopyResource(back_buffer.Get(), source);
  std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  presenter->command_list->ResourceBarrier(1u, &barrier);
  hr = presenter->command_list->Close();
  if (FAILED(hr)) return hr;
  hr = presenter->queue->Wait(presenter->shared_fence.Get(), shared_fence_value);
  if (FAILED(hr)) return hr;
  ID3D12CommandList* const command_lists[] = {presenter->command_list.Get()};
  presenter->queue->ExecuteCommandLists(1u, command_lists);
  const UINT present_flags =
      ((sync_interval == 0u && tearing && presenter->allow_tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u);
  const uint64_t present_start = (timing != nullptr) ? CounterNow() : 0u;
  hr = presenter->swapchain->Present(sync_interval, present_flags);
  if (timing != nullptr) {
    timing->present_call = CounterNow() - present_start;
  }
  if (FAILED(hr)) return hr;
  presenter->frame_fence_value += 1u;
  presenter->allocator_fence_values[back_buffer_index] = presenter->frame_fence_value;
  const HRESULT signal_hr = presenter->queue->Signal(presenter->frame_fence.Get(), presenter->frame_fence_value);
  return FAILED(signal_hr) ? signal_hr : hr;
}

inline void WaitPresenterIdle(Presenter* presenter) {
  presenter->frame_fence_value += 1u;
  if (SUCCEEDED(presenter->queue->Signal(presenter->frame_fence.Get(), presenter->frame_fence_value))
      && SUCCEEDED(presenter->frame_fence->SetEventOnCompletion(presenter->frame_fence_value, presenter->frame_event.get()))) {
    WaitForSingleObject(presenter->frame_event.get(), INFINITE);
  }
}

enum class Reason : uint8_t {
  OFF,
  PRESENTING,
  NOT_D3D11,
  UNSUPPORTED_COLOR_SPACE,
  UNSUPPORTED_FORMAT,
  EXCLUSIVE_FULLSCREEN,
  WAITING_FOR_WINDOW,
  DEVICE_FAILED,
  PRESENTER_DEVICE_WRAPPED,
  WINDOW_FAILED,
  SWAPCHAIN_FAILED,
  SHARED_FRAME_FAILED,
  PRESENT_FAILED,
};

// Read by the status line and by the debug log's reason events.
inline const char* ReasonName(Reason reason) {
  switch (reason) {
    case Reason::OFF: return "off";
    case Reason::PRESENTING: return "presenting";
    case Reason::NOT_D3D11: return "not d3d11";
    case Reason::UNSUPPORTED_COLOR_SPACE: return "unsupported colour space";
    case Reason::UNSUPPORTED_FORMAT: return "unsupported format";
    case Reason::EXCLUSIVE_FULLSCREEN: return "exclusive fullscreen";
    case Reason::WAITING_FOR_WINDOW: return "waiting for the game window thread";
    case Reason::DEVICE_FAILED: return "device failed";
    case Reason::PRESENTER_DEVICE_WRAPPED: return "presenter device wrapped by ReShade";
    case Reason::WINDOW_FAILED: return "child window failed";
    case Reason::SWAPCHAIN_FAILED: return "swapchain failed";
    case Reason::SHARED_FRAME_FAILED: return "shared frame failed";
    case Reason::PRESENT_FAILED: return "present failed";
  }
  return "unknown";
}

// The game's side of the current frame, for the debug log. It outlives the presenter: while the presenter is waiting for
// the child window, blocked or failed, this is the only game state the report has. Refreshed only while the Debug Log is
// on, and left alone by TeardownSwapchain.
struct GameFrameSnapshot {
  HWND game_hwnd = nullptr;
  uint32_t game_window_thread_id = 0u;
  uint32_t present_thread_id = 0u;
  RECT client_rect = {};
  bool exclusive_fullscreen = false;
  uint32_t back_buffer_width = 0u;
  uint32_t back_buffer_height = 0u;
  DXGI_FORMAT back_buffer_format = DXGI_FORMAT_UNKNOWN;
  reshade::api::color_space color_space = reshade::api::color_space::unknown;
};

struct State {
  std::shared_mutex mutex;
  // The device, queue and fences live for the process once created; only the swapchain and the shared frame follow the
  // game swapchain.
  Presenter presenter;
  Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
  Microsoft::WRL::ComPtr<ID3D11Device5> device11;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context11;
  SharedFrame11 shared;
  // The spare shared frame and its presenter-side opening, swapped with shared/presenter.shared_texture once per frame,
  // so D3D11 writes one set while the presenter may still read the other.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> shared_spare_texture;
  UniqueHandle shared_spare_handle;
  Microsoft::WRL::ComPtr<ID3D12Resource> shared_spare_texture12;
  uint64_t slot_frame = UINT64_MAX;  // presented_frames value of the last set swap
  UniqueHandle slot_event;           // signalled by the presenter's frame fence for the CPU slot wait (created on first use)
  uint64_t release_value = 0u;       // presenter frame-fence value after the present that read the current set
  uint64_t spare_release_value = 0u;
  // The presenter's frame fence opened on D3D11: the GPU-wait fallback when the CPU slot wait times out.
  Microsoft::WRL::ComPtr<ID3D11Fence> consumed_fence11;
  ID3D11Resource* back_buffer11 = nullptr;
  void* game_swapchain = nullptr;
  HWND game_hwnd = nullptr;
  HWND child_hwnd = nullptr;
  // The game swapchain's colour space, recorded by the present event: effect_runtime has no colour space getter.
  void* color_space_swapchain = nullptr;
  reshade::api::color_space game_color_space = reshade::api::color_space::unknown;
  uint32_t width = 0u;
  uint32_t height = 0u;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint64_t presented_frames = 0u;
  // Snapshot of the game's present state, for the debug log only (see GameFrameSnapshot).
  GameFrameSnapshot game_snapshot;
  DXGI_SWAP_CHAIN_DESC game_swapchain_desc = {};
  bool game_swapchain_desc_valid = false;
  // Re-derived every frame where the skip is armed; the game swapchain keeps its redirected vtable across a teardown.
  bool present_redirected = false;
  // The game's last native Present pacing, recorded by the native Present hooks. reshade_present runs before the same
  // frame's native Present, so the presenter uses the previous frame's values; until one is recorded it presents without
  // a sync interval and tears only if its swapchain allows it.
  std::atomic<UINT> game_sync_interval = 0u;
  std::atomic<bool> game_tearing = false;
  std::atomic<bool> game_present_recorded = false;
  // Effective pacing of the last presenter present, for the status line.
  UINT present_sync_interval = 0u;
  bool present_tearing = false;
  // Set by a failure, cleared when the mode is turned off or the game swapchain is destroyed, so a failing setup is not
  // retried every frame.
  bool failed = false;
  Reason reason = Reason::OFF;
  uint32_t last_hr = 0u;
  std::string failure;
  std::string present_hook_failure;
};

// Called before the frame's first D3D11 write to the shared texture. Swaps in the spare set, then makes the D3D11 queue
// wait for the presenter's release of it (two presents ago), issuing the wait only when the fence has not passed
// already. Caller holds the mutex.
inline void AcquireFrameSlot(State* state, bool recording) {
  if (state->slot_frame == state->presented_frames) return;
  state->slot_frame = state->presented_frames;
  std::swap(state->shared.texture, state->shared_spare_texture);
  std::swap(state->presenter.shared_texture, state->shared_spare_texture12);
  std::swap(state->release_value, state->spare_release_value);
  if (state->presenter.frame_fence->GetCompletedValue() >= state->release_value) return;
  if (state->slot_event == nullptr) {
    state->slot_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  }
  // CPU wait: D3D11 work submitted after this runs after the presenter's release, keeping a cross-device wait off the
  // D3D11 queue. Bounded: a presenter that stops progressing falls back to the GPU wait below.
  const bool released =
      state->slot_event != nullptr
      && SUCCEEDED(state->presenter.frame_fence->SetEventOnCompletion(state->release_value, state->slot_event.get()))
      && WaitForSingleObject(state->slot_event.get(), 1000u) == WAIT_OBJECT_0;
  if (released) return;
  if (recording) {
    g_report.slot_timeouts.fetch_add(1u, std::memory_order_relaxed);
  }
  state->context11->Wait(state->consumed_fence11.Get(), state->release_value);
}

inline State g_state;

// The presenter's child window never takes input: mouse and keyboard stay with the game window under it.
inline LRESULT CALLBACK ChildWindowProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param) {
  switch (message) {
    case WM_NCHITTEST:
      return HTTRANSPARENT;
    case WM_ERASEBKGND:
      return 1;
    default:
      break;
  }
  return DefWindowProcW(hwnd, message, w_param, l_param);
}

// CS3 presents on a render thread that does not own its window, and that thread never pumps messages: a window created
// there could not be resized or destroyed. The present thread posts a request and a WH_GETMESSAGE hook on the game
// window's thread creates the window inside that thread's message loop. The request has its own lock because the window
// thread must never take g_state.mutex; the only lock order is g_state.mutex then this one.
struct ChildWindowRequest {
  std::shared_mutex mutex;
  // Set under the mutex; also read without it by the mode-off path so a pending request is not left behind.
  std::atomic<bool> pending{false};
  // Request token: a mismatch means the request was cancelled.
  uint32_t id = 0u;
  HWND parent = nullptr;
  uint32_t width = 0u;
  uint32_t height = 0u;
  HWND result = nullptr;
  uint32_t error = 0u;
  bool done = false;
  HHOOK hook = nullptr;
  uint64_t start_tick = 0u;
};

inline ChildWindowRequest g_child_window_request;

inline UINT ChildWindowCreateMessage() {
  static const UINT message = RegisterWindowMessageW(CHILD_WINDOW_CREATE_MESSAGE);
  return message;
}

// Runs on the game window's thread inside its message loop. Never takes g_state.mutex and never holds the request lock
// across a window call.
inline LRESULT CALLBACK ChildWindowCreateHookProc(int code, WPARAM w_param, LPARAM l_param) {
  if (code == HC_ACTION && w_param == PM_REMOVE) {
    const auto* message = reinterpret_cast<const MSG*>(l_param);  // NOLINT(performance-no-int-to-ptr)
    if (message != nullptr && message->message == ChildWindowCreateMessage()) {
      uint32_t request_id = 0u;
      HWND parent = nullptr;
      uint32_t width = 0u;
      uint32_t height = 0u;
      bool matches = false;
      {
        const std::shared_lock lock(g_child_window_request.mutex);
        const ChildWindowRequest& request = g_child_window_request;
        matches = request.pending.load(std::memory_order_relaxed)
                  && request.id == static_cast<uint32_t>(message->wParam) && request.parent == message->hwnd;
        request_id = request.id;
        parent = request.parent;
        width = request.width;
        height = request.height;
      }
      if (matches) {
        static const HMODULE window_module = [] {
          HMODULE module = nullptr;
          GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCWSTR>(&ChildWindowProc), &module);
          const WNDCLASSEXW window_class = {
              .cbSize = sizeof(WNDCLASSEXW),
              .style = 0u,
              .lpfnWndProc = ChildWindowProc,
              .cbClsExtra = 0,
              .cbWndExtra = 0,
              .hInstance = module,
              .hIcon = nullptr,
              .hCursor = nullptr,
              .hbrBackground = nullptr,
              .lpszMenuName = nullptr,
              .lpszClassName = CHILD_WINDOW_CLASS,
              .hIconSm = nullptr,
          };
          RegisterClassExW(&window_class);
          return module;
        }();
        const HWND child = CreateWindowExW(WS_EX_NOPARENTNOTIFY, CHILD_WINDOW_CLASS, L"",
                                           WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPSIBLINGS, 0, 0,
                                           static_cast<int>(width), static_cast<int>(height), parent, nullptr,
                                           window_module, nullptr);
        const uint32_t error = (child != nullptr) ? 0u : GetLastError();
        bool adopted = false;
        {
          const std::unique_lock lock(g_child_window_request.mutex);
          ChildWindowRequest& request = g_child_window_request;
          if (request.pending.load(std::memory_order_relaxed) && request.id == request_id) {
            request.result = child;
            request.error = error;
            request.done = true;
            adopted = true;
          }
        }
        if (!adopted && child != nullptr) {
          DestroyWindow(child);
        }
        if (adopted) {
          RecordEvent("child window created hwnd=%p error=%u", reinterpret_cast<void*>(child), error);
        }
      }
    }
  }
  return CallNextHookEx(nullptr, code, w_param, l_param);
}

// Cancels the pending request (if any): the id bump makes a hook that is still inside CreateWindowExW destroy the
// window it created, and a window already created but never adopted is closed by the game's own message loop.
inline void CancelChildWindowRequest() {
  HHOOK hook = nullptr;
  HWND unadopted = nullptr;
  {
    const std::unique_lock lock(g_child_window_request.mutex);
    ChildWindowRequest& request = g_child_window_request;
    request.id += 1u;
    request.pending.store(false, std::memory_order_relaxed);
    request.done = false;
    hook = request.hook;
    unadopted = request.result;
    request.hook = nullptr;
    request.result = nullptr;
    request.error = 0u;
    request.parent = nullptr;
  }
  if (hook != nullptr) {
    UnhookWindowsHookEx(hook);
  }
  if (unadopted != nullptr) {
    PostMessageW(unadopted, WM_CLOSE, 0u, 0);
  }
}

// The game's own swapchain is covered by the presenter window. For every frame the presenter showed, its DXGI Present
// is skipped: ReShade's present events, effects and overlay already ran before it, so only one swapchain presents.
// Only the game's swapchain object is redirected, through its own copy of its vtable: DXGI's shared swapchain vtable
// stays untouched, because overlays (the Steam overlay) hook every new swapchain by patching the function its Present
// slot points to, and a patched shared slot made them hook our function and crash.
inline std::atomic<void*> g_skip_present_of{nullptr};
inline std::atomic<HRESULT> g_skipped_present_result{S_OK};
using NativePresent = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using NativePresent1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
inline NativePresent g_native_present = nullptr;
inline NativePresent1 g_native_present1 = nullptr;
// DXGI's swapchain vtable has 47 entries (10.0.26100); the copy covers it with room to spare.
inline constexpr size_t GAME_VTABLE_COPY_SIZE = 64u;
// Copies handed to game swapchain objects; never freed (an object may outlive the frame that redirected it).
inline std::vector<std::unique_ptr<std::array<void*, GAME_VTABLE_COPY_SIZE>>> g_game_vtables;

// Consumes this frame's skip when it names swapchain; test presents always pass through.
inline bool SkipGamePresent(void* swapchain, UINT flags) {
  if ((flags & DXGI_PRESENT_TEST) != 0u) return false;
  void* expected = swapchain;
  if (!g_skip_present_of.compare_exchange_strong(expected, nullptr)) return false;
  return true;
}

inline HRESULT STDMETHODCALLTYPE OnNativePresent(IDXGISwapChain* swapchain, UINT sync_interval, UINT flags) {
  g_state.game_sync_interval.store(sync_interval, std::memory_order_relaxed);
  g_state.game_tearing.store((flags & DXGI_PRESENT_ALLOW_TEARING) != 0u, std::memory_order_relaxed);
  g_state.game_present_recorded.store(true, std::memory_order_relaxed);
  if (SkipGamePresent(swapchain, flags)) {
    if (DebugLogOn()) {
      g_report.native_skipped.fetch_add(1u, std::memory_order_relaxed);
    }
    return g_skipped_present_result.load(std::memory_order_relaxed);
  }
  if (DebugLogOn()) {
    g_report.native_passed.fetch_add(1u, std::memory_order_relaxed);
  }
  return g_native_present(swapchain, sync_interval, flags);
}

inline HRESULT STDMETHODCALLTYPE OnNativePresent1(IDXGISwapChain1* swapchain, UINT sync_interval, UINT flags,
                                                  const DXGI_PRESENT_PARAMETERS* parameters) {
  g_state.game_sync_interval.store(sync_interval, std::memory_order_relaxed);
  g_state.game_tearing.store((flags & DXGI_PRESENT_ALLOW_TEARING) != 0u, std::memory_order_relaxed);
  g_state.game_present_recorded.store(true, std::memory_order_relaxed);
  if (SkipGamePresent(swapchain, flags)) {
    if (DebugLogOn()) {
      g_report.native_skipped.fetch_add(1u, std::memory_order_relaxed);
    }
    return g_skipped_present_result.load(std::memory_order_relaxed);
  }
  if (DebugLogOn()) {
    g_report.native_passed.fetch_add(1u, std::memory_order_relaxed);
  }
  return g_native_present1(swapchain, sync_interval, flags, parameters);
}

// Releases everything tied to one game swapchain. The presenter device and queue stay (see State).
inline void TeardownSwapchain(State* state) {
  const bool had_presenter = state->presenter.swapchain != nullptr || state->child_hwnd != nullptr;
  if (state->presenter.swapchain != nullptr) {
    WaitPresenterIdle(&state->presenter);
  }
  state->presenter.swapchain.Reset();
  state->presenter.shared_texture.Reset();
  state->presenter.shared_fence.Reset();
  if (state->child_hwnd != nullptr) {
    // DestroyWindow works only on the window's own thread; elsewhere the game's message loop destroys it on WM_CLOSE.
    if (GetWindowThreadProcessId(state->child_hwnd, nullptr) == GetCurrentThreadId()) {
      DestroyWindow(state->child_hwnd);
    } else {
      PostMessageW(state->child_hwnd, WM_CLOSE, 0u, 0);
    }
  }
  state->child_hwnd = nullptr;
  state->shared = {};
  state->shared_spare_texture.Reset();
  state->shared_spare_handle.reset();
  state->shared_spare_texture12.Reset();
  state->slot_frame = UINT64_MAX;
  state->game_present_recorded.store(false, std::memory_order_relaxed);
  state->release_value = 0u;
  state->spare_release_value = 0u;
  state->back_buffer11 = nullptr;
  state->game_swapchain = nullptr;
  state->game_hwnd = nullptr;
  state->width = 0u;
  state->height = 0u;
  state->format = DXGI_FORMAT_UNKNOWN;
  state->game_swapchain_desc_valid = false;
  CancelChildWindowRequest();
  if (had_presenter) {
    RecordEvent("presenter swapchain torn down");
  }
}

// destroy_swapchain fires before ResizeBuffers and before the final release; the presenter rebuilds on the next present.
inline void OnDestroySwapchain(reshade::api::swapchain* swapchain, bool /*resize*/) {
  void* const game_swapchain = reinterpret_cast<void*>(swapchain->get_native());  // NOLINT(performance-no-int-to-ptr)
  const std::unique_lock lock(g_state.mutex);
  if (g_state.game_swapchain != game_swapchain) return;
  TeardownSwapchain(&g_state);
  g_state.failed = false;
}

// The present event runs on the present thread before ReShade renders its effects, so before reshade_present.
inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* swapchain,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  if (g_mode < 0.5f) return;
  const reshade::api::color_space color_space = swapchain->get_color_space();
  void* const game_swapchain = reinterpret_cast<void*>(swapchain->get_native());  // NOLINT(performance-no-int-to-ptr)
  const std::unique_lock lock(g_state.mutex);
  g_state.color_space_swapchain = game_swapchain;
  g_state.game_color_space = color_space;
}

inline void OnReShadePresent(reshade::api::effect_runtime* runtime) {
  // A skip is armed only by this frame's successful presenter present (below); anything earlier fails open.
  g_skip_present_of.store(nullptr, std::memory_order_relaxed);
  FrameReport frame_report;
  frame_report.enabled = DebugReportTick();
  if (frame_report.enabled) {
    frame_report.start_tick = CounterNow();
  }
  // Records the state change (and only a change) into the debug log's event ring.
  const auto set_reason = [](Reason reason, HRESULT hr) {
    const bool changed = g_state.reason != reason || g_state.last_hr != static_cast<uint32_t>(hr);
    g_state.reason = reason;
    g_state.last_hr = static_cast<uint32_t>(hr);
    g_state.failure = g_state.presenter.failure;
    if (!changed) {
      return;
    }
    RecordEvent("reason: %s hr=0x%08x game back buffer %ux%u format=%u presenter color_space=%u%s%s", ReasonName(reason),
                static_cast<uint32_t>(hr), g_state.game_snapshot.back_buffer_width, g_state.game_snapshot.back_buffer_height,
                static_cast<uint32_t>(g_state.game_snapshot.back_buffer_format), static_cast<uint32_t>(g_state.color_space),
                g_state.failure.empty() ? "" : " failure=", g_state.failure.c_str());
  };
  if (g_mode < 0.5f) {
    const std::unique_lock lock(g_state.mutex);
    if (g_state.child_hwnd != nullptr || g_state.presenter.swapchain != nullptr
        || g_child_window_request.pending.load(std::memory_order_relaxed)) {
      TeardownSwapchain(&g_state);
    }
    g_state.failed = false;
    set_reason(Reason::OFF, S_OK);
    return;
  }
  // Lock rule: every ReShade API call happens before the lock; under it only native D3D11/D3D12/DXGI and window calls.
  reshade::api::device* const device = runtime->get_device();
  const bool is_d3d11 = device->get_api() == reshade::api::device_api::d3d11;
  const reshade::api::resource back_buffer = runtime->get_current_back_buffer();
  const reshade::api::resource_desc back_buffer_desc = device->get_resource_desc(back_buffer);
  auto* const game_swapchain = reinterpret_cast<IDXGISwapChain*>(runtime->get_native());  // NOLINT(performance-no-int-to-ptr)
  const auto game_hwnd = static_cast<HWND>(runtime->get_hwnd());
  auto* const native_device = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
  auto* const back_buffer11 = reinterpret_cast<ID3D11Resource*>(back_buffer.handle);  // NOLINT(performance-no-int-to-ptr)

  // Flip-model formats; the presenter and the shared texture use the UNORM member of an sRGB back buffer's group.
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  switch (static_cast<DXGI_FORMAT>(back_buffer_desc.texture.format)) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      format = DXGI_FORMAT_B8G8R8A8_UNORM;
      break;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      format = DXGI_FORMAT_R8G8B8A8_UNORM;
      break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
      format = DXGI_FORMAT_R10G10B10A2_UNORM;
      break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      break;
    default:
      break;
  }
  BOOL exclusive_fullscreen = FALSE;
  if (is_d3d11) {
    game_swapchain->GetFullscreenState(&exclusive_fullscreen, nullptr);
  }
  const bool minimized = IsIconic(game_hwnd) != FALSE;
  RECT client_rect = {};
  GetClientRect(game_hwnd, &client_rect);
  const uint32_t width = back_buffer_desc.texture.width;
  const uint32_t height = back_buffer_desc.texture.height;

  const std::unique_lock lock(g_state.mutex);
  // Filled before every early return below, so the report shows the game's side even while the presenter is not running.
  if (frame_report.enabled) {
    g_state.game_snapshot = {
        .game_hwnd = game_hwnd,
        .game_window_thread_id = GetWindowThreadProcessId(game_hwnd, nullptr),
        .present_thread_id = GetCurrentThreadId(),
        .client_rect = client_rect,
        .exclusive_fullscreen = exclusive_fullscreen != FALSE,
        .back_buffer_width = width,
        .back_buffer_height = height,
        .back_buffer_format = static_cast<DXGI_FORMAT>(back_buffer_desc.texture.format),
        .color_space = g_state.game_color_space,
    };
  }
  // No present event seen for this swapchain yet (first frame after creation): wait one frame for its colour space.
  if (g_state.color_space_swapchain != game_swapchain) return;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  Reason unsupported_color_space = Reason::PRESENTING;
  switch (g_state.game_color_space) {
    case reshade::api::color_space::hdr10_st2084:
      color_space = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
      break;
    case reshade::api::color_space::extended_srgb_linear:
    case reshade::api::color_space::hdr10_hlg:
      unsupported_color_space = Reason::UNSUPPORTED_COLOR_SPACE;
      break;
    default:
      // sRGB and unknown present as SDR.
      break;
  }
  const auto fail = [&](Reason reason, HRESULT hr) {
    set_reason(reason, hr);
    TeardownSwapchain(&g_state);
    g_state.failed = true;
  };
  if (g_state.failed) return;
  Reason blocked = Reason::PRESENTING;
  if (!is_d3d11) {
    blocked = Reason::NOT_D3D11;
  } else if (unsupported_color_space != Reason::PRESENTING) {
    blocked = unsupported_color_space;
  } else if (format == DXGI_FORMAT_UNKNOWN) {
    blocked = Reason::UNSUPPORTED_FORMAT;
  } else if (exclusive_fullscreen != FALSE) {
    blocked = Reason::EXCLUSIVE_FULLSCREEN;
  }
  if (blocked != Reason::PRESENTING) {
    set_reason(blocked, S_OK);
    TeardownSwapchain(&g_state);
    return;
  }
  if (minimized) return;

  const bool mirrors_swapchain = g_state.presenter.swapchain != nullptr && g_state.game_swapchain == game_swapchain
                                 && g_state.game_hwnd == game_hwnd && g_state.width == width
                                 && g_state.height == height && g_state.format == format
                                 && g_state.color_space == color_space;
  if (!mirrors_swapchain) {
    // A pending window request is not a presenter to tear down: TeardownSwapchain would cancel it every frame.
    if (g_state.presenter.swapchain != nullptr || g_state.child_hwnd != nullptr) {
      TeardownSwapchain(&g_state);
    }
    if (g_state.presenter.device == nullptr) {
      Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
      Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
      HRESULT hr = native_device->QueryInterface(IID_PPV_ARGS(dxgi_device.GetAddressOf()));
      if (SUCCEEDED(hr)) {
        hr = dxgi_device->GetAdapter(adapter.GetAddressOf());
      }
      if (SUCCEEDED(hr)) {
        hr = native_device->QueryInterface(IID_PPV_ARGS(g_state.device11.ReleaseAndGetAddressOf()));
      }
      if (SUCCEEDED(hr)) {
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        g_state.device11->GetImmediateContext(context.GetAddressOf());
        hr = context.As(&g_state.context11);
      }
      if (SUCCEEDED(hr)) {
        hr = CreatePresenterDevice(adapter.Get(), &g_state.presenter);
      }
      // ReShade's D3D12GetInterface hook only forwards; a ReShade-wrapped device here would let ReShade wrap the
      // presenter's queue and swapchain, so it is refused.
      ID3D12Device* presenter_device = g_state.presenter.device.Get();
      if (SUCCEEDED(hr) && renodx::utils::directx::NativeFromReShadeProxy(&presenter_device)) {
        g_state.presenter = {};
        fail(Reason::PRESENTER_DEVICE_WRAPPED, E_NOINTERFACE);
        return;
      }
      if (SUCCEEDED(hr)) {
        // The game folder's dxgi.dll is ReShade. A factory from System32's dxgi.dll, loaded by full path (a bare name
        // returns the loaded ReShade module), keeps ReShade off the presenter's swapchain. The module stays loaded.
        hr = E_NOINTERFACE;
        std::array<wchar_t, MAX_PATH> system_directory = {};
        const UINT system_length = GetSystemDirectoryW(system_directory.data(), static_cast<UINT>(system_directory.size()));
        HMODULE system_dxgi = nullptr;
        if (system_length != 0u && system_length < system_directory.size()) {
          system_dxgi = LoadLibraryExW((std::filesystem::path(system_directory.data()) / L"dxgi.dll").c_str(), nullptr,
                                       LOAD_LIBRARY_SEARCH_SYSTEM32);
        }
        if (system_dxgi != nullptr) {
          const auto create_factory =
              reinterpret_cast<decltype(&CreateDXGIFactory2)>(GetProcAddress(system_dxgi, "CreateDXGIFactory2"));
          if (create_factory != nullptr) {
            hr = create_factory(0u, IID_PPV_ARGS(g_state.factory.ReleaseAndGetAddressOf()));
          }
        }
      }
      if (SUCCEEDED(hr)) {
        HANDLE consumed_handle = nullptr;
        hr = g_state.presenter.device->CreateSharedHandle(g_state.presenter.frame_fence.Get(), nullptr, GENERIC_ALL, nullptr,
                                                          &consumed_handle);
        const UniqueHandle consumed_handle_owner(consumed_handle);
        if (SUCCEEDED(hr)) {
          hr = g_state.device11->OpenSharedFence(consumed_handle, IID_PPV_ARGS(g_state.consumed_fence11.ReleaseAndGetAddressOf()));
        }
      }
      if (FAILED(hr)) {
        g_state.presenter = {};
        g_state.consumed_fence11.Reset();
        fail(Reason::DEVICE_FAILED, hr);
        return;
      }
    }
    if (g_state.child_hwnd == nullptr) {
      // Adopt the window the game window's thread created (see ChildWindowCreateHookProc), or ask for one.
      HWND created = nullptr;
      uint32_t creation_error = 0u;
      HHOOK completed_hook = nullptr;
      bool cancelled = false;
      bool timed_out = false;
      bool waiting = false;
      bool stale_parent = false;
      {
        const std::unique_lock request_lock(g_child_window_request.mutex);
        ChildWindowRequest& request = g_child_window_request;
        if (request.pending.load(std::memory_order_relaxed) && request.done) {
          created = request.result;
          creation_error = request.error;
          completed_hook = request.hook;
          stale_parent = request.parent != game_hwnd;
          request.pending.store(false, std::memory_order_relaxed);
          request.done = false;
          request.result = nullptr;
          request.parent = nullptr;
          request.hook = nullptr;
        } else if (request.pending.load(std::memory_order_relaxed)) {
          timed_out = GetTickCount64() - request.start_tick > CHILD_WINDOW_REQUEST_TIMEOUT_MS;
          cancelled = timed_out || request.parent != game_hwnd;
          waiting = !cancelled;
        }
      }
      if (completed_hook != nullptr) {
        UnhookWindowsHookEx(completed_hook);
      }
      if (stale_parent) {
        // Created for a previous game window: close it (its owner is the game window's thread) and ask again below.
        if (created != nullptr) {
          PostMessageW(created, WM_CLOSE, 0u, 0);
        }
        created = nullptr;
        creation_error = 0u;
      }
      if (cancelled) {
        CancelChildWindowRequest();
      }
      if (waiting) {
        set_reason(Reason::WAITING_FOR_WINDOW, S_OK);
        return;
      }
      if (timed_out) {
        RecordEvent("child window request timed out");
        fail(Reason::WINDOW_FAILED, HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        return;
      }
      if (creation_error != 0u) {
        fail(Reason::WINDOW_FAILED, HRESULT_FROM_WIN32(creation_error));
        return;
      }
      if (created != nullptr && IsWindow(created) == FALSE) {
        // Created by the window thread but already gone. The handle is dead and may be recycled, so it is not messaged.
        created = nullptr;
      }
      if (created != nullptr) {
        g_state.child_hwnd = created;
        RecordEvent("child window adopted hwnd=%p", reinterpret_cast<void*>(created));
      } else {
        uint32_t request_id = 0u;
        {
          const std::unique_lock request_lock(g_child_window_request.mutex);
          ChildWindowRequest& request = g_child_window_request;
          request.id += 1u;
          request_id = request.id;
          request.parent = game_hwnd;
          request.width = static_cast<uint32_t>(client_rect.right);
          request.height = static_cast<uint32_t>(client_rect.bottom);
          request.result = nullptr;
          request.error = 0u;
          request.done = false;
          request.start_tick = GetTickCount64();
          request.hook = nullptr;
          request.pending.store(true, std::memory_order_relaxed);
        }
        // The game window's thread calls the hook into this module: pin it before the first request.
        HMODULE own_module = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&ChildWindowCreateHookProc), &own_module);
        HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, ChildWindowCreateHookProc, nullptr,
                                       GetWindowThreadProcessId(game_hwnd, nullptr));
        DWORD error = ERROR_SUCCESS;
        if (hook == nullptr) {
          error = GetLastError();
        } else {
          // No cancel can interleave while g_state.mutex is held, so the hook always belongs to this request.
          const std::unique_lock request_lock(g_child_window_request.mutex);
          g_child_window_request.hook = hook;
        }
        if (error == ERROR_SUCCESS) {
          RecordEvent("child window requested id=%u %ux%u", request_id, static_cast<uint32_t>(client_rect.right),
                      static_cast<uint32_t>(client_rect.bottom));
          if (PostMessageW(game_hwnd, ChildWindowCreateMessage(), static_cast<WPARAM>(request_id), 0) == FALSE) {
            error = GetLastError();
          }
        }
        if (error != ERROR_SUCCESS) {
          CancelChildWindowRequest();
          fail(Reason::WINDOW_FAILED, HRESULT_FROM_WIN32(error));
          return;
        }
        // This frame presents natively; the next frame adopts the window.
        set_reason(Reason::WAITING_FOR_WINDOW, S_OK);
        return;
      }
    }
    HRESULT hr = CreatePresenterSwapchain(g_state.factory.Get(), g_state.child_hwnd, width, height, format, color_space,
                                          &g_state.presenter);
    if (FAILED(hr)) {
      fail(Reason::SWAPCHAIN_FAILED, hr);
      return;
    }
    hr = CreateSharedFrame11(g_state.device11.Get(), width, height, format, &g_state.shared);
    if (SUCCEEDED(hr)) {
      hr = OpenSharedFrame(g_state.shared.texture_handle.get(), g_state.shared.fence_handle.get(), &g_state.presenter);
    }
    if (SUCCEEDED(hr)) {
      hr = CreateSharedTexture11(g_state.device11.Get(), width, height, format,
                                 static_cast<UINT>(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE),
                                 &g_state.shared_spare_texture, &g_state.shared_spare_handle);
    }
    if (SUCCEEDED(hr)) {
      hr = g_state.presenter.device->OpenSharedHandle(g_state.shared_spare_handle.get(),
                                                      IID_PPV_ARGS(g_state.shared_spare_texture12.ReleaseAndGetAddressOf()));
    }
    if (FAILED(hr)) {
      fail(Reason::SHARED_FRAME_FAILED, hr);
      return;
    }
    g_state.game_swapchain = game_swapchain;
    g_state.game_hwnd = game_hwnd;
    g_state.width = width;
    g_state.height = height;
    g_state.format = format;
    g_state.color_space = color_space;
    g_state.presenter.failure.clear();
    DXGI_SWAP_CHAIN_DESC game_desc = {};
    if (SUCCEEDED(game_swapchain->GetDesc(&game_desc))) {
      g_state.game_swapchain_desc = game_desc;
      g_state.game_swapchain_desc_valid = true;
    }
    if (frame_report.enabled) {
      g_report.swapchain_builds.fetch_add(1u, std::memory_order_relaxed);
    }
    RecordEvent("swapchain built %ux%u format=%u color_space=%u", width, height, static_cast<uint32_t>(format),
                static_cast<uint32_t>(color_space));
  }
  // The child follows the game's client area; DXGI stretches the presenter swapchain to it as it does the game's own.
  // The window belongs to the game window's thread, so the move must not wait for it.
  RECT child_rect = {};
  GetClientRect(g_state.child_hwnd, &child_rect);
  if (child_rect.right != client_rect.right || child_rect.bottom != client_rect.bottom) {
    SetWindowPos(g_state.child_hwnd, nullptr, 0, 0, client_rect.right, client_rect.bottom,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
  }
  // The presenter shows the frame at the game's own pacing. This runs before the frame's native Present, so it uses the
  // pacing the game asked for its previous Present; before one is recorded it presents unsynced and tears only if the
  // presenter swapchain was created with tearing support.
  const bool game_present_recorded = g_state.game_present_recorded.load(std::memory_order_relaxed);
  const UINT game_sync_interval = game_present_recorded ? g_state.game_sync_interval.load(std::memory_order_relaxed) : 0u;
  const bool game_tearing = !game_present_recorded || g_state.game_tearing.load(std::memory_order_relaxed);
  g_state.back_buffer11 = back_buffer11;
  // The frame uses the set the presenter released two presents ago.
  const uint64_t slot_start = frame_report.enabled ? CounterNow() : 0u;
  AcquireFrameSlot(&g_state, frame_report.enabled);
  if (frame_report.enabled) {
    frame_report.timing.slot_wait = CounterNow() - slot_start;
  }
  const uint64_t copy_start = frame_report.enabled ? CounterNow() : 0u;
  g_state.context11->CopyResource(g_state.shared.texture.Get(), back_buffer11);
  g_state.shared.fence_value += 1u;
  HRESULT present_hr = g_state.context11->Signal(g_state.shared.fence.Get(), g_state.shared.fence_value);
  g_state.context11->Flush();
  if (frame_report.enabled) {
    frame_report.timing.copy_signal = CounterNow() - copy_start;
  }
  // A later milestone hands a generated frame to the presenter here; without a backend it shows the copied frame.
  ID3D12Resource* const present_source = g_state.presenter.shared_texture.Get();
  if (SUCCEEDED(present_hr)) {
    present_hr = PresentSharedFrame(present_source, g_state.shared.fence_value, game_sync_interval, game_tearing,
                                    &g_state.presenter, frame_report.enabled ? &frame_report.timing : nullptr);
  }
  if (FAILED(present_hr)) {
    fail(Reason::PRESENT_FAILED, present_hr);
    return;
  }
  g_state.present_sync_interval = game_sync_interval;
  g_state.present_tearing = game_sync_interval == 0u && game_tearing && g_state.presenter.allow_tearing;
  // This present read the current set: it is free once the frame fence passes.
  g_state.release_value = g_state.presenter.frame_fence_value;
  auto** const game_vtable = *reinterpret_cast<void***>(game_swapchain);
  if (game_vtable[8] != reinterpret_cast<void*>(&OnNativePresent) && g_state.present_hook_failure.empty()) {
    // The copied range must be readable (a wrapper's vtable may be shorter than DXGI's).
    MEMORY_BASIC_INFORMATION memory = {};
    const bool readable =
        VirtualQuery(game_vtable, &memory, sizeof(memory)) != 0u && memory.State == MEM_COMMIT
        && (memory.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) != 0u
        && reinterpret_cast<const uint8_t*>(game_vtable + GAME_VTABLE_COPY_SIZE)
               <= static_cast<const uint8_t*>(memory.BaseAddress) + memory.RegionSize;
    const auto original_present = reinterpret_cast<NativePresent>(game_vtable[8]);
    const auto original_present1 = (readable ? reinterpret_cast<NativePresent1>(game_vtable[22]) : nullptr);
    if (!readable) {
      g_state.present_hook_failure = "game swapchain vtable not readable";
    } else if ((g_native_present != nullptr && g_native_present != original_present)
               || (g_native_present1 != nullptr && g_native_present1 != original_present1)) {
      g_state.present_hook_failure = "game swapchain Present differs from the redirected one";
    } else {
      if (g_game_vtables.empty()) {
        // Pinned: a redirected object calls into this module for as long as it lives.
        HMODULE own_module = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&OnNativePresent), &own_module);
      }
      auto vtable_copy = std::make_unique<std::array<void*, GAME_VTABLE_COPY_SIZE>>();
      std::copy_n(game_vtable, GAME_VTABLE_COPY_SIZE, vtable_copy->begin());
      (*vtable_copy)[8] = reinterpret_cast<void*>(&OnNativePresent);
      (*vtable_copy)[22] = reinterpret_cast<void*>(&OnNativePresent1);
      g_native_present = original_present;
      g_native_present1 = original_present1;
      *reinterpret_cast<void***>(game_swapchain) = vtable_copy->data();
      g_game_vtables.push_back(std::move(vtable_copy));
      RecordEvent("game swapchain present redirected (own vtable copy)");
    }
    if (!g_state.present_hook_failure.empty()) {
      RecordEvent("game swapchain present not redirected: %s", g_state.present_hook_failure.c_str());
    }
  }
  const bool present_redirected =
      (*reinterpret_cast<void***>(game_swapchain))[8] == reinterpret_cast<void*>(&OnNativePresent);
  g_state.present_redirected = present_redirected;
  if (present_redirected) {
    g_skipped_present_result.store(present_hr, std::memory_order_relaxed);
    g_skip_present_of.store(game_swapchain, std::memory_order_relaxed);
  }
  g_state.presented_frames += 1u;
  if (frame_report.enabled) {
    g_report.presenter_frames.fetch_add(1u, std::memory_order_relaxed);
  }
  set_reason(Reason::PRESENTING, S_OK);
}

// One panel line: off, running (presenter format and colour space, child window size) or the failure reason.
inline std::string StatusText() {
  const std::shared_lock lock(g_state.mutex);
  if (g_state.reason == Reason::OFF) return "Off";
  char line[384];
  if (g_state.reason == Reason::PRESENTING) {
    const char* format_name = "unknown";
    switch (g_state.format) {
      case DXGI_FORMAT_B8G8R8A8_UNORM: format_name = "b8g8r8a8_unorm"; break;
      case DXGI_FORMAT_R8G8B8A8_UNORM: format_name = "r8g8b8a8_unorm"; break;
      case DXGI_FORMAT_R10G10B10A2_UNORM: format_name = "r10g10b10a2_unorm"; break;
      case DXGI_FORMAT_R16G16B16A16_FLOAT: format_name = "r16g16b16a16_float"; break;
      default: break;
    }
    snprintf(line, sizeof(line), "Running: %s / %s, child %ux%u, sync %u%s", format_name,
             (g_state.color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? "HDR10 (ST.2084/P2020)"
                                                                              : "SDR (sRGB)"),
             g_state.width, g_state.height, g_state.present_sync_interval, (g_state.present_tearing ? " tearing" : ""));
    return line;
  }
  if (g_state.reason == Reason::WAITING_FOR_WINDOW) {
    return "Waiting for the game window thread (child window)";
  }
  snprintf(line, sizeof(line), "Unavailable: %s hr=0x%08x %s", ReasonName(g_state.reason), g_state.last_hr,
           g_state.failure.c_str());
  return line;
}

// Text shown under the status line and copied by Copy Report: one builder for both, and nothing is built while the
// Debug Log is off.
inline std::string ReportText() {
  if (!DebugLogOn()) return {};
  std::string report;
  char line[384];
  snprintf(line, sizeof(line), "Senkiseki DLAA frame generation report\naddon built %s %s\n", __DATE__, __TIME__);
  report += line;
  snprintf(line, sizeof(line), "fg mode: %s\n", g_mode > 0.5f ? "Presenter test" : "Off");
  report += line;
  report += "status: ";
  report += StatusText();
  report += '\n';
  const std::shared_lock lock(g_state.mutex);
  snprintf(line, sizeof(line), "reason: %s hr=0x%08x failed=%s\n", ReasonName(g_state.reason), g_state.last_hr,
           g_state.failed ? "yes" : "no");
  report += line;
  if (!g_state.failure.empty()) {
    report += "failure: " + g_state.failure + '\n';
  }
  snprintf(line, sizeof(line), "game hwnd=%p thread=%u; present thread=%u; child hwnd=%p\n",
           reinterpret_cast<void*>(g_state.game_snapshot.game_hwnd), g_state.game_snapshot.game_window_thread_id,
           g_state.game_snapshot.present_thread_id, reinterpret_cast<void*>(g_state.child_hwnd));
  report += line;
  snprintf(line, sizeof(line), "game client %ux%u; back buffer %ux%u format=%u; reshade colour space %u\n",
           static_cast<uint32_t>(g_state.game_snapshot.client_rect.right),
           static_cast<uint32_t>(g_state.game_snapshot.client_rect.bottom), g_state.game_snapshot.back_buffer_width,
           g_state.game_snapshot.back_buffer_height, static_cast<uint32_t>(g_state.game_snapshot.back_buffer_format),
           static_cast<uint32_t>(g_state.game_snapshot.color_space));
  report += line;
  snprintf(line, sizeof(line), "presenter %ux%u format=%u colour space %u\n", g_state.width, g_state.height,
           static_cast<uint32_t>(g_state.format), static_cast<uint32_t>(g_state.color_space));
  report += line;
  snprintf(line, sizeof(line),
           "game present sync=%u tearing=%u; effective sync=%u tearing=%u; presenter tearing supported=%u\n",
           g_state.game_sync_interval.load(std::memory_order_relaxed),
           g_state.game_tearing.load(std::memory_order_relaxed) ? 1u : 0u, g_state.present_sync_interval,
           g_state.present_tearing ? 1u : 0u, g_state.presenter.allow_tearing ? 1u : 0u);
  report += line;
  if (g_state.game_swapchain_desc_valid) {
    const DXGI_SWAP_CHAIN_DESC& desc = g_state.game_swapchain_desc;
    snprintf(line, sizeof(line),
             "game swapchain: %ux%u format=%u buffers=%u swap_effect=%u flags=0x%08x usage=0x%08x sample=%u windowed=%u\n",
             desc.BufferDesc.Width, desc.BufferDesc.Height, static_cast<uint32_t>(desc.BufferDesc.Format), desc.BufferCount,
             static_cast<uint32_t>(desc.SwapEffect), desc.Flags, desc.BufferUsage, desc.SampleDesc.Count,
             desc.Windowed ? 1u : 0u);
    report += line;
  } else {
    report += "game swapchain: not captured\n";
  }
  snprintf(line, sizeof(line), "exclusive fullscreen=%u; present %s%s%s\n",
           g_state.game_snapshot.exclusive_fullscreen ? 1u : 0u,
           g_state.present_redirected ? "redirected" : "not redirected",
           g_state.present_hook_failure.empty() ? "" : " failure=", g_state.present_hook_failure.c_str());
  report += line;
  report += camera::ReportText();
  // Event ring and timings: the writers only take the report lock, so the state lock above can be held here.
  const std::unique_lock report_lock(g_report.mutex);
  snprintf(line, sizeof(line),
           "counters: presenter frames=%llu native skipped=%llu native passed=%llu slot timeouts=%llu "
           "swapchain builds=%llu\n",
           static_cast<unsigned long long>(g_report.presenter_frames.load(std::memory_order_relaxed)),
           static_cast<unsigned long long>(g_report.native_skipped.load(std::memory_order_relaxed)),
           static_cast<unsigned long long>(g_report.native_passed.load(std::memory_order_relaxed)),
           static_cast<unsigned long long>(g_report.slot_timeouts.load(std::memory_order_relaxed)),
           static_cast<unsigned long long>(g_report.swapchain_builds.load(std::memory_order_relaxed)));
  report += line;
  const uint32_t frames = g_report.frame_filled;
  snprintf(line, sizeof(line), "timing: last %u frames\n", frames);
  report += line;
  if (frames > 0u) {
    snprintf(line, sizeof(line), "%-18s %8s %8s\n", "timer", "avg ms", "max ms");
    report += line;
  }
  const auto append_timing = [&](const char* name, uint64_t FrameTiming::*field) {
    if (frames == 0u) {
      return;
    }
    double sum_ms = 0.0;
    uint64_t max_ticks = 0u;
    for (uint32_t i = 0u; i < frames; ++i) {
      const uint64_t ticks = g_report.frames[i].*field;
      sum_ms += TicksToMs(ticks);
      if (ticks > max_ticks) {
        max_ticks = ticks;
      }
    }
    snprintf(line, sizeof(line), "%-18s %8.3f %8.3f\n", name, sum_ms / static_cast<double>(frames), TicksToMs(max_ticks));
    report += line;
  };
  append_timing("present interval", &FrameTiming::present_interval);
  append_timing("reshade_present", &FrameTiming::reshade_present);
  append_timing("slot wait", &FrameTiming::slot_wait);
  append_timing("copy+signal+flush", &FrameTiming::copy_signal);
  append_timing("back buffer wait", &FrameTiming::back_buffer_wait);
  append_timing("d3d12 present", &FrameTiming::present_call);
  snprintf(line, sizeof(line), "events: last %u\n", g_report.event_filled);
  report += line;
  for (uint32_t i = 0u; i < g_report.event_filled; ++i) {
    const uint32_t index = (g_report.event_filled < REPORT_EVENT_COUNT) ? i : ((g_report.event_next + i) % REPORT_EVENT_COUNT);
    snprintf(line, sizeof(line), "  %9.1f ms  %s\n", TicksToMs(g_report.events[index].elapsed), g_report.events[index].text);
    report += line;
  }
  return report;
}

// Releases the swapchain, child window, device and queue. Called from the detach path only.
inline void Shutdown() {
  const std::unique_lock lock(g_state.mutex);
  TeardownSwapchain(&g_state);
  if (g_state.presenter.frame_fence != nullptr) {
    WaitPresenterIdle(&g_state.presenter);
  }
  g_state.presenter = {};
  g_state.consumed_fence11.Reset();
  g_state.device11.Reset();
  g_state.context11.Reset();
  g_state.factory.Reset();
  g_state.failed = false;
  g_state.reason = Reason::OFF;
}

}  // namespace senkiseki3::fg
