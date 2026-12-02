#pragma once

// Frame generation M2: pass-through presenter (layout A). Presents the game's final frame, after ReShade's effects and
// overlay, through the add-on's own D3D12 flip swapchain on a disabled child window over the game's client area, fed by
// a shared texture and fence. Off by default. Frame generation (M4-M6) builds on this swapchain.

#include <include/reshade.hpp>

#include <Windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <shared_mutex>
#include <string>

#include "../../../utils/directx.hpp"
#include "./framegen_presenter.hpp"

namespace falcom_framegen::passthrough {

inline constexpr wchar_t CHILD_WINDOW_CLASS[] = L"FalcomFramegenPresenter";

inline float g_presenter_enabled = 0.f;
inline float g_presenter_vsync = 1.f;
inline float g_presenter_view = 0.f;
// Set by the tonemap hook, cleared at present: draws before the tonemap skip all frame-generation work.
inline std::atomic<bool> g_after_tonemap{false};

enum class Reason : uint8_t {
  OFF,
  PRESENTING,
  NOT_D3D11,
  SCRGB_UNSUPPORTED,
  UNSUPPORTED_COLOR_SPACE,
  UNSUPPORTED_FORMAT,
  EXCLUSIVE_FULLSCREEN,
  NOT_WINDOW_THREAD,
  DEVICE_FAILED,
  PRESENTER_DEVICE_WRAPPED,
  WINDOW_FAILED,
  SWAPCHAIN_FAILED,
  SHARED_FRAME_FAILED,
  PRESENT_FAILED,
};

inline const char* ReasonName(Reason reason) {
  switch (reason) {
    case Reason::OFF:                      return "off";
    case Reason::PRESENTING:               return "presenting";
    case Reason::NOT_D3D11:                return "not_d3d11";
    case Reason::SCRGB_UNSUPPORTED:        return "scrgb_unsupported";
    case Reason::UNSUPPORTED_COLOR_SPACE:  return "unsupported_color_space";
    case Reason::UNSUPPORTED_FORMAT:       return "unsupported_format";
    case Reason::EXCLUSIVE_FULLSCREEN:     return "exclusive_fullscreen";
    case Reason::NOT_WINDOW_THREAD:        return "not_window_thread";
    case Reason::DEVICE_FAILED:            return "device_failed";
    case Reason::PRESENTER_DEVICE_WRAPPED: return "presenter_device_wrapped";
    case Reason::WINDOW_FAILED:            return "window_failed";
    case Reason::SWAPCHAIN_FAILED:         return "swapchain_failed";
    case Reason::SHARED_FRAME_FAILED:      return "shared_frame_failed";
    case Reason::PRESENT_FAILED:           return "present_failed";
  }
  return "unknown";
}

// What the panel and the log show; width, height, format and color space also identify the swapchain being mirrored.
struct Status {
  Reason reason = Reason::OFF;
  uint32_t width = 0u;
  uint32_t height = 0u;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint32_t last_hr = 0u;
  uint64_t presented_frames = 0u;
  std::string failure;
  uint64_t hudless_replays = 0u;
  uint64_t frames_without_tonemap = 0u;
  uint64_t frames_without_final_draw = 0u;
  uint32_t depth_width = 0u;
  uint32_t depth_height = 0u;
  DXGI_FORMAT depth_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT depth_source_format = DXGI_FORMAT_UNKNOWN;
  uint32_t motion_width = 0u;
  uint32_t motion_height = 0u;
  DXGI_FORMAT motion_format = DXGI_FORMAT_UNKNOWN;
  uint32_t inputs_hr = 0u;
  std::string inputs_failure;
};

// A frame-generation input: a D3D11 texture shared through an NT handle and its counterpart on the presenter device.
struct SharedInput {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  UniqueHandle handle;
  Microsoft::WRL::ComPtr<ID3D12Resource> texture12;
  HRESULT create_hr = S_OK;
  bool open_failed = false;
  uint32_t width = 0u;
  uint32_t height = 0u;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

struct DrawArgs {
  bool indexed = false;
  uint32_t count = 0u;
  uint32_t instance_count = 0u;
  uint32_t first = 0u;
  int32_t vertex_offset = 0;
  uint32_t first_instance = 0u;
};

// M3 inputs (framegen_inputs.hpp). Members under "per frame" are reset at every present.
struct FrameInputs {
  SharedInput hudless;  // final draw replayed on the pre-UI scene; back-buffer size, typeless back-buffer format
  SharedInput depth;    // internal-resolution depth, source size and format
  SharedInput motion;   // internal-resolution motion vectors (GBuffer RTV4/RTV3), source size and format
  Microsoft::WRL::ComPtr<ID3D11Texture2D> scene_copy;  // tonemap output before the UI: the replay's t0
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_copy_srv;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> hudless_rtv;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> depth_uav;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> depth_convert_cs;
  uint64_t replayed_frame = UINT64_MAX;
  bool last_replayed = false;
  // Bumped whenever a shared input is reallocated: frame generation reapplies its options and resets history.
  uint64_t generation = 0u;
  // Per frame.
  Microsoft::WRL::ComPtr<ID3D11Resource> tonemap_target;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pending_depth_srv;
  Microsoft::WRL::ComPtr<ID3D11Resource> pending_motion;
  uint32_t tonemap_hash = 0u;
  bool copy_pending = false;
  bool final_seen = false;
  DrawArgs final_args;
  uint32_t draws_after_final = 0u;
};

struct State {
  std::shared_mutex mutex;
  // Device, queue and fences live for the process once created: M4 binds Streamline to this device once and never shuts
  // Streamline down. Only the swapchain and the shared frame follow the game swapchain.
  Presenter presenter;
  Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
  Microsoft::WRL::ComPtr<ID3D11Device5> device11;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context11;
  SharedFrame11 shared;
  // The presenter's frame fence opened on D3D11 (created with the device, lives with it). The D3D11 queue waits on it
  // before overwriting a shared texture the presenter may still be reading.
  Microsoft::WRL::ComPtr<ID3D11Fence> consumed_fence11;
  // The game's back buffer: under the D3D11 flip model the application always renders to buffer 0. Identity only.
  ID3D11Resource* back_buffer11 = nullptr;
  FrameInputs inputs;
  void* game_swapchain = nullptr;
  HWND game_hwnd = nullptr;
  HWND child_hwnd = nullptr;
  // Set by a failure; cleared when the setting is turned off or the game swapchain is destroyed, so a failing setup is
  // not retried every frame.
  bool failed = false;
  Status status;
  Reason logged_reason = Reason::OFF;
  // The game swapchain's color space, recorded by OnPresent: effect_runtime has no color space getter in ReShade API 18.
  void* color_space_swapchain = nullptr;
  reshade::api::color_space game_color_space = reshade::api::color_space::unknown;
};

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

// Releases everything tied to one game swapchain. The presenter device and queue stay (see State).
inline void TeardownSwapchain(State* state) {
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
  state->inputs = {};
  state->back_buffer11 = nullptr;
  state->game_swapchain = nullptr;
  state->game_hwnd = nullptr;
  state->status.width = 0u;
  state->status.height = 0u;
  state->status.format = DXGI_FORMAT_UNKNOWN;
}

// destroy_swapchain fires before ResizeBuffers and before the final release; the presenter rebuilds on the next present.
inline void OnDestroySwapchain(reshade::api::swapchain* swapchain) {
  void* const game_swapchain = reinterpret_cast<void*>(swapchain->get_native());  // NOLINT(performance-no-int-to-ptr)
  const std::unique_lock lock(g_state.mutex);
  if (g_state.game_swapchain != game_swapchain) return;
  TeardownSwapchain(&g_state);
  g_state.failed = false;
}

// The present event runs on the present thread before ReShade renders its effects, so before reshade_present.
inline void OnPresent(reshade::api::swapchain* swapchain) {
  if (g_presenter_enabled < 0.5f) return;
  const reshade::api::color_space color_space = swapchain->get_color_space();
  void* const game_swapchain = reinterpret_cast<void*>(swapchain->get_native());  // NOLINT(performance-no-int-to-ptr)
  const std::unique_lock lock(g_state.mutex);
  g_state.color_space_swapchain = game_swapchain;
  g_state.game_color_space = color_space;
}

inline void OnReShadePresent(reshade::api::effect_runtime* runtime) {
  if (g_presenter_enabled < 0.5f) {
    const std::unique_lock lock(g_state.mutex);
    if (g_state.child_hwnd != nullptr || g_state.presenter.swapchain != nullptr) {
      TeardownSwapchain(&g_state);
    }
    g_state.failed = false;
    g_state.status.reason = Reason::OFF;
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
  // The child window must be created and destroyed on the game window's thread (Sora 2nd presents on it).
  const bool on_window_thread = GetWindowThreadProcessId(game_hwnd, nullptr) == GetCurrentThreadId();
  const bool minimized = IsIconic(game_hwnd) != FALSE;
  RECT client_rect = {};
  GetClientRect(game_hwnd, &client_rect);
  const uint32_t width = back_buffer_desc.texture.width;
  const uint32_t height = back_buffer_desc.texture.height;

  const std::unique_lock lock(g_state.mutex);
  // No present event seen for this swapchain yet (first frame after creation): wait one frame for its color space.
  if (g_state.color_space_swapchain != game_swapchain) return;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  Reason unsupported_color_space = Reason::PRESENTING;
  switch (g_state.game_color_space) {
    case reshade::api::color_space::hdr10_st2084:
      color_space = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
      break;
    case reshade::api::color_space::extended_srgb_linear:
      unsupported_color_space = Reason::SCRGB_UNSUPPORTED;
      break;
    case reshade::api::color_space::hdr10_hlg:
      unsupported_color_space = Reason::UNSUPPORTED_COLOR_SPACE;
      break;
    default:
      // sRGB and unknown present as SDR.
      break;
  }
  const auto set_reason = [](Reason reason, HRESULT hr) {
    g_state.status.reason = reason;
    g_state.status.last_hr = static_cast<uint32_t>(hr);
    g_state.status.failure = g_state.presenter.failure;
    if (reason == g_state.logged_reason) return;
    g_state.logged_reason = reason;
    reshade::log::message(
        reshade::log::level::info,
        std::format("[Falcom Engine+] [framegen] presenter {} hr=0x{:08x} {}x{} format={} color_space={} failure={}",
                    ReasonName(reason), static_cast<uint32_t>(hr), g_state.status.width, g_state.status.height,
                    static_cast<uint32_t>(g_state.status.format), static_cast<uint32_t>(g_state.status.color_space),
                    g_state.presenter.failure)
            .c_str());
  };
  const auto fail = [&](Reason reason, HRESULT hr) {
    TeardownSwapchain(&g_state);
    g_state.failed = true;
    set_reason(reason, hr);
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
  } else if (!on_window_thread) {
    blocked = Reason::NOT_WINDOW_THREAD;
  }
  if (blocked != Reason::PRESENTING) {
    TeardownSwapchain(&g_state);
    set_reason(blocked, S_OK);
    return;
  }
  if (minimized) return;

  const bool mirrors_swapchain = g_state.presenter.swapchain != nullptr && g_state.game_swapchain == game_swapchain
                                 && g_state.game_hwnd == game_hwnd && g_state.status.width == width
                                 && g_state.status.height == height && g_state.status.format == format
                                 && g_state.status.color_space == color_space;
  if (!mirrors_swapchain) {
    TeardownSwapchain(&g_state);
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
    g_state.child_hwnd = CreateWindowExW(WS_EX_NOPARENTNOTIFY, CHILD_WINDOW_CLASS, L"",
                                         WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPSIBLINGS, 0, 0, client_rect.right,
                                         client_rect.bottom, game_hwnd, nullptr, window_module, nullptr);
    if (g_state.child_hwnd == nullptr) {
      fail(Reason::WINDOW_FAILED, HRESULT_FROM_WIN32(GetLastError()));
      return;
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
    if (FAILED(hr)) {
      fail(Reason::SHARED_FRAME_FAILED, hr);
      return;
    }
    g_state.game_swapchain = game_swapchain;
    g_state.game_hwnd = game_hwnd;
    g_state.status.width = width;
    g_state.status.height = height;
    g_state.status.format = format;
    g_state.status.color_space = color_space;
  }
  // The child follows the game's client area; DXGI stretches the presenter swapchain to it as it does the game's own.
  RECT child_rect = {};
  GetClientRect(g_state.child_hwnd, &child_rect);
  if (child_rect.right != client_rect.right || child_rect.bottom != client_rect.bottom) {
    SetWindowPos(g_state.child_hwnd, nullptr, 0, 0, client_rect.right, client_rect.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
  }
  g_state.back_buffer11 = back_buffer11;
  // The presenter may still be copying last frame's shared textures: the D3D11 queue waits for its last present first.
  g_state.context11->Wait(g_state.consumed_fence11.Get(), g_state.presenter.frame_fence_value);
  g_state.context11->CopyResource(g_state.shared.texture.Get(), back_buffer11);
  g_state.shared.fence_value += 1u;
  HRESULT present_hr = g_state.context11->Signal(g_state.shared.fence.Get(), g_state.shared.fence_value);
  g_state.context11->Flush();
  for (SharedInput* input : {&g_state.inputs.hudless, &g_state.inputs.depth, &g_state.inputs.motion}) {
    if (input->texture == nullptr || input->texture12 != nullptr || input->open_failed) continue;
    const HRESULT open_hr = g_state.presenter.device->OpenSharedHandle(input->handle.get(), IID_PPV_ARGS(input->texture12.GetAddressOf()));
    if (FAILED(open_hr)) {
      input->open_failed = true;
      g_state.status.inputs_hr = static_cast<uint32_t>(open_hr);
      g_state.status.inputs_failure = "open shared input on the presenter device";
    }
  }
  // Presenter view "HUD-less" (debug) shows this frame's replayed HUD-less image instead of the frame.
  const bool present_hudless = g_presenter_view >= 0.5f && g_state.inputs.replayed_frame == g_state.status.presented_frames
                               && g_state.inputs.hudless.texture12 != nullptr;
  ID3D12Resource* const present_source =
      (present_hudless ? g_state.inputs.hudless.texture12.Get() : g_state.presenter.shared_texture.Get());
  if (SUCCEEDED(present_hr)) {
    present_hr = PresentSharedFrame(present_source, g_state.shared.fence_value, (g_presenter_vsync >= 0.5f ? 1u : 0u),
                                    &g_state.presenter);
  }
  if (FAILED(present_hr)) {
    fail(Reason::PRESENT_FAILED, present_hr);
    return;
  }
  g_state.status.presented_frames += 1u;
  set_reason(Reason::PRESENTING, S_OK);
}

}  // namespace falcom_framegen::passthrough
