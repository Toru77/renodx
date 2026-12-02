// Frame generation M1 probe. Measures, with no ReShade and no game: one flip swapchain per window, presentation
// layouts A (D3D12 swapchain on a child window) and B (D3D11 swapchain on a hidden window), device isolation through
// ID3D12DeviceFactory, and Streamline and FidelityFX loading from a runtime directory with their swapchain proxies.
// Every case prints one result line with its codes.

#include <Windows.h>
#include <Psapi.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../framegen_presenter.hpp"
#include "../framegen_runtime.hpp"
#include "../amd/ffx/api/include/dx12/ffx_api_dx12.h"
#include "../amd/ffx/framegeneration/include/ffx_framegeneration.h"
#include "../amd/ffx/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h"
#include "../nvidia/streamline/include/sl_dlss_g.h"

namespace {

constexpr uint32_t PROBE_WIDTH = 1280u;
constexpr uint32_t PROBE_HEIGHT = 720u;
constexpr wchar_t WINDOW_CLASS_NAME[] = L"FalcomFgPresentProbe";
constexpr const char* USAGE =
    "usage: falcom-fg-present-probe [--case all|isolation|second-swapchain|layout-a|layout-b|streamline|ffx] "
    "[--layout a|b] [--hdr10] [--dll-dir <path>] [--ffx-preload] [--seconds <n>]\n";
constexpr std::array<std::pair<const char*, wchar_t>, 2> LAYOUT_CASES = {{{"layout-a", L'a'}, {"layout-b", L'b'}}};

std::atomic<uint32_t> g_top_mouse_messages{0u};
std::atomic<uint32_t> g_top_key_messages{0u};

struct LayoutWindows {
  HWND top = nullptr;     // stands in for the game window: owns focus and input
  HWND child = nullptr;   // layout a: borderless child covering top's client area
  HWND hidden = nullptr;  // layout b: never shown; holds the D3D11 swapchain
  HWND presenter_hwnd = nullptr;
  HWND game_hwnd = nullptr;
};

// The D3D11 side stands in for the game: its own device and swapchain, plus the shared texture and fence it hands to
// the presenter.
struct GameFrame {
  Microsoft::WRL::ComPtr<ID3D11Device5> device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context;
  Microsoft::WRL::ComPtr<IDXGISwapChain1> swapchain;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> shared_texture;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> shared_render_target;
  Microsoft::WRL::ComPtr<ID3D11Fence> shared_fence;
  falcom_framegen::UniqueHandle shared_texture_handle;
  falcom_framegen::UniqueHandle shared_fence_handle;
  uint64_t fence_value = 0u;
};

LRESULT CALLBACK ProbeWindowProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param) {
  const bool is_child = (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) != 0;
  switch (message) {
    case WM_NCHITTEST:
      // Layout a: the presenter's child window passes mouse input to the top-level window, as the game's must.
      if (is_child) return HTTRANSPARENT;
      break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
      if (!is_child) {
        g_top_mouse_messages.fetch_add(1u, std::memory_order_relaxed);
      }
      break;
    case WM_KEYDOWN:
      if (!is_child) {
        g_top_key_messages.fetch_add(1u, std::memory_order_relaxed);
      }
      break;
    case WM_CLOSE:
      // The probe destroys its windows itself after each case.
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, message, w_param, l_param);
}

// Warnings and errors always; info lines only when they name a DLL or an NGX snippet (where plugins loaded from).
void OnStreamlineLog(sl::LogType type, const char* message) {
  const std::string_view text = (message != nullptr ? message : "");
  const bool names_module = text.find("nvngx") != std::string_view::npos || text.find(".dll") != std::string_view::npos;
  if (type == sl::LogType::eInfo && !names_module) return;
  std::printf("[streamline-log] %.*s\n", static_cast<int>(text.size()), text.data());
}

// Prints the full path of every loaded module whose file name starts with prefix (case-insensitive): the evidence for
// where Streamline and the FFX loader actually loaded their plugins and providers from.
void PrintLoadedModules(const char* case_name, std::wstring_view prefix) {
  std::array<HMODULE, 1024> modules = {};
  DWORD modules_bytes = 0u;
  if (EnumProcessModules(GetCurrentProcess(), modules.data(), static_cast<DWORD>(sizeof(modules)), &modules_bytes) == FALSE) {
    std::printf("[%s] INFO modules unavailable error=%lu\n", case_name, GetLastError());
    return;
  }
  const size_t module_count = std::min<size_t>(modules_bytes / sizeof(HMODULE), modules.size());
  for (size_t index = 0u; index < module_count; ++index) {
    std::array<wchar_t, 4096> module_path = {};
    const DWORD length = GetModuleFileNameW(modules[index], module_path.data(), static_cast<DWORD>(module_path.size()));
    if (length == 0u || length >= module_path.size()) continue;
    const std::filesystem::path path(std::wstring_view(module_path.data(), length));
    const std::wstring file_name = path.filename().wstring();
    if (file_name.size() < prefix.size() || _wcsnicmp(file_name.c_str(), prefix.data(), prefix.size()) != 0) continue;
    std::printf("[%s] INFO module %s\n", case_name, falcom_framegen::ToUtf8(path.wstring()).c_str());
  }
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  std::string case_filter = "all";
  std::filesystem::path dll_directory;
  wchar_t layout = L'a';
  bool hdr10 = false;
  bool ffx_preload = false;
  uint32_t seconds = 10u;
  for (int index = 1; index < argc; ++index) {
    const std::wstring_view argument = argv[index];
    const bool has_value = index + 1 < argc;
    if (argument == L"--case" && has_value) {
      index += 1;
      case_filter = falcom_framegen::ToUtf8(argv[index]);
    } else if (argument == L"--dll-dir" && has_value) {
      index += 1;
      dll_directory = argv[index];
    } else if (argument == L"--layout" && has_value) {
      index += 1;
      layout = argv[index][0];
    } else if (argument == L"--seconds" && has_value) {
      index += 1;
      seconds = static_cast<uint32_t>(std::wcstoul(argv[index], nullptr, 10));
    } else if (argument == L"--hdr10") {
      hdr10 = true;
    } else if (argument == L"--ffx-preload") {
      ffx_preload = true;
    } else {
      std::printf("%s", USAGE);
      return 2;
    }
  }
  if (layout != L'a' && layout != L'b') {
    std::printf("%s", USAGE);
    return 2;
  }
  const auto run_case = [&](std::string_view name) { return case_filter == "all" || case_filter == name; };
  const DXGI_FORMAT format = (hdr10 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM);
  const DXGI_COLOR_SPACE_TYPE color_space =
      (hdr10 ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  std::printf("[probe] format=%u color_space=%u layout=%lc seconds=%u\n", static_cast<uint32_t>(format),
              static_cast<uint32_t>(color_space), static_cast<wint_t>(layout), seconds);

  Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
  HRESULT hr = CreateDXGIFactory2(0u, IID_PPV_ARGS(factory.GetAddressOf()));
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  if (SUCCEEDED(hr)) {
    hr = factory->EnumAdapterByGpuPreference(0u, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(adapter.GetAddressOf()));
  }
  if (FAILED(hr)) {
    std::printf("[probe] FAIL adapter hr=0x%08lx\n", static_cast<unsigned long>(hr));
    return 1;
  }
  DXGI_ADAPTER_DESC1 adapter_desc = {};
  adapter->GetDesc1(&adapter_desc);
  std::printf("[probe] adapter=%s vendor=0x%04x\n", falcom_framegen::ToUtf8(adapter_desc.Description).c_str(), adapter_desc.VendorId);

  const HINSTANCE instance = GetModuleHandleW(nullptr);
  const WNDCLASSEXW window_class = {
      .cbSize = sizeof(WNDCLASSEXW),
      .style = 0u,
      .lpfnWndProc = ProbeWindowProc,
      .cbClsExtra = 0,
      .cbWndExtra = 0,
      .hInstance = instance,
      .hIcon = nullptr,
      .hCursor = nullptr,
      .hbrBackground = nullptr,
      .lpszMenuName = nullptr,
      .lpszClassName = WINDOW_CLASS_NAME,
      .hIconSm = nullptr,
  };
  if (RegisterClassExW(&window_class) == 0u) {
    std::printf("[probe] FAIL RegisterClassExW error=%lu\n", GetLastError());
    return 1;
  }

  const auto create_layout_windows = [&](wchar_t window_layout) {
    RECT window_rect = {0, 0, static_cast<LONG>(PROBE_WIDTH), static_cast<LONG>(PROBE_HEIGHT)};
    AdjustWindowRect(&window_rect, WS_OVERLAPPEDWINDOW, FALSE);
    LayoutWindows windows = {};
    windows.top = CreateWindowExW(0u, WINDOW_CLASS_NAME, L"falcom-fg-present-probe", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                  CW_USEDEFAULT, CW_USEDEFAULT, window_rect.right - window_rect.left,
                                  window_rect.bottom - window_rect.top, nullptr, nullptr, instance, nullptr);
    if (window_layout == L'a') {
      windows.child = CreateWindowExW(0u, WINDOW_CLASS_NAME, L"", WS_CHILD | WS_VISIBLE, 0, 0, static_cast<int>(PROBE_WIDTH),
                                      static_cast<int>(PROBE_HEIGHT), windows.top, nullptr, instance, nullptr);
      windows.presenter_hwnd = windows.child;
      windows.game_hwnd = windows.top;
    } else {
      windows.hidden = CreateWindowExW(0u, WINDOW_CLASS_NAME, L"", WS_OVERLAPPEDWINDOW, 0, 0, static_cast<int>(PROBE_WIDTH),
                                       static_cast<int>(PROBE_HEIGHT), nullptr, nullptr, instance, nullptr);
      windows.presenter_hwnd = windows.top;
      windows.game_hwnd = windows.hidden;
    }
    SetForegroundWindow(windows.top);
    return windows;
  };
  const auto destroy_layout_windows = [](const LayoutWindows& windows) {
    if (windows.hidden != nullptr) {
      DestroyWindow(windows.hidden);
    }
    if (windows.top != nullptr) {
      DestroyWindow(windows.top);  // destroys the child with it
    }
  };

  const auto create_game_frame = [&](HWND game_hwnd, GameFrame* game) -> HRESULT {
    const D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_1;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    HRESULT game_hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0u, &feature_level, 1u,
                                        D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, context.GetAddressOf());
    if (SUCCEEDED(game_hr)) {
      game_hr = device.As(&game->device);
    }
    if (SUCCEEDED(game_hr)) {
      game_hr = context.As(&game->context);
    }
    const DXGI_SWAP_CHAIN_DESC1 swapchain_desc = {
        .Width = PROBE_WIDTH,
        .Height = PROBE_HEIGHT,
        .Format = format,
        .Stereo = FALSE,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 2u,
        .Scaling = DXGI_SCALING_STRETCH,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
        .AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED,
        .Flags = 0u,
    };
    if (SUCCEEDED(game_hr)) {
      game_hr = factory->CreateSwapChainForHwnd(game->device.Get(), game_hwnd, &swapchain_desc, nullptr, nullptr,
                                                game->swapchain.GetAddressOf());
    }
    Microsoft::WRL::ComPtr<IDXGISwapChain3> swapchain3;
    if (SUCCEEDED(game_hr)) {
      game_hr = game->swapchain.As(&swapchain3);
    }
    if (SUCCEEDED(game_hr)) {
      game_hr = swapchain3->SetColorSpace1(color_space);
    }
    const D3D11_TEXTURE2D_DESC texture_desc = {
        .Width = PROBE_WIDTH,
        .Height = PROBE_HEIGHT,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = format,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = static_cast<UINT>(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE),
        .CPUAccessFlags = 0u,
        .MiscFlags = static_cast<UINT>(D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE),
    };
    if (SUCCEEDED(game_hr)) {
      game_hr = game->device->CreateTexture2D(&texture_desc, nullptr, game->shared_texture.GetAddressOf());
    }
    if (SUCCEEDED(game_hr)) {
      game_hr = game->device->CreateRenderTargetView(game->shared_texture.Get(), nullptr, game->shared_render_target.GetAddressOf());
    }
    Microsoft::WRL::ComPtr<IDXGIResource1> shared_resource;
    if (SUCCEEDED(game_hr)) {
      game_hr = game->shared_texture.As(&shared_resource);
    }
    HANDLE texture_handle = nullptr;
    if (SUCCEEDED(game_hr)) {
      game_hr = shared_resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr,
                                                    &texture_handle);
    }
    game->shared_texture_handle.reset(texture_handle);
    if (SUCCEEDED(game_hr)) {
      game_hr = game->device->CreateFence(0u, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(game->shared_fence.GetAddressOf()));
    }
    HANDLE fence_handle = nullptr;
    if (SUCCEEDED(game_hr)) {
      game_hr = game->shared_fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fence_handle);
    }
    game->shared_fence_handle.reset(fence_handle);
    return game_hr;
  };

  // Presents for `seconds`: the D3D11 "game" clears the shared texture to a cycling color, signals the shared fence and
  // presents its own swapchain on game_hwnd, as the game would; the presenter copies that frame into its swapchain on
  // presenter_hwnd. Reports the first failing HRESULTs and how much input reached the top-level window.
  const auto run_layout = [&](const char* case_name, const LayoutWindows& windows, falcom_framegen::Presenter* presenter) {
    GameFrame game;
    HRESULT layout_hr = create_game_frame(windows.game_hwnd, &game);
    if (SUCCEEDED(layout_hr)) {
      layout_hr = falcom_framegen::OpenSharedFrame(game.shared_texture_handle.get(), game.shared_fence_handle.get(), presenter);
    }
    if (FAILED(layout_hr)) {
      std::printf("[%s] FAIL setup hr=0x%08lx failure=%s\n", case_name, static_cast<unsigned long>(layout_hr), presenter->failure.c_str());
      return;
    }
    std::printf("[%s] INFO presenter_swapchain=%p game_swapchain=%p (PresentMon SwapChainAddress)\n", case_name,
                static_cast<void*>(presenter->swapchain.Get()), static_cast<void*>(game.swapchain.Get()));
    g_top_mouse_messages.store(0u, std::memory_order_relaxed);
    g_top_key_messages.store(0u, std::memory_order_relaxed);
    const auto start = std::chrono::steady_clock::now();
    uint32_t frames = 0u;
    HRESULT first_game_present_hr = S_OK;
    HRESULT presenter_hr = S_OK;
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(seconds)) {
      MSG message = {};
      while (PeekMessageW(&message, nullptr, 0u, 0u, PM_REMOVE) != FALSE) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      const float level = static_cast<float>(frames % 120u) / 119.f;
      const std::array<float, 4> clear_color = {level, 0.25f, 1.f - level, 1.f};
      game.context->ClearRenderTargetView(game.shared_render_target.Get(), clear_color.data());
      game.fence_value += 1u;
      game.context->Signal(game.shared_fence.Get(), game.fence_value);
      game.context->Flush();
      const HRESULT game_present_hr = game.swapchain->Present(0u, 0u);
      if (FAILED(game_present_hr) && SUCCEEDED(first_game_present_hr)) {
        first_game_present_hr = game_present_hr;
      }
      presenter_hr = falcom_framegen::PresentSharedFrame(game.fence_value, 0u, presenter);
      if (FAILED(presenter_hr)) break;
      frames += 1u;
    }
    falcom_framegen::WaitPresenterIdle(presenter);
    presenter->shared_texture.Reset();
    presenter->shared_fence.Reset();
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("[%s] %s frames=%u fps=%.1f presenter_hr=0x%08lx game_present_hr=0x%08lx tearing=%d top_mouse=%u top_keys=%u\n",
                case_name, (SUCCEEDED(presenter_hr) ? "PASS" : "FAIL"), frames, (elapsed > 0.0 ? frames / elapsed : 0.0),
                static_cast<unsigned long>(presenter_hr), static_cast<unsigned long>(first_game_present_hr),
                static_cast<int>(presenter->allow_tearing), g_top_mouse_messages.load(), g_top_key_messages.load());
  };

  if (run_case("isolation")) {
    Microsoft::WRL::ComPtr<ID3D12Device> shared_first;
    Microsoft::WRL::ComPtr<ID3D12Device> shared_second;
    HRESULT shared_hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(shared_first.GetAddressOf()));
    if (SUCCEEDED(shared_hr)) {
      shared_hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(shared_second.GetAddressOf()));
    }
    falcom_framegen::Presenter presenter;
    const HRESULT isolated_hr = falcom_framegen::CreatePresenterDevice(adapter.Get(), &presenter);
    const bool isolated = SUCCEEDED(isolated_hr) && presenter.device.Get() != shared_first.Get();
    std::printf("[isolation] %s shared_hr=0x%08lx shared_same_pointer=%d isolated_hr=0x%08lx isolated_distinct=%d failure=%s\n",
                (isolated ? "PASS" : "FAIL"), static_cast<unsigned long>(shared_hr),
                static_cast<int>(shared_first.Get() == shared_second.Get()), static_cast<unsigned long>(isolated_hr),
                static_cast<int>(isolated), presenter.failure.c_str());
  }

  if (run_case("second-swapchain")) {
    const LayoutWindows windows = create_layout_windows(L'b');
    {
      GameFrame game;
      const HRESULT game_hr = create_game_frame(windows.top, &game);
      falcom_framegen::Presenter presenter;
      HRESULT presenter_hr = falcom_framegen::CreatePresenterDevice(adapter.Get(), &presenter);
      if (SUCCEEDED(game_hr) && SUCCEEDED(presenter_hr)) {
        presenter_hr = falcom_framegen::CreatePresenterSwapchain(factory.Get(), windows.top, PROBE_WIDTH, PROBE_HEIGHT, format,
                                                                 color_space, &presenter);
      }
      // DXGI allows one flip-model swapchain per window; a failure (E_ACCESSDENIED) is the expected result.
      std::printf("[second-swapchain] %s game_hr=0x%08lx d3d12_on_game_window_hr=0x%08lx failure=%s\n",
                  ((SUCCEEDED(game_hr) && FAILED(presenter_hr)) ? "EXPECTED" : "UNEXPECTED"),
                  static_cast<unsigned long>(game_hr), static_cast<unsigned long>(presenter_hr), presenter.failure.c_str());
      presenter.swapchain.Reset();
    }
    destroy_layout_windows(windows);
  }

  for (const auto& [case_name, case_layout] : LAYOUT_CASES) {
    if (!run_case(case_name)) continue;
    const LayoutWindows windows = create_layout_windows(case_layout);
    {
      falcom_framegen::Presenter presenter;
      HRESULT layout_hr = falcom_framegen::CreatePresenterDevice(adapter.Get(), &presenter);
      if (SUCCEEDED(layout_hr)) {
        layout_hr = falcom_framegen::CreatePresenterSwapchain(factory.Get(), windows.presenter_hwnd, PROBE_WIDTH, PROBE_HEIGHT,
                                                              format, color_space, &presenter);
      }
      if (SUCCEEDED(layout_hr)) {
        run_layout(case_name, windows, &presenter);
      } else {
        std::printf("[%s] FAIL presenter hr=0x%08lx failure=%s\n", case_name, static_cast<unsigned long>(layout_hr),
                    presenter.failure.c_str());
      }
      presenter.swapchain.Reset();
    }
    destroy_layout_windows(windows);
  }

  if (run_case("streamline")) {
    const falcom_framegen::StreamlineRuntime streamline =
        falcom_framegen::LoadStreamline(dll_directory, &OnStreamlineLog, sl::LogLevel::eVerbose);
    std::printf("[streamline] INFO directory=%s\n", falcom_framegen::ToUtf8(streamline.directory.wstring()).c_str());
    if (!streamline.failure.empty()) {
      std::printf("[streamline] FAIL %s\n", streamline.failure.c_str());
    } else {
      const LayoutWindows windows = create_layout_windows(layout);
      {
        falcom_framegen::Presenter presenter;
        HRESULT streamline_hr = falcom_framegen::CreatePresenterDevice(adapter.Get(), &presenter);
        if (FAILED(streamline_hr)) {
          std::printf("[streamline] FAIL presenter device %s\n", presenter.failure.c_str());
        } else {
          const sl::Result device_result = streamline.set_d3d_device(presenter.device.Get());
          LUID luid = presenter.device->GetAdapterLuid();
          sl::AdapterInfo adapter_info = {};
          adapter_info.deviceLUID = reinterpret_cast<uint8_t*>(&luid);
          adapter_info.deviceLUIDSizeInBytes = sizeof(luid);
          const sl::Result dlss_g_supported = streamline.is_feature_supported(sl::kFeatureDLSS_G, adapter_info);
          const sl::Result reflex_supported = streamline.is_feature_supported(sl::kFeatureReflex, adapter_info);
          const sl::Result pcl_supported = streamline.is_feature_supported(sl::kFeaturePCL, adapter_info);
          std::printf("[streamline] INFO slSetD3DDevice=%d dlss_g_supported=%d reflex_supported=%d pcl_supported=%d\n",
                      static_cast<int>(device_result), static_cast<int>(dlss_g_supported), static_cast<int>(reflex_supported),
                      static_cast<int>(pcl_supported));
          void* factory_interface = factory.Get();
          const sl::Result upgrade_result = streamline.upgrade_interface(&factory_interface);
          Microsoft::WRL::ComPtr<IDXGIFactory6> streamline_factory;
          // slUpgradeInterface returns the proxy with its own reference and leaves the native factory's reference alone.
          if (upgrade_result == sl::Result::eOk && factory_interface != factory.Get()) {
            streamline_factory.Attach(static_cast<IDXGIFactory6*>(factory_interface));
          }
          if (streamline_factory == nullptr) {
            std::printf("[streamline] FAIL slUpgradeInterface(factory)=%d\n", static_cast<int>(upgrade_result));
          } else {
            streamline_hr = falcom_framegen::CreatePresenterSwapchain(streamline_factory.Get(), windows.presenter_hwnd,
                                                                      PROBE_WIDTH, PROBE_HEIGHT, format, color_space, &presenter);
            if (FAILED(streamline_hr)) {
              std::printf("[streamline] FAIL proxy swapchain %s\n", presenter.failure.c_str());
            } else {
              run_layout("streamline", windows, &presenter);
              void* get_state_function = nullptr;
              const sl::Result function_result =
                  streamline.get_feature_function(sl::kFeatureDLSS_G, "slDLSSGGetState", get_state_function);
              sl::DLSSGState state = {};
              sl::Result state_result = function_result;
              if (function_result == sl::Result::eOk && get_state_function != nullptr) {
                state_result = reinterpret_cast<PFun_slDLSSGGetState*>(get_state_function)(sl::ViewportHandle(0u), state, nullptr);
              }
              std::printf("[streamline] INFO slDLSSGGetState=%d status=%u frames_to_generate_max=%u dynamic_mfg=%d vsync_support=%d\n",
                          static_cast<int>(state_result), static_cast<uint32_t>(state.status), state.numFramesToGenerateMax,
                          static_cast<int>(state.bIsDynamicMFGSupported), static_cast<int>(state.bIsVsyncSupportAvailable));
            }
            presenter.swapchain.Reset();
            streamline_factory.Reset();
          }
          PrintLoadedModules("streamline", L"sl.");
          PrintLoadedModules("streamline", L"nvngx");
        }
        presenter.swapchain.Reset();
        std::printf("[streamline] INFO slShutdown=%d\n", static_cast<int>(streamline.shutdown()));
      }
      destroy_layout_windows(windows);
    }
  }

  if (run_case("ffx")) {
    const falcom_framegen::FfxRuntime ffx = falcom_framegen::LoadFfx(dll_directory, ffx_preload);
    std::printf("[ffx] INFO directory=%s preload=%d\n", falcom_framegen::ToUtf8(ffx.directory.wstring()).c_str(),
                static_cast<int>(ffx_preload));
    if (!ffx.failure.empty()) {
      std::printf("[ffx] FAIL %s\n", ffx.failure.c_str());
    } else {
      const LayoutWindows windows = create_layout_windows(layout);
      {
        falcom_framegen::Presenter presenter;
        HRESULT ffx_hr = falcom_framegen::CreatePresenterDevice(adapter.Get(), &presenter);
        if (FAILED(ffx_hr)) {
          std::printf("[ffx] FAIL presenter device %s\n", presenter.failure.c_str());
        } else {
          uint64_t version_count = 0u;
          ffxQueryDescGetVersions versions_query = {
              .header = {.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS, .pNext = nullptr},
              .createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION,
              .device = presenter.device.Get(),
              .outputCount = &version_count,
              .versionIds = nullptr,
              .versionNames = nullptr,
          };
          ffxReturnCode_t ffx_result = ffx.query(nullptr, &versions_query.header);
          std::vector<uint64_t> version_ids(version_count);
          std::vector<const char*> version_names(version_count);
          versions_query.versionIds = version_ids.data();
          versions_query.versionNames = version_names.data();
          if (ffx_result == FFX_API_RETURN_OK && version_count > 0u) {
            ffx_result = ffx.query(nullptr, &versions_query.header);
          }
          std::printf("[ffx] INFO versions result=%u count=%llu\n", ffx_result, static_cast<unsigned long long>(version_count));
          for (size_t index = 0u; index < version_names.size(); ++index) {
            std::printf("[ffx] INFO version id=0x%llx name=%s\n", static_cast<unsigned long long>(version_ids[index]),
                        (version_names[index] != nullptr ? version_names[index] : "?"));
          }
          DXGI_SWAP_CHAIN_DESC1 swapchain_desc =
              falcom_framegen::PresenterSwapchainDesc(factory.Get(), PROBE_WIDTH, PROBE_HEIGHT, format, &presenter);
          IDXGISwapChain4* ffx_swapchain = nullptr;
          ffxCreateContextDescFrameGenerationSwapChainVersionDX12 swapchain_version = {
              .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12, .pNext = nullptr},
              .version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION,
          };
          ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 swapchain_create = {
              .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12,
                         .pNext = &swapchain_version.header},
              .swapchain = &ffx_swapchain,
              .hwnd = windows.presenter_hwnd,
              .desc = &swapchain_desc,
              .fullscreenDesc = nullptr,
              .dxgiFactory = factory.Get(),
              .gameQueue = presenter.queue.Get(),
          };
          ffxContext swapchain_context = nullptr;
          ffx_result = ffx.create_context(&swapchain_context, &swapchain_create.header, nullptr);
          std::printf("[ffx] INFO swapchain_context result=%u\n", ffx_result);
          if (ffx_result == FFX_API_RETURN_OK) {
            // The returned swapchain carries a reference the caller owns. Releasing it after the swapchain context is
            // destroyed destroys the proxy (FidelityFX FSR sample, RestoreApplicationSwapChain).
            presenter.swapchain.Attach(ffx_swapchain);
            ffx_hr = falcom_framegen::ApplyPresenterColorSpace(color_space, &presenter);
            ffxCreateContextDescFrameGenerationVersion frame_generation_version = {
                .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION, .pNext = nullptr},
                .version = FFX_FRAMEGENERATION_VERSION,
            };
            ffxCreateBackendDX12Desc backend = {
                .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12, .pNext = &frame_generation_version.header},
                .device = presenter.device.Get(),
            };
            ffxCreateContextDescFrameGeneration frame_generation_create = {
                .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, .pNext = &backend.header},
                .flags = (hdr10 ? static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE) : 0u),
                .displaySize = {.width = PROBE_WIDTH, .height = PROBE_HEIGHT},
                .maxRenderSize = {.width = PROBE_WIDTH, .height = PROBE_HEIGHT},
                .backBufferFormat = ffxApiGetSurfaceFormatDX12(format),
            };
            ffxContext frame_generation_context = nullptr;
            ffx_result = ffx.create_context(&frame_generation_context, &frame_generation_create.header, nullptr);
            ffxQueryGetProviderVersion provider_query = {
                .header = {.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION, .pNext = nullptr},
                .versionId = 0u,
                .versionName = nullptr,
            };
            ffxReturnCode_t provider_result = ffx_result;
            if (ffx_result == FFX_API_RETURN_OK) {
              provider_result = ffx.query(&frame_generation_context, &provider_query.header);
            }
            std::printf("[ffx] INFO frame_generation_context result=%u provider_result=%u provider_id=0x%llx provider=%s\n",
                        ffx_result, provider_result, static_cast<unsigned long long>(provider_query.versionId),
                        (provider_query.versionName != nullptr ? provider_query.versionName : "?"));
            PrintLoadedModules("ffx", L"amd_fidelityfx");
            if (SUCCEEDED(ffx_hr)) {
              run_layout("ffx", windows, &presenter);
            } else {
              std::printf("[ffx] FAIL %s\n", presenter.failure.c_str());
            }
            if (frame_generation_context != nullptr) {
              ffx.destroy_context(&frame_generation_context, nullptr);
            }
          }
          if (swapchain_context != nullptr) {
            ffx.destroy_context(&swapchain_context, nullptr);
          }
          presenter.swapchain.Reset();
        }
      }
      destroy_layout_windows(windows);
    }
  }
  return 0;
}
