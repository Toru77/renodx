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
#include "../nvidia/streamline/include/sl_pcl.h"
#include "../nvidia/streamline/include/sl_reflex.h"

namespace {

constexpr uint32_t PROBE_WIDTH = 1280u;
constexpr uint32_t PROBE_HEIGHT = 720u;
constexpr wchar_t WINDOW_CLASS_NAME[] = L"FalcomFgPresentProbe";
constexpr const char* USAGE =
    "usage: falcom-fg-present-probe [--case all|isolation|second-swapchain|layout-a|layout-b|streamline|ffx|dlssg] "
    "[--layout a|b] [--hdr10] [--borderless] [--dll-dir <path>] [--ffx-preload] [--seconds <n>] [--base-fps <n>]\n"
    "  dlssg runs only when named; it is not part of all. --base-fps caps its real frames (default 60, 0 = uncapped).\n";
constexpr std::array<std::pair<const char*, wchar_t>, 2> LAYOUT_CASES = {{{"layout-a", L'a'}, {"layout-b", L'b'}}};

// DLSS-G is switched on after this many complete tagged frames (Far Cry 6 waits for 8 complete input frames).
constexpr uint32_t DLSSG_WARMUP_FRAMES = 8u;
// With one generated frame per real frame, about two frames reach the display per real frame.
constexpr double DLSSG_MIN_PRESENT_RATIO = 1.8;
// Default real-frame rate for the dlssg case, enforced by Reflex's frame limiter inside slReflexSleep. DLSS-G shows a
// generated frame only when it can be presented before the next real frame; an uncapped base of 1000+ fps leaves no
// room for one (M1b runs: 1:1 presents at ~1240 fps).
constexpr uint32_t DLSSG_DEFAULT_BASE_FPS = 60u;

// Points in a probe frame where a case's per-frame hook runs (see run_layout).
enum class FrameStage : uint8_t { BEFORE_RENDER,
                                  BEFORE_PRESENT,
                                  AFTER_PRESENT };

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

// Set by the dlssg case so DLSS-G's own state lines reach the output.
std::atomic<bool> g_streamline_info_log{false};

// Warnings and errors always. Info lines when they name a DLL or an NGX snippet (where plugins loaded from), and every
// other info line except the NGX loader's while g_streamline_info_log is set.
void OnStreamlineLog(sl::LogType type, const char* message) {
  const std::string_view text = (message != nullptr ? message : "");
  const bool names_module = text.find("nvngx") != std::string_view::npos || text.find(".dll") != std::string_view::npos;
  const bool ngx_line = text.find("ngxLog") != std::string_view::npos;
  if (type == sl::LogType::eInfo && !names_module && (!g_streamline_info_log.load(std::memory_order_relaxed) || ngx_line)) return;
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
  // Window and swapchain sizes are physical pixels; a DPI-virtualized window is stretched by DWM and always composed.
  const BOOL dpi_aware = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  std::string case_filter = "all";
  std::filesystem::path dll_directory;
  wchar_t layout = L'a';
  bool hdr10 = false;
  bool ffx_preload = false;
  bool borderless = false;
  uint32_t base_fps = DLSSG_DEFAULT_BASE_FPS;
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
    } else if (argument == L"--base-fps" && has_value) {
      index += 1;
      base_fps = static_cast<uint32_t>(std::wcstoul(argv[index], nullptr, 10));
    } else if (argument == L"--borderless") {
      borderless = true;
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
  uint32_t width = PROBE_WIDTH;
  uint32_t height = PROBE_HEIGHT;
  RECT monitor_rect = {};
  if (borderless) {
    MONITORINFO monitor_info = {.cbSize = sizeof(MONITORINFO)};
    const HMONITOR primary_monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (GetMonitorInfoW(primary_monitor, &monitor_info) == FALSE) {
      std::printf("[probe] FAIL GetMonitorInfoW error=%lu\n", GetLastError());
      return 1;
    }
    monitor_rect = monitor_info.rcMonitor;
    width = static_cast<uint32_t>(monitor_rect.right - monitor_rect.left);
    height = static_cast<uint32_t>(monitor_rect.bottom - monitor_rect.top);
  }
  const auto run_case = [&](std::string_view name) { return case_filter == "all" || case_filter == name; };
  const DXGI_FORMAT format = (hdr10 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM);
  const DXGI_COLOR_SPACE_TYPE color_space =
      (hdr10 ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  std::printf("[probe] format=%u color_space=%u layout=%lc seconds=%u borderless=%d width=%u height=%u dpi_aware=%d\n",
              static_cast<uint32_t>(format), static_cast<uint32_t>(color_space), static_cast<wint_t>(layout), seconds,
              static_cast<int>(borderless), width, height, static_cast<int>(dpi_aware));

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
    LayoutWindows windows = {};
    if (borderless) {
      // Sora 2nd's window: WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS (0x94000000) covering the whole monitor.
      windows.top = CreateWindowExW(0u, WINDOW_CLASS_NAME, L"falcom-fg-present-probe", WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS,
                                    monitor_rect.left, monitor_rect.top, static_cast<int>(width), static_cast<int>(height),
                                    nullptr, nullptr, instance, nullptr);
    } else {
      RECT window_rect = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
      AdjustWindowRect(&window_rect, WS_OVERLAPPEDWINDOW, FALSE);
      windows.top = CreateWindowExW(0u, WINDOW_CLASS_NAME, L"falcom-fg-present-probe", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                    CW_USEDEFAULT, CW_USEDEFAULT, window_rect.right - window_rect.left,
                                    window_rect.bottom - window_rect.top, nullptr, nullptr, instance, nullptr);
    }
    if (window_layout == L'a') {
      windows.child = CreateWindowExW(0u, WINDOW_CLASS_NAME, L"", WS_CHILD | WS_VISIBLE, 0, 0, static_cast<int>(width),
                                      static_cast<int>(height), windows.top, nullptr, instance, nullptr);
      windows.presenter_hwnd = windows.child;
      windows.game_hwnd = windows.top;
    } else {
      windows.hidden = CreateWindowExW(0u, WINDOW_CLASS_NAME, L"", WS_OVERLAPPEDWINDOW, 0, 0, static_cast<int>(width),
                                       static_cast<int>(height), nullptr, nullptr, instance, nullptr);
      windows.presenter_hwnd = windows.top;
      windows.game_hwnd = windows.hidden;
    }
    // A process started from a background shell may not take the foreground. Attaching to the foreground thread's input
    // lets SetForegroundWindow succeed; Independent Flip and DLSS-G presentation need a focused window.
    const DWORD foreground_thread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const DWORD probe_thread = GetCurrentThreadId();
    const bool input_attached = foreground_thread != 0u && foreground_thread != probe_thread
                                && AttachThreadInput(probe_thread, foreground_thread, TRUE) != FALSE;
    SetForegroundWindow(windows.top);
    BringWindowToTop(windows.top);
    if (input_attached) {
      AttachThreadInput(probe_thread, foreground_thread, FALSE);
    }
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
        .Width = width,
        .Height = height,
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
        .Width = width,
        .Height = height,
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
  // presenter_hwnd. on_frame(frame, stage) runs at each FrameStage of every frame; the DLSS-G case drives Streamline from
  // it. Reports the first failing HRESULTs and how much input reached the top-level window.
  const auto no_frame_hook = [](uint32_t, FrameStage) {};
  const auto run_layout = [&](const char* case_name, const LayoutWindows& windows, falcom_framegen::Presenter* presenter,
                              const auto& on_frame) {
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
    uint32_t foreground_frames = 0u;
    HRESULT first_game_present_hr = S_OK;
    HRESULT presenter_hr = S_OK;
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(seconds)) {
      MSG message = {};
      while (PeekMessageW(&message, nullptr, 0u, 0u, PM_REMOVE) != FALSE) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      if (GetForegroundWindow() == windows.top) {
        foreground_frames += 1u;
      }
      on_frame(frames, FrameStage::BEFORE_RENDER);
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
      on_frame(frames, FrameStage::BEFORE_PRESENT);
      presenter_hr = falcom_framegen::PresentSharedFrame(game.fence_value, 0u, presenter);
      if (FAILED(presenter_hr)) break;
      on_frame(frames, FrameStage::AFTER_PRESENT);
      frames += 1u;
    }
    falcom_framegen::WaitPresenterIdle(presenter);
    presenter->shared_texture.Reset();
    presenter->shared_fence.Reset();
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("[%s] %s frames=%u fps=%.1f presenter_hr=0x%08lx game_present_hr=0x%08lx tearing=%d top_mouse=%u top_keys=%u "
                "foreground=%u/%u\n",
                case_name, (SUCCEEDED(presenter_hr) ? "PASS" : "FAIL"), frames, (elapsed > 0.0 ? frames / elapsed : 0.0),
                static_cast<unsigned long>(presenter_hr), static_cast<unsigned long>(first_game_present_hr),
                static_cast<int>(presenter->allow_tearing), g_top_mouse_messages.load(), g_top_key_messages.load(),
                foreground_frames, frames);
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
        presenter_hr = falcom_framegen::CreatePresenterSwapchain(factory.Get(), windows.top, width, height, format,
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
        layout_hr = falcom_framegen::CreatePresenterSwapchain(factory.Get(), windows.presenter_hwnd, width, height,
                                                              format, color_space, &presenter);
      }
      if (SUCCEEDED(layout_hr)) {
        run_layout(case_name, windows, &presenter, no_frame_hook);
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
            streamline_hr = falcom_framegen::CreatePresenterSwapchain(streamline_factory.Get(), windows.presenter_hwnd, width, height,
                                                                      format, color_space, &presenter);
            if (FAILED(streamline_hr)) {
              std::printf("[streamline] FAIL proxy swapchain %s\n", presenter.failure.c_str());
            } else {
              run_layout("streamline", windows, &presenter, no_frame_hook);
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
              falcom_framegen::PresenterSwapchainDesc(factory.Get(), width, height, format, &presenter);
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
                .displaySize = {.width = width, .height = height},
                .maxRenderSize = {.width = width, .height = height},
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
              run_layout("ffx", windows, &presenter, no_frame_hook);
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

  if (case_filter == "dlssg") {
    g_streamline_info_log.store(true, std::memory_order_relaxed);
    const falcom_framegen::StreamlineRuntime streamline =
        falcom_framegen::LoadStreamline(dll_directory, &OnStreamlineLog, sl::LogLevel::eVerbose);
    std::printf("[dlssg] INFO directory=%s\n", falcom_framegen::ToUtf8(streamline.directory.wstring()).c_str());
    if (!streamline.failure.empty()) {
      std::printf("[dlssg] FAIL %s\n", streamline.failure.c_str());
    } else {
      const LayoutWindows windows = create_layout_windows(layout);
      {
        falcom_framegen::Presenter presenter;
        const HRESULT device_hr = falcom_framegen::CreatePresenterDevice(adapter.Get(), &presenter);
        if (FAILED(device_hr)) {
          std::printf("[dlssg] FAIL presenter device %s\n", presenter.failure.c_str());
        } else {
          const sl::Result device_result = streamline.set_d3d_device(presenter.device.Get());
          // Manual hooking: DLSS-G only tracks a queue created through Streamline's device proxy (Far Cry 6 routes queue
          // creation the same way, farcry6/dlss/fg_factory.hpp HookCreateCommandQueue). The swapchain and every
          // submission then use the native queue that slGetNativeInterface returns.
          void* device_interface = presenter.device.Get();
          const sl::Result device_upgrade_result = streamline.upgrade_interface(&device_interface);
          Microsoft::WRL::ComPtr<ID3D12Device> streamline_device;
          if (device_upgrade_result == sl::Result::eOk && device_interface != presenter.device.Get()) {
            streamline_device.Attach(static_cast<ID3D12Device*>(device_interface));
          }
          HRESULT proxy_queue_hr = E_NOINTERFACE;
          sl::Result native_queue_result = sl::Result::eErrorInvalidParameter;
          if (streamline_device != nullptr) {
            const D3D12_COMMAND_QUEUE_DESC queue_desc = {
                .Type = D3D12_COMMAND_LIST_TYPE_DIRECT,
                .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
                .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
                .NodeMask = 0u,
            };
            Microsoft::WRL::ComPtr<ID3D12CommandQueue> proxy_queue;
            proxy_queue_hr = streamline_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(proxy_queue.GetAddressOf()));
            void* native_queue = nullptr;
            if (SUCCEEDED(proxy_queue_hr)) {
              native_queue_result = streamline.get_native_interface(proxy_queue.Get(), &native_queue);
            }
            // The native queue comes back with a reference the caller owns. Attach replaces the unused queue that
            // CreatePresenterDevice made.
            if (native_queue_result == sl::Result::eOk && native_queue != nullptr) {
              presenter.queue.Attach(static_cast<ID3D12CommandQueue*>(native_queue));
            }
          }
          const auto resolve = [&streamline](sl::Feature feature, const char* function_name) {
            void* function = nullptr;
            const sl::Result function_result = streamline.get_feature_function(feature, function_name, function);
            return (function_result == sl::Result::eOk ? function : nullptr);
          };
          auto* const dlssg_set_options =
              reinterpret_cast<PFun_slDLSSGSetOptions*>(resolve(sl::kFeatureDLSS_G, "slDLSSGSetOptions"));
          auto* const dlssg_get_state = reinterpret_cast<PFun_slDLSSGGetState*>(resolve(sl::kFeatureDLSS_G, "slDLSSGGetState"));
          auto* const reflex_set_options =
              reinterpret_cast<PFun_slReflexSetOptions*>(resolve(sl::kFeatureReflex, "slReflexSetOptions"));
          auto* const reflex_sleep = reinterpret_cast<PFun_slReflexSleep*>(resolve(sl::kFeatureReflex, "slReflexSleep"));
          auto* const pcl_set_marker = reinterpret_cast<PFun_slPCLSetMarker*>(resolve(sl::kFeaturePCL, "slPCLSetMarker"));
          const bool functions_ready = dlssg_set_options != nullptr && dlssg_get_state != nullptr && reflex_set_options != nullptr
                                       && reflex_sleep != nullptr && pcl_set_marker != nullptr;
          std::printf("[dlssg] INFO slSetD3DDevice=%d device_proxy=%d proxy_queue_hr=0x%08lx slGetNativeInterface=%d functions=%d\n",
                      static_cast<int>(device_result), static_cast<int>(streamline_device != nullptr),
                      static_cast<unsigned long>(proxy_queue_hr), static_cast<int>(native_queue_result),
                      static_cast<int>(functions_ready));
          if (native_queue_result != sl::Result::eOk || !functions_ready) {
            std::printf("[dlssg] FAIL setup\n");
          } else {
            void* factory_interface = factory.Get();
            const sl::Result factory_upgrade_result = streamline.upgrade_interface(&factory_interface);
            Microsoft::WRL::ComPtr<IDXGIFactory6> streamline_factory;
            if (factory_upgrade_result == sl::Result::eOk && factory_interface != factory.Get()) {
              streamline_factory.Attach(static_cast<IDXGIFactory6*>(factory_interface));
            }
            HRESULT input_hr = E_NOINTERFACE;
            if (streamline_factory != nullptr) {
              input_hr = falcom_framegen::CreatePresenterSwapchain(streamline_factory.Get(), windows.presenter_hwnd, width, height,
                                                                   format, color_space, &presenter);
            }
            // Depth and motion at half the display size, as in Sora 2nd (1280x720 depth and RTV4 motion for 2560x1440).
            const uint32_t render_width = width / 2u;
            const uint32_t render_height = height / 2u;
            const D3D12_RESOURCE_STATES input_state =
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            const D3D12_HEAP_PROPERTIES heap_properties = {
                .Type = D3D12_HEAP_TYPE_DEFAULT,
                .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
                .CreationNodeMask = 1u,
                .VisibleNodeMask = 1u,
            };
            // Committed default-heap resources start zeroed: depth 0 (the far plane with inverted depth) and zero motion,
            // a static scene whose only change is the game frame's color.
            const auto create_input = [&](DXGI_FORMAT input_format, Microsoft::WRL::ComPtr<ID3D12Resource>* input) {
              const D3D12_RESOURCE_DESC input_desc = {
                  .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                  .Alignment = 0u,
                  .Width = render_width,
                  .Height = render_height,
                  .DepthOrArraySize = 1u,
                  .MipLevels = 1u,
                  .Format = input_format,
                  .SampleDesc = {.Count = 1u, .Quality = 0u},
                  .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                  .Flags = D3D12_RESOURCE_FLAG_NONE,
              };
              return presenter.device->CreateCommittedResource(&heap_properties, D3D12_HEAP_FLAG_NONE, &input_desc, input_state,
                                                               nullptr, IID_PPV_ARGS(input->GetAddressOf()));
            };
            Microsoft::WRL::ComPtr<ID3D12Resource> depth;
            Microsoft::WRL::ComPtr<ID3D12Resource> motion;
            if (SUCCEEDED(input_hr)) {
              input_hr = create_input(DXGI_FORMAT_R32_FLOAT, &depth);
            }
            if (SUCCEEDED(input_hr)) {
              input_hr = create_input(DXGI_FORMAT_R16G16_FLOAT, &motion);
            }
            if (FAILED(input_hr)) {
              std::printf("[dlssg] FAIL inputs hr=0x%08lx slUpgradeInterface(factory)=%d failure=%s\n",
                          static_cast<unsigned long>(input_hr), static_cast<int>(factory_upgrade_result), presenter.failure.c_str());
            } else {
              const auto set_identity = [](sl::float4x4* matrix) {
                for (uint32_t row = 0u; row < 4u; ++row) {
                  matrix->setRow(row, sl::float4((row == 0u ? 1.f : 0.f), (row == 1u ? 1.f : 0.f), (row == 2u ? 1.f : 0.f),
                                                 (row == 3u ? 1.f : 0.f)));
                }
              };
              sl::Constants constants = {};
              set_identity(&constants.cameraViewToClip);
              set_identity(&constants.clipToCameraView);
              set_identity(&constants.clipToLensClip);
              set_identity(&constants.clipToPrevClip);
              set_identity(&constants.prevClipToClip);
              constants.jitterOffset = sl::float2(0.f, 0.f);
              constants.mvecScale = sl::float2(1.f / static_cast<float>(render_width), 1.f / static_cast<float>(render_height));
              constants.cameraPinholeOffset = sl::float2(0.f, 0.f);
              constants.cameraPos = sl::float3(0.f, 0.f, 0.f);
              constants.cameraUp = sl::float3(0.f, 1.f, 0.f);
              constants.cameraRight = sl::float3(1.f, 0.f, 0.f);
              constants.cameraFwd = sl::float3(0.f, 0.f, 1.f);
              constants.cameraNear = 0.1f;
              constants.cameraFar = 1000.f;
              constants.cameraFOV = 1.0471976f;
              constants.cameraAspectRatio = static_cast<float>(width) / static_cast<float>(height);
              constants.depthInverted = sl::Boolean::eTrue;
              constants.cameraMotionIncluded = sl::Boolean::eTrue;
              constants.motionVectors3D = sl::Boolean::eFalse;
              constants.motionVectorsJittered = sl::Boolean::eFalse;
              // DLSS-G reports eFailReflexNotDetectedAtRuntime without Reflex.
              sl::ReflexOptions reflex_options = {};
              reflex_options.mode = sl::ReflexMode::eLowLatency;
              reflex_options.frameLimitUs = (base_fps == 0u ? 0u : 1000000u / base_fps);
              const sl::Result reflex_result = reflex_set_options(reflex_options);
              sl::DLSSGOptions dlssg_options = {};
              dlssg_options.mode = sl::DLSSGMode::eOn;
              dlssg_options.numFramesToGenerate = 1u;
              dlssg_options.numBackBuffers = falcom_framegen::PRESENT_BUFFER_COUNT;
              dlssg_options.mvecDepthWidth = render_width;
              dlssg_options.mvecDepthHeight = render_height;
              dlssg_options.colorWidth = width;
              dlssg_options.colorHeight = height;
              dlssg_options.colorBufferFormat = static_cast<uint32_t>(format);
              dlssg_options.mvecBufferFormat = static_cast<uint32_t>(DXGI_FORMAT_R16G16_FLOAT);
              dlssg_options.depthBufferFormat = static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT);
              dlssg_options.hudLessBufferFormat = static_cast<uint32_t>(format);
              const sl::ViewportHandle viewport(0u);
              const sl::Extent input_extent = {.top = 0u, .left = 0u, .width = render_width, .height = render_height};
              const sl::Extent display_extent = {.top = 0u, .left = 0u, .width = width, .height = height};
              const std::array<sl::ResourceTag, 3> clear_tags = {{
                  {nullptr, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent},
                  {nullptr, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent},
                  {nullptr, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent},
              }};
              sl::FrameToken* frame_token = nullptr;
              sl::Result first_failure = sl::Result::eOk;
              const char* first_failure_call = "none";
              sl::Result options_result = sl::Result::eErrorInvalidParameter;
              sl::Result state_result = sl::Result::eErrorInvalidParameter;
              sl::DLSSGState last_state = {};
              uint32_t enable_frame = UINT32_MAX;
              uint32_t completed_frames = 0u;
              uint64_t presented_total = 0u;
              uint64_t generated_presents = 0u;
              uint64_t window_presented = 0u;
              uint32_t window_frames = 0u;
              auto last_poll = std::chrono::steady_clock::now();
              const auto check = [&](const char* call, sl::Result result) {
                if (result != sl::Result::eOk && first_failure == sl::Result::eOk) {
                  first_failure = result;
                  first_failure_call = call;
                }
              };
              // numFramesActuallyPresented is the frame count of the most recent present: 1 for the real frame, plus the
              // generated frames DLSS-G actually showed. It is not a running total, so it is read once after every present.
              const auto poll_state = [&]() {
                state_result = dlssg_get_state(viewport, last_state, nullptr);
                if (state_result == sl::Result::eOk) {
                  presented_total += last_state.numFramesActuallyPresented;
                  window_presented += last_state.numFramesActuallyPresented;
                  if (last_state.numFramesActuallyPresented > 1u) {
                    generated_presents += 1u;
                  }
                }
              };
              const auto dlssg_frame = [&](uint32_t frame, FrameStage stage) {
                switch (stage) {
                  case FrameStage::BEFORE_RENDER:
                    frame_token = nullptr;
                    check("slGetNewFrameToken", streamline.get_new_frame_token(frame_token, &frame));
                    if (frame_token == nullptr) return;
                    check("slReflexSleep", reflex_sleep(*frame_token));
                    check("eSimulationStart", pcl_set_marker(sl::PCLMarker::eSimulationStart, *frame_token));
                    check("eSimulationEnd", pcl_set_marker(sl::PCLMarker::eSimulationEnd, *frame_token));
                    check("eRenderSubmitStart", pcl_set_marker(sl::PCLMarker::eRenderSubmitStart, *frame_token));
                    break;
                  case FrameStage::BEFORE_PRESENT: {
                    if (frame_token == nullptr) return;
                    constants.reset = (frame == 0u ? sl::Boolean::eTrue : sl::Boolean::eFalse);
                    check("slSetConstants", streamline.set_constants(constants, *frame_token, viewport));
                    sl::Resource depth_resource(sl::ResourceType::eTex2d, depth.Get(), static_cast<uint32_t>(input_state));
                    sl::Resource motion_resource(sl::ResourceType::eTex2d, motion.Get(), static_cast<uint32_t>(input_state));
                    // The probe frame has no UI, so the shared game frame is its own HUD-less image.
                    sl::Resource hudless_resource(sl::ResourceType::eTex2d, presenter.shared_texture.Get(),
                                                  static_cast<uint32_t>(D3D12_RESOURCE_STATE_COMMON));
                    const std::array<sl::ResourceTag, 3> tags = {{
                        {&depth_resource, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent, &input_extent},
                        {&motion_resource, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent, &input_extent},
                        {&hudless_resource, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent, &display_extent},
                    }};
                    check("slSetTagForFrame", streamline.set_tag_for_frame(*frame_token, viewport, tags.data(),
                                                                          static_cast<uint32_t>(tags.size()), nullptr));
                    check("eRenderSubmitEnd", pcl_set_marker(sl::PCLMarker::eRenderSubmitEnd, *frame_token));
                    check("ePresentStart", pcl_set_marker(sl::PCLMarker::ePresentStart, *frame_token));
                    break;
                  }
                  case FrameStage::AFTER_PRESENT: {
                    if (frame_token == nullptr) return;
                    check("ePresentEnd", pcl_set_marker(sl::PCLMarker::ePresentEnd, *frame_token));
                    // Tags are cleared after every present, as Far Cry 6 does, so no input stays referenced past its frame.
                    check("slSetTagForFrame(clear)", streamline.set_tag_for_frame(*frame_token, viewport, clear_tags.data(),
                                                                                 static_cast<uint32_t>(clear_tags.size()), nullptr));
                    completed_frames = frame + 1u;
                    const auto now = std::chrono::steady_clock::now();
                    if (completed_frames == DLSSG_WARMUP_FRAMES) {
                      options_result = dlssg_set_options(viewport, dlssg_options);
                      enable_frame = frame;
                      last_poll = now;
                    } else if (enable_frame != UINT32_MAX) {
                      poll_state();
                      window_frames += 1u;
                      if (now - last_poll >= std::chrono::seconds(1)) {
                        std::printf("[dlssg] INFO frame=%u slDLSSGGetState=%d status=%u frames=%u presented=%llu "
                                    "generated_presents=%llu foreground=%d\n",
                                    frame, static_cast<int>(state_result), static_cast<uint32_t>(last_state.status), window_frames,
                                    static_cast<unsigned long long>(window_presented),
                                    static_cast<unsigned long long>(generated_presents),
                                    static_cast<int>(GetForegroundWindow() == windows.top));
                        window_frames = 0u;
                        window_presented = 0u;
                        last_poll = now;
                      }
                    }
                    break;
                  }
                }
              };
              std::printf("[dlssg] INFO slReflexSetOptions=%d base_fps_cap=%u frame_limit_us=%u\n", static_cast<int>(reflex_result),
                          base_fps, reflex_options.frameLimitUs);
              run_layout("dlssg-present", windows, &presenter, dlssg_frame);
              const uint32_t frames_after_enable = (enable_frame == UINT32_MAX ? 0u : completed_frames - enable_frame - 1u);
              const double present_ratio =
                  (frames_after_enable > 0u ? static_cast<double>(presented_total) / frames_after_enable : 0.0);
              const bool pass = reflex_result == sl::Result::eOk && options_result == sl::Result::eOk
                                && state_result == sl::Result::eOk && last_state.status == sl::DLSSGStatus::eOk
                                && first_failure == sl::Result::eOk && present_ratio >= DLSSG_MIN_PRESENT_RATIO;
              std::printf("[dlssg] %s real_frames=%u presented=%llu ratio=%.2f generated_presents=%llu status=%u slDLSSGSetOptions=%d "
                          "first_failure=%s:%d frames_to_generate_max=%u base_fps_cap=%u\n",
                          (pass ? "PASS" : "FAIL"), frames_after_enable, static_cast<unsigned long long>(presented_total),
                          present_ratio, static_cast<unsigned long long>(generated_presents),
                          static_cast<uint32_t>(last_state.status), static_cast<int>(options_result), first_failure_call,
                          static_cast<int>(first_failure), last_state.numFramesToGenerateMax, base_fps);
            }
            presenter.swapchain.Reset();
            streamline_factory.Reset();
          }
          PrintLoadedModules("dlssg", L"sl.");
          PrintLoadedModules("dlssg", L"nvngx");
          PrintLoadedModules("dlssg", L"_nvngx");
        }
        presenter.swapchain.Reset();
        std::printf("[dlssg] INFO slShutdown=%d\n", static_cast<int>(streamline.shutdown()));
      }
      destroy_layout_windows(windows);
    }
  }
  return 0;
}
