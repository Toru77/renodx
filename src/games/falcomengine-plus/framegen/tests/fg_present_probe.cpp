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
#include <thread>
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
#include "../../../../../external/DLSS/include/nvsdk_ngx.h"
#include "../../../../../external/DLSS/include/nvsdk_ngx_defs_dlssd.h"

namespace {

constexpr uint32_t PROBE_WIDTH = 1280u;
constexpr uint32_t PROBE_HEIGHT = 720u;
constexpr wchar_t WINDOW_CLASS_NAME[] = L"FalcomFgPresentProbe";
constexpr const char* USAGE =
    "usage: falcom-fg-present-probe "
    "[--case all|isolation|second-swapchain|layout-a|layout-b|streamline|ffx|dlssg|ngx-coexist|ngx-two-devices|ngx-shutdown|share-formats|fsrfg] "
    "[--layout a|b] [--hdr10] [--borderless] [--monitor <n>] [--extent-cycle] [--dll-dir <path>] [--ffx-preload] [--seconds <n>] "
    "[--ngx-order sl-first|rr-first] [--rr-device shared|presenter] [--ngx-identity same|different]"
    " [--rr-shutdown1 never|phase] [--rr-final-shutdown1] [--rr-evaluate]"
    " [--ngx-shutdown-variant solo|solo-keep-capability|other-context|d3d11-alive] [--base-fps <n>]"
    " [--ffx-prepare v2|legacy] [--rr-alive] [--after-streamline]\n"
    "  dlssg, ngx-coexist, ngx-two-devices, ngx-shutdown, share-formats and fsrfg run only when named; they are not part of all. "
    "--base-fps caps their real frames (default 60, 0 = uncapped).\n";
constexpr std::array<std::pair<const char*, wchar_t>, 2> LAYOUT_CASES = {{{"layout-a", L'a'}, {"layout-b", L'b'}}};

// DLSS-G is switched on after this many complete tagged frames (Far Cry 6 waits for 8 complete input frames).
constexpr uint32_t DLSSG_WARMUP_FRAMES = 8u;
// With one generated frame per real frame, about two frames reach the display per real frame.
constexpr double DLSSG_MIN_PRESENT_RATIO = 1.8;
// Default real-frame rate for the dlssg case, enforced by Reflex's frame limiter inside slReflexSleep. DLSS-G shows a
// generated frame only when it can be presented before the next real frame; an uncapped base of 1000+ fps leaves no
// room for one (M1b runs: 1:1 presents at ~1240 fps).
constexpr uint32_t DLSSG_DEFAULT_BASE_FPS = 60u;

// FSR FG is enabled after this many frames (the same warm-up as DLSS-G), and passes when the swapchain dispatched frame
// generation for at least this share of the enabled real frames.
constexpr uint32_t FSRFG_WARMUP_FRAMES = 8u;
constexpr double FSRFG_MIN_DISPATCH_RATIO = 0.9;

// The FFX swapchain calls the frame generation callback, possibly on its own thread; the probe forwards it to
// ffxDispatch on the frame generation context (as AMD's samples do) and counts the results.
struct FsrDispatchCounter {
  PfnFfxDispatch dispatch = nullptr;
  ffxContext* context = nullptr;
  std::atomic<uint64_t> dispatched{0u};
  std::atomic<uint64_t> failed{0u};
  std::atomic<uint32_t> first_failure{FFX_API_RETURN_OK};
};

// Points in a probe frame where a case's per-frame hook runs (see run_layout).
enum class FrameStage : uint8_t { BEFORE_RENDER,
                                  BEFORE_PRESENT,
                                  AFTER_PRESENT };

// Driver exports that nvsdk_ngx.h does not declare (the static NGX library wraps them), with the signatures
// world/rr/rr_d3d12.hpp and rr_ngx.hpp use.
using NgxD3D12InitProjectIdFn = NVSDK_NGX_Result(NVSDK_CONV*)(const char*, NVSDK_NGX_EngineType, const char*, const wchar_t*,
                                                             ID3D12Device*, NVSDK_NGX_Version, const NVSDK_NGX_FeatureCommonInfo*);
using NgxD3D11InitProjectIdFn = NVSDK_NGX_Result(NVSDK_CONV*)(const char*, NVSDK_NGX_EngineType, const char*, const wchar_t*,
                                                             ID3D11Device*, NVSDK_NGX_Version, const NVSDK_NGX_FeatureCommonInfo*);
using NgxD3D11ShutdownFn = NVSDK_NGX_Result(NVSDK_CONV*)();

// Sora 2nd's own NGX identity (its NVSDK_NGX_D3D11_Init_ProjectID call); RR replays the game's identity on D3D12.
constexpr const char* SORA2ND_NGX_PROJECT_ID = "a0f57b54-1daf-4934-90ae-c4035c19df04";

enum class NgxAction : uint8_t { NONE,
                                 RR_INIT,
                                 RR_SHUTDOWN,
                                 GAME_D3D11_SHUTDOWN,
                                 RR_RECREATE_FEATURE };
// Q10 coexistence matrix: DLSS-G runs on the isolated presenter device through every phase while the RR stand-in changes
// NGX state on the shared device.
constexpr std::array<std::pair<const char*, NgxAction>, 6> NGX_PHASES = {{
    {"baseline", NgxAction::NONE},
    {"rr-init", NgxAction::RR_INIT},
    {"rr-teardown", NgxAction::RR_SHUTDOWN},
    {"rr-reinit", NgxAction::RR_INIT},
    {"game-d3d11-global-shutdown", NgxAction::GAME_D3D11_SHUTDOWN},
    {"rr-recreate-feature", NgxAction::RR_RECREATE_FEATURE},
}};
constexpr std::chrono::seconds NGX_PHASE_DURATION{3};

// --extent-cycle: the depth/motion extent as a fraction of the display size, stepped every EXTENT_STEP_DURATION while
// the inputs stay allocated at display size (how M2-M4 follow the game's internal resolution).
constexpr std::array<float, 4> EXTENT_CYCLE_SCALES = {0.5f, 0.58f, 0.67f, 1.f};
constexpr std::chrono::seconds EXTENT_STEP_DURATION{2};

// RR stand-in: the shared D3D12CreateDevice device (as RR and rt12 get it) and the driver's NGX exports.
struct RrNgxSession {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> command_list;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  falcom_framegen::UniqueHandle fence_event;
  uint64_t fence_value = 0u;
  bool ready = false;
  HMODULE ngx_module = nullptr;
  bool ngx_was_loaded = false;
  NgxD3D12InitProjectIdFn init_project_id = nullptr;
  decltype(&NVSDK_NGX_D3D12_GetCapabilityParameters) get_capability_parameters = nullptr;
  decltype(&NVSDK_NGX_D3D12_AllocateParameters) allocate_parameters = nullptr;
  decltype(&NVSDK_NGX_D3D12_DestroyParameters) destroy_parameters = nullptr;
  decltype(&NVSDK_NGX_D3D12_CreateFeature) create_feature = nullptr;
  decltype(&NVSDK_NGX_D3D12_ReleaseFeature) release_feature = nullptr;
  decltype(&NVSDK_NGX_D3D12_Shutdown1) shutdown1 = nullptr;
  decltype(&NVSDK_NGX_D3D12_EvaluateFeature) evaluate_feature = nullptr;
  // --rr-evaluate inputs, zero-filled committed resources: render-size guides, display-size UAV output.
  Microsoft::WRL::ComPtr<ID3D12Resource> eval_color;
  Microsoft::WRL::ComPtr<ID3D12Resource> eval_depth;
  Microsoft::WRL::ComPtr<ID3D12Resource> eval_motion;
  Microsoft::WRL::ComPtr<ID3D12Resource> eval_albedo;
  Microsoft::WRL::ComPtr<ID3D12Resource> eval_specular;
  Microsoft::WRL::ComPtr<ID3D12Resource> eval_normals;
  Microsoft::WRL::ComPtr<ID3D12Resource> eval_output;
  NgxD3D11InitProjectIdFn d3d11_init_project_id = nullptr;
  NgxD3D11ShutdownFn d3d11_shutdown = nullptr;
  NVSDK_NGX_Parameter* capability_parameters = nullptr;
  NVSDK_NGX_Parameter* feature_parameters = nullptr;
  NVSDK_NGX_Handle* feature = nullptr;
  bool initialized = false;
};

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
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> shared_render_target;
  falcom_framegen::SharedFrame11 shared;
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

// Last-chance report for a crash inside a runtime (NGX, Streamline): the faulting module and offset, printed before the
// process dies. stdout is unbuffered (wmain), so the lines before it are the real last steps.
LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* exception) {
  const EXCEPTION_RECORD* record = exception->ExceptionRecord;
  HMODULE module = nullptr;
  std::array<wchar_t, 1024> module_path = {};
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         static_cast<LPCWSTR>(record->ExceptionAddress), &module)
      != FALSE) {
    GetModuleFileNameW(module, module_path.data(), static_cast<DWORD>(module_path.size()));
  }
  std::printf("[crash] code=0x%08lx module=%s offset=0x%llx thread=%lu\n", record->ExceptionCode,
              falcom_framegen::ToUtf8(module_path.data()).c_str(),
              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(record->ExceptionAddress)
                                              - reinterpret_cast<uintptr_t>(module)),
              GetCurrentThreadId());
  return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  // Window and swapchain sizes are physical pixels; a DPI-virtualized window is stretched by DWM and always composed.
  const BOOL dpi_aware = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  // Redirected stdout is block-buffered; a runtime crash would drop the last lines, which are the ones that locate it.
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  SetUnhandledExceptionFilter(&OnUnhandledException);
  std::printf("[probe] main_thread=%lu\n", GetCurrentThreadId());
  std::string case_filter = "all";
  std::filesystem::path dll_directory;
  wchar_t layout = L'a';
  bool hdr10 = false;
  bool ffx_preload = false;
  bool borderless = false;
  uint32_t monitor_number = 0u;
  bool rr_first = false;
  bool rr_on_presenter = false;
  bool ngx_same_identity = false;
  bool rr_runtime_shutdown1 = false;
  bool rr_final_shutdown1 = false;
  bool rr_evaluate = false;
  std::string ngx_shutdown_variant = "solo";
  bool extent_cycle = false;
  uint32_t base_fps = DLSSG_DEFAULT_BASE_FPS;
  bool ffx_prepare_legacy = false;
  bool rr_alive = false;
  bool after_streamline = false;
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
    } else if (argument == L"--ngx-order" && has_value) {
      index += 1;
      const std::wstring_view ngx_order = argv[index];
      if (ngx_order != L"sl-first" && ngx_order != L"rr-first") {
        std::printf("%s", USAGE);
        return 2;
      }
      rr_first = ngx_order == L"rr-first";
    } else if (argument == L"--rr-device" && has_value) {
      index += 1;
      const std::wstring_view rr_device = argv[index];
      if (rr_device != L"shared" && rr_device != L"presenter") {
        std::printf("%s", USAGE);
        return 2;
      }
      rr_on_presenter = rr_device == L"presenter";
    } else if (argument == L"--ngx-identity" && has_value) {
      index += 1;
      const std::wstring_view ngx_identity = argv[index];
      if (ngx_identity != L"same" && ngx_identity != L"different") {
        std::printf("%s", USAGE);
        return 2;
      }
      ngx_same_identity = ngx_identity == L"same";
    } else if (argument == L"--extent-cycle") {
      extent_cycle = true;
    } else if (argument == L"--rr-shutdown1" && has_value) {
      index += 1;
      const std::wstring_view rr_shutdown1 = argv[index];
      if (rr_shutdown1 != L"never" && rr_shutdown1 != L"phase") {
        std::printf("%s", USAGE);
        return 2;
      }
      rr_runtime_shutdown1 = rr_shutdown1 == L"phase";
    } else if (argument == L"--rr-final-shutdown1") {
      rr_final_shutdown1 = true;
    } else if (argument == L"--rr-evaluate") {
      rr_evaluate = true;
    } else if (argument == L"--ngx-shutdown-variant" && has_value) {
      index += 1;
      ngx_shutdown_variant = falcom_framegen::ToUtf8(argv[index]);
      if (ngx_shutdown_variant != "solo" && ngx_shutdown_variant != "solo-keep-capability"
          && ngx_shutdown_variant != "other-context" && ngx_shutdown_variant != "d3d11-alive") {
        std::printf("%s", USAGE);
        return 2;
      }
    } else if (argument == L"--monitor" && has_value) {
      index += 1;
      monitor_number = static_cast<uint32_t>(std::wcstoul(argv[index], nullptr, 10));
    } else if (argument == L"--ffx-prepare" && has_value) {
      index += 1;
      const std::wstring_view ffx_prepare = argv[index];
      if (ffx_prepare != L"v2" && ffx_prepare != L"legacy") {
        std::printf("%s", USAGE);
        return 2;
      }
      ffx_prepare_legacy = ffx_prepare == L"legacy";
    } else if (argument == L"--rr-alive") {
      rr_alive = true;
    } else if (argument == L"--after-streamline") {
      after_streamline = true;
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
    // --monitor n picks the n-th monitor in EnumDisplayMonitors order; without it, the primary monitor.
    HMONITOR target_monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (monitor_number != 0u) {
      std::vector<HMONITOR> monitors;
      EnumDisplayMonitors(
          nullptr, nullptr,
          [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
            reinterpret_cast<std::vector<HMONITOR>*>(data)->push_back(monitor);
            return TRUE;
          },
          reinterpret_cast<LPARAM>(&monitors));
      if (monitor_number > monitors.size()) {
        std::printf("[probe] FAIL --monitor %u: %zu monitors\n", monitor_number, monitors.size());
        return 1;
      }
      target_monitor = monitors[monitor_number - 1u];
    }
    if (GetMonitorInfoW(target_monitor, &monitor_info) == FALSE) {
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
    if (SUCCEEDED(game_hr)) {
      game_hr = falcom_framegen::CreateSharedFrame11(game->device.Get(), width, height, format, &game->shared);
    }
    if (SUCCEEDED(game_hr)) {
      game_hr = game->device->CreateRenderTargetView(game->shared.texture.Get(), nullptr, game->shared_render_target.GetAddressOf());
    }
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
      layout_hr = falcom_framegen::OpenSharedFrame(game.shared.texture_handle.get(), game.shared.fence_handle.get(), presenter);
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
      game.shared.fence_value += 1u;
      game.context->Signal(game.shared.fence.Get(), game.shared.fence_value);
      game.context->Flush();
      const HRESULT game_present_hr = game.swapchain->Present(0u, 0u);
      if (FAILED(game_present_hr) && SUCCEEDED(first_game_present_hr)) {
        first_game_present_hr = game_present_hr;
      }
      on_frame(frames, FrameStage::BEFORE_PRESENT);
      presenter_hr = falcom_framegen::PresentSharedFrame(presenter->shared_texture.Get(), game.shared.fence_value, 0u, presenter);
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

  // Q10 RR stand-in, used by ngx-coexist and ngx-two-devices. RR's calls (world/rr/rr_d3d12.hpp), with a log line before
  // every NGX call so a crash is located by the last line printed.
  const std::wstring ngx_path = falcom_framegen::ResolveRuntimeDirectory(dll_directory).wstring();
  const std::array<const wchar_t*, 1> ngx_feature_paths = {ngx_path.c_str()};
  NVSDK_NGX_FeatureCommonInfo ngx_common_info = {};
  ngx_common_info.PathListInfo.Path = ngx_feature_paths.data();
  ngx_common_info.PathListInfo.Length = static_cast<unsigned int>(ngx_feature_paths.size());
  bool ngx_actions_ok = true;
  const auto rr_create_objects = [&](RrNgxSession* session) -> HRESULT {
    const D3D12_COMMAND_QUEUE_DESC queue_desc = {
        .Type = D3D12_COMMAND_LIST_TYPE_DIRECT,
        .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
        .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
        .NodeMask = 0u,
    };
    HRESULT hr = session->device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(session->queue.GetAddressOf()));
    if (SUCCEEDED(hr)) {
      hr = session->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(session->allocator.GetAddressOf()));
    }
    if (SUCCEEDED(hr)) {
      hr = session->device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, session->allocator.Get(), nullptr,
                                              IID_PPV_ARGS(session->command_list.GetAddressOf()));
    }
    if (SUCCEEDED(hr)) {
      hr = session->command_list->Close();
    }
    if (SUCCEEDED(hr)) {
      hr = session->device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(session->fence.GetAddressOf()));
    }
    const D3D12_HEAP_PROPERTIES eval_heap = {
        .Type = D3D12_HEAP_TYPE_DEFAULT,
        .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
        .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
        .CreationNodeMask = 1u,
        .VisibleNodeMask = 1u,
    };
    const auto create_eval = [&](uint32_t eval_width, uint32_t eval_height, DXGI_FORMAT eval_format, bool unordered,
                                 Microsoft::WRL::ComPtr<ID3D12Resource>* resource) {
      const D3D12_RESOURCE_DESC eval_desc = {
          .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Alignment = 0u,
          .Width = eval_width,
          .Height = eval_height,
          .DepthOrArraySize = 1u,
          .MipLevels = 1u,
          .Format = eval_format,
          .SampleDesc = {.Count = 1u, .Quality = 0u},
          .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
          .Flags = (unordered ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE),
      };
      const D3D12_RESOURCE_STATES eval_state =
          (unordered ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                     : (D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
      return session->device->CreateCommittedResource(&eval_heap, D3D12_HEAP_FLAG_NONE, &eval_desc, eval_state, nullptr,
                                                      IID_PPV_ARGS(resource->GetAddressOf()));
    };
    if (SUCCEEDED(hr)) {
      hr = create_eval(width / 2u, height / 2u, DXGI_FORMAT_R16G16B16A16_FLOAT, false, &session->eval_color);
    }
    if (SUCCEEDED(hr)) {
      hr = create_eval(width / 2u, height / 2u, DXGI_FORMAT_R32_FLOAT, false, &session->eval_depth);
    }
    if (SUCCEEDED(hr)) {
      hr = create_eval(width / 2u, height / 2u, DXGI_FORMAT_R16G16_FLOAT, false, &session->eval_motion);
    }
    if (SUCCEEDED(hr)) {
      hr = create_eval(width / 2u, height / 2u, DXGI_FORMAT_R8G8B8A8_UNORM, false, &session->eval_albedo);
    }
    if (SUCCEEDED(hr)) {
      hr = create_eval(width / 2u, height / 2u, DXGI_FORMAT_R8G8B8A8_UNORM, false, &session->eval_specular);
    }
    if (SUCCEEDED(hr)) {
      hr = create_eval(width / 2u, height / 2u, DXGI_FORMAT_R16G16B16A16_FLOAT, false, &session->eval_normals);
    }
    if (SUCCEEDED(hr)) {
      hr = create_eval(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, true, &session->eval_output);
    }
    session->fence_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    session->ready = SUCCEEDED(hr) && session->fence_event != nullptr;
    return hr;
  };
  // Records the RayReconstruction CreateFeature with RR's creation parameters on the session's device and waits for it.
  const auto rr_create_feature = [&](RrNgxSession* session) -> NVSDK_NGX_Result {
    if (!session->initialized) return NVSDK_NGX_Result_Fail;
    if (session->feature != nullptr) {
      std::printf("[ngx] CALL NVSDK_NGX_D3D12_ReleaseFeature device=%p\n", static_cast<void*>(session->device.Get()));
      session->release_feature(std::exchange(session->feature, nullptr));
    }
    if (session->feature_parameters == nullptr) {
      std::printf("[ngx] CALL NVSDK_NGX_D3D12_AllocateParameters device=%p\n", static_cast<void*>(session->device.Get()));
      const NVSDK_NGX_Result allocate_result = session->allocate_parameters(&session->feature_parameters);
      if (NVSDK_NGX_FAILED(allocate_result) || session->feature_parameters == nullptr) return NVSDK_NGX_Result_Fail;
    }
    NVSDK_NGX_Parameter* parameters = session->feature_parameters;
    parameters->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
    parameters->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
    parameters->Set(NVSDK_NGX_Parameter_Width, width / 2u);
    parameters->Set(NVSDK_NGX_Parameter_Height, height / 2u);
    parameters->Set(NVSDK_NGX_Parameter_OutWidth, width);
    parameters->Set(NVSDK_NGX_Parameter_OutHeight, height);
    parameters->Set(NVSDK_NGX_Parameter_PerfQualityValue, static_cast<int>(NVSDK_NGX_PerfQuality_Value_MaxPerf));
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
                    static_cast<int>(NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes
                                     | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted));
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Denoise_Mode, static_cast<int>(NVSDK_NGX_DLSS_Denoise_Mode_DLUnified));
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Roughness_Mode, static_cast<unsigned int>(NVSDK_NGX_DLSS_Roughness_Mode_Packed));
    parameters->Set(NVSDK_NGX_Parameter_Use_HW_Depth, static_cast<unsigned int>(NVSDK_NGX_DLSS_Depth_Type_HW));
    parameters->Set(NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
    HRESULT hr = session->allocator->Reset();
    if (SUCCEEDED(hr)) {
      hr = session->command_list->Reset(session->allocator.Get(), nullptr);
    }
    if (FAILED(hr)) return NVSDK_NGX_Result_Fail;
    std::printf("[ngx] CALL NVSDK_NGX_D3D12_CreateFeature(RayReconstruction) device=%p\n", static_cast<void*>(session->device.Get()));
    const NVSDK_NGX_Result create_result =
        session->create_feature(session->command_list.Get(), NVSDK_NGX_Feature_RayReconstruction, parameters, &session->feature);
    hr = session->command_list->Close();
    if (SUCCEEDED(hr)) {
      std::array<ID3D12CommandList*, 1> command_lists = {session->command_list.Get()};
      session->queue->ExecuteCommandLists(static_cast<UINT>(command_lists.size()), command_lists.data());
      session->fence_value += 1u;
      hr = session->queue->Signal(session->fence.Get(), session->fence_value);
    }
    if (SUCCEEDED(hr)) {
      hr = session->fence->SetEventOnCompletion(session->fence_value, session->fence_event.get());
    }
    if (FAILED(hr)) return NVSDK_NGX_Result_Fail;
    WaitForSingleObject(session->fence_event.get(), INFINITE);
    std::printf("[ngx] DONE CreateFeature result=0x%08x\n", static_cast<uint32_t>(create_result));
    return create_result;
  };
  // RR's teardown order (rr_d3d12.hpp Shutdown): capability parameters, feature, feature parameters, then Shutdown1 only
  // when shutdown_ngx is set; otherwise the NGX context is kept and the session can create features again.
  const auto rr_shutdown = [&](RrNgxSession* session, bool destroy_capability, bool shutdown_ngx) -> NVSDK_NGX_Result {
    if (!session->initialized) return NVSDK_NGX_Result_Fail;
    std::printf("[ngx] CALL DestroyParameters/ReleaseFeature device=%p destroy_capability=%d\n",
                static_cast<void*>(session->device.Get()), static_cast<int>(destroy_capability));
    if (destroy_capability && session->capability_parameters != nullptr) {
      session->destroy_parameters(std::exchange(session->capability_parameters, nullptr));
    }
    if (session->feature != nullptr) {
      session->release_feature(std::exchange(session->feature, nullptr));
    }
    if (session->feature_parameters != nullptr) {
      session->destroy_parameters(std::exchange(session->feature_parameters, nullptr));
    }
    if (!shutdown_ngx) {
      std::printf("[ngx] SKIP NVSDK_NGX_D3D12_Shutdown1 device=%p (context kept)\n", static_cast<void*>(session->device.Get()));
      return NVSDK_NGX_Result_Success;
    }
    session->initialized = false;
    std::printf("[ngx] CALL NVSDK_NGX_D3D12_Shutdown1 device=%p\n", static_cast<void*>(session->device.Get()));
    return session->shutdown1(session->device.Get());
  };
  const auto rr_init = [&](RrNgxSession* session, const char* phase_name, const char* project_id) {
    std::printf("[ngx] BEGIN phase=%s action=rr-init device=%p project=%s\n", phase_name,
                static_cast<void*>(session->device.Get()), project_id);
    if (session->ready && session->ngx_module == nullptr) {
      session->ngx_module = GetModuleHandleW(L"_nvngx.dll");
      session->ngx_was_loaded = session->ngx_module != nullptr;
      const HMODULE driver_module = GetModuleHandleW(L"nvwgf2umx.dll");
      if (session->ngx_module == nullptr && driver_module != nullptr) {
        std::array<wchar_t, 32768> driver_path = {};
        const DWORD driver_length = GetModuleFileNameW(driver_module, driver_path.data(), static_cast<DWORD>(driver_path.size()));
        if (driver_length != 0u && driver_length < driver_path.size()) {
          std::string load_failure;
          session->ngx_module = falcom_framegen::LoadModuleFromPath(
              std::filesystem::path(driver_path.data()).parent_path() / L"_nvngx.dll", &load_failure);
          if (session->ngx_module == nullptr) {
            std::printf("[ngx] INFO _nvngx.dll %s\n", load_failure.c_str());
          }
        }
      }
      if (session->ngx_module != nullptr) {
        session->init_project_id =
            reinterpret_cast<NgxD3D12InitProjectIdFn>(GetProcAddress(session->ngx_module, "NVSDK_NGX_D3D12_Init_ProjectID"));
        session->get_capability_parameters = reinterpret_cast<decltype(session->get_capability_parameters)>(
            GetProcAddress(session->ngx_module, "NVSDK_NGX_D3D12_GetCapabilityParameters"));
        session->allocate_parameters = reinterpret_cast<decltype(session->allocate_parameters)>(
            GetProcAddress(session->ngx_module, "NVSDK_NGX_D3D12_AllocateParameters"));
        session->destroy_parameters = reinterpret_cast<decltype(session->destroy_parameters)>(
            GetProcAddress(session->ngx_module, "NVSDK_NGX_D3D12_DestroyParameters"));
        session->create_feature = reinterpret_cast<decltype(session->create_feature)>(
            GetProcAddress(session->ngx_module, "NVSDK_NGX_D3D12_CreateFeature"));
        session->release_feature = reinterpret_cast<decltype(session->release_feature)>(
            GetProcAddress(session->ngx_module, "NVSDK_NGX_D3D12_ReleaseFeature"));
        session->shutdown1 =
            reinterpret_cast<decltype(session->shutdown1)>(GetProcAddress(session->ngx_module, "NVSDK_NGX_D3D12_Shutdown1"));
        session->evaluate_feature = reinterpret_cast<decltype(session->evaluate_feature)>(
            GetProcAddress(session->ngx_module, "NVSDK_NGX_D3D12_EvaluateFeature"));
        session->d3d11_init_project_id =
            reinterpret_cast<NgxD3D11InitProjectIdFn>(GetProcAddress(session->ngx_module, "NVSDK_NGX_D3D11_Init_ProjectID"));
        // nvsdk_ngx.h declares the global NVSDK_NGX_D3D11_Shutdown only as deprecated; the driver still exports it.
        session->d3d11_shutdown =
            reinterpret_cast<NgxD3D11ShutdownFn>(GetProcAddress(session->ngx_module, "NVSDK_NGX_D3D11_Shutdown"));
      }
      std::printf("[ngx] INFO ngx_module=%d already_loaded=%d\n", static_cast<int>(session->ngx_module != nullptr),
                  static_cast<int>(session->ngx_was_loaded));
      PrintLoadedModules("ngx", L"_nvngx");
    }
    const bool exports_ready = session->init_project_id != nullptr && session->get_capability_parameters != nullptr
                               && session->allocate_parameters != nullptr && session->destroy_parameters != nullptr
                               && session->create_feature != nullptr && session->release_feature != nullptr
                               && session->shutdown1 != nullptr;
    NVSDK_NGX_Result init_result = NVSDK_NGX_Result_Fail;
    if (session->ready && exports_ready) {
      std::printf("[ngx] CALL NVSDK_NGX_D3D12_Init_ProjectID device=%p\n", static_cast<void*>(session->device.Get()));
      init_result = session->init_project_id(project_id, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "0.0", ngx_path.c_str(),
                                             session->device.Get(), NVSDK_NGX_Version_API, &ngx_common_info);
    }
    NVSDK_NGX_Result capability_result = NVSDK_NGX_Result_Fail;
    int available = 0;
    if (NVSDK_NGX_SUCCEED(init_result)) {
      session->initialized = true;
      std::printf("[ngx] CALL NVSDK_NGX_D3D12_GetCapabilityParameters device=%p\n", static_cast<void*>(session->device.Get()));
      capability_result = session->get_capability_parameters(&session->capability_parameters);
    }
    if (NVSDK_NGX_SUCCEED(capability_result) && session->capability_parameters != nullptr) {
      capability_result = session->capability_parameters->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &available);
    }
    NVSDK_NGX_Result create_result = NVSDK_NGX_Result_Fail;
    if (available != 0) {
      create_result = rr_create_feature(session);
    }
    ngx_actions_ok = ngx_actions_ok && NVSDK_NGX_SUCCEED(create_result);
    std::printf("[ngx] INFO phase=%s action=rr-init init=0x%08x capability=0x%08x available=%d create=0x%08x\n", phase_name,
                static_cast<uint32_t>(init_result), static_cast<uint32_t>(capability_result), available,
                static_cast<uint32_t>(create_result));
  };

  if (case_filter == "dlssg" || case_filter == "ngx-coexist") {
    const bool ngx_coexist = case_filter == "ngx-coexist";
    if (ngx_coexist) {
      seconds = static_cast<uint32_t>(NGX_PHASES.size() * static_cast<size_t>(NGX_PHASE_DURATION.count())) + 2u;
    }
    if (extent_cycle) {
      // Two full cycles, so the 100% -> 50% wrap is measured too.
      seconds = (std::max)(seconds, static_cast<uint32_t>(2u * EXTENT_CYCLE_SCALES.size()
                                                          * static_cast<size_t>(EXTENT_STEP_DURATION.count())) + 2u);
    }
    RrNgxSession rr;
    if (ngx_coexist && !rr_on_presenter) {
      HRESULT rr_hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(rr.device.GetAddressOf()));
      if (SUCCEEDED(rr_hr)) {
        rr_hr = rr_create_objects(&rr);
      }
      std::printf("[ngx-coexist] INFO order=%s rr_device=shared rr_device_hr=0x%08lx ready=%d\n", (rr_first ? "rr-first" : "sl-first"),
                  static_cast<unsigned long>(rr_hr), static_cast<int>(rr.ready));
    }
    size_t phases_completed = 0u;
    bool phases_ok = true;
    uint64_t phase_presented = 0u;
    uint32_t phase_start_frame = 0u;
    auto phase_start = std::chrono::steady_clock::now();
    uint32_t rr_evaluations = 0u;
    uint32_t rr_evaluation_failures = 0u;
    NVSDK_NGX_Result rr_first_evaluation_failure = NVSDK_NGX_Result_Success;
    const NVSDK_NGX_Handle* rr_evaluated_feature = nullptr;
    if (ngx_coexist && rr_first && !rr_on_presenter) {
      rr_init(&rr, "pre-streamline", SORA2ND_NGX_PROJECT_ID);
    }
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
          // --rr-device presenter: the RR stand-in shares the device Streamline gets (single-device NGX, Option A). In
          // rr-first it initializes NGX before slSetD3DDevice, which is when Streamline initializes its own.
          if (ngx_coexist && rr_on_presenter) {
            rr.device = presenter.device;
            const HRESULT rr_hr = rr_create_objects(&rr);
            std::printf("[ngx-coexist] INFO order=%s rr_device=presenter rr_device_hr=0x%08lx ready=%d\n",
                        (rr_first ? "rr-first" : "sl-first"), static_cast<unsigned long>(rr_hr), static_cast<int>(rr.ready));
            if (rr_first) {
              rr_init(&rr, "pre-streamline", SORA2ND_NGX_PROJECT_ID);
            }
          }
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
            // --extent-cycle allocates the inputs at display size and moves only the tag extent; otherwise the inputs are
            // exactly render-sized as in M1b.
            const uint32_t input_width = (extent_cycle ? width : render_width);
            const uint32_t input_height = (extent_cycle ? height : render_height);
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
                  .Width = input_width,
                  .Height = input_height,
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
              dlssg_options.mvecDepthWidth = input_width;
              dlssg_options.mvecDepthHeight = input_height;
              if (extent_cycle) {
                dlssg_options.flags = sl::DLSSGFlags::eDynamicResolutionEnabled;
                dlssg_options.dynamicResWidth = render_width;
                dlssg_options.dynamicResHeight = render_height;
              }
              dlssg_options.colorWidth = width;
              dlssg_options.colorHeight = height;
              dlssg_options.colorBufferFormat = static_cast<uint32_t>(format);
              dlssg_options.mvecBufferFormat = static_cast<uint32_t>(DXGI_FORMAT_R16G16_FLOAT);
              dlssg_options.depthBufferFormat = static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT);
              dlssg_options.hudLessBufferFormat = static_cast<uint32_t>(format);
              const sl::ViewportHandle viewport(0u);
              sl::Extent input_extent = {.top = 0u, .left = 0u, .width = render_width, .height = render_height};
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
              uint32_t extent_steps_completed = 0u;
              bool extent_steps_ok = true;
              uint64_t extent_step_presented = 0u;
              uint32_t extent_step_start_frame = 0u;
              auto extent_step_start = std::chrono::steady_clock::now();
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
                  phase_presented += last_state.numFramesActuallyPresented;
                  extent_step_presented += last_state.numFramesActuallyPresented;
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
                    // --rr-evaluate: one RR EvaluateFeature per frame on the RR session's own queue while DLSS-G runs, with
                    // RR's input set (rr_d3d12.hpp:716-736) on zero-filled resources; reset whenever the feature is new.
                    if (ngx_coexist && rr_evaluate && rr.feature != nullptr && rr.evaluate_feature != nullptr) {
                      NVSDK_NGX_Parameter* eval_parameters = rr.feature_parameters;
                      eval_parameters->Set(NVSDK_NGX_Parameter_Color, rr.eval_color.Get());
                      eval_parameters->Set(NVSDK_NGX_Parameter_Output, rr.eval_output.Get());
                      eval_parameters->Set(NVSDK_NGX_Parameter_Depth, rr.eval_depth.Get());
                      eval_parameters->Set(NVSDK_NGX_Parameter_MotionVectors, rr.eval_motion.Get());
                      eval_parameters->Set(NVSDK_NGX_Parameter_DiffuseAlbedo, rr.eval_albedo.Get());
                      eval_parameters->Set(NVSDK_NGX_Parameter_SpecularAlbedo, rr.eval_specular.Get());
                      eval_parameters->Set(NVSDK_NGX_Parameter_GBuffer_Normals, rr.eval_normals.Get());
                      eval_parameters->Set(NVSDK_NGX_Parameter_GBuffer_Roughness, rr.eval_normals.Get());
                      eval_parameters->Set(NVSDK_NGX_Parameter_Jitter_Offset_X, 0.f);
                      eval_parameters->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, 0.f);
                      eval_parameters->Set(NVSDK_NGX_Parameter_MV_Scale_X, 1.f);
                      eval_parameters->Set(NVSDK_NGX_Parameter_MV_Scale_Y, 1.f);
                      eval_parameters->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.f);
                      eval_parameters->Set(NVSDK_NGX_Parameter_Reset, (rr.feature != rr_evaluated_feature ? 1 : 0));
                      eval_parameters->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, width / 2u);
                      eval_parameters->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, height / 2u);
                      rr_evaluated_feature = rr.feature;
                      NVSDK_NGX_Result eval_result = NVSDK_NGX_Result_Fail;
                      HRESULT eval_hr = rr.allocator->Reset();
                      if (SUCCEEDED(eval_hr)) {
                        eval_hr = rr.command_list->Reset(rr.allocator.Get(), nullptr);
                      }
                      if (SUCCEEDED(eval_hr)) {
                        eval_result = rr.evaluate_feature(rr.command_list.Get(), rr.feature, eval_parameters, nullptr);
                        eval_hr = rr.command_list->Close();
                      }
                      if (SUCCEEDED(eval_hr)) {
                        std::array<ID3D12CommandList*, 1> eval_lists = {rr.command_list.Get()};
                        rr.queue->ExecuteCommandLists(static_cast<UINT>(eval_lists.size()), eval_lists.data());
                        rr.fence_value += 1u;
                        eval_hr = rr.queue->Signal(rr.fence.Get(), rr.fence_value);
                      }
                      if (SUCCEEDED(eval_hr)) {
                        eval_hr = rr.fence->SetEventOnCompletion(rr.fence_value, rr.fence_event.get());
                      }
                      if (SUCCEEDED(eval_hr)) {
                        WaitForSingleObject(rr.fence_event.get(), INFINITE);
                      }
                      rr_evaluations += 1u;
                      if (FAILED(eval_hr) || NVSDK_NGX_FAILED(eval_result)) {
                        if (rr_evaluation_failures == 0u) {
                          rr_first_evaluation_failure = eval_result;
                        }
                        rr_evaluation_failures += 1u;
                      }
                    }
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
                      phase_presented = 0u;
                      phase_start_frame = frame;
                      phase_start = now;
                      extent_step_presented = 0u;
                      extent_step_start_frame = frame;
                      extent_step_start = now;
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
                    if (ngx_coexist && enable_frame != UINT32_MAX && phases_completed < NGX_PHASES.size()
                        && now - phase_start >= NGX_PHASE_DURATION) {
                      const uint32_t phase_frames = frame - phase_start_frame;
                      const double phase_ratio =
                          (phase_frames > 0u ? static_cast<double>(phase_presented) / phase_frames : 0.0);
                      const bool phase_ok = state_result == sl::Result::eOk && last_state.status == sl::DLSSGStatus::eOk
                                            && phase_ratio >= DLSSG_MIN_PRESENT_RATIO;
                      phases_ok = phases_ok && phase_ok;
                      std::printf("[ngx-coexist] PHASE %s name=%s real_frames=%u presented=%llu ratio=%.2f status=%u\n",
                                  (phase_ok ? "OK" : "BROKEN"), NGX_PHASES[phases_completed].first, phase_frames,
                                  static_cast<unsigned long long>(phase_presented), phase_ratio,
                                  static_cast<uint32_t>(last_state.status));
                      phases_completed += 1u;
                      phase_presented = 0u;
                      phase_start_frame = frame;
                      phase_start = now;
                      last_poll = now;
                      if (phases_completed < NGX_PHASES.size()) {
                        const auto& [phase_name, phase_action] = NGX_PHASES[phases_completed];
                        // rr-first already ran the first RR init before Streamline loaded.
                        const NgxAction action =
                            ((rr_first && phases_completed == 1u) ? NgxAction::NONE : phase_action);
                        std::printf("[ngx] BEGIN phase=%s\n", phase_name);
                        switch (action) {
                          case NgxAction::NONE:
                            break;
                          case NgxAction::RR_INIT:
                            rr_init(&rr, phase_name, SORA2ND_NGX_PROJECT_ID);
                            break;
                          case NgxAction::RR_SHUTDOWN: {
                            const NVSDK_NGX_Result shutdown_result = rr_shutdown(&rr, true, rr_runtime_shutdown1);
                            ngx_actions_ok = ngx_actions_ok && NVSDK_NGX_SUCCEED(shutdown_result);
                            std::printf("[ngx-coexist] INFO phase=%s action=rr-teardown result=0x%08x\n", phase_name,
                                        static_cast<uint32_t>(shutdown_result));
                            break;
                          }
                          case NgxAction::GAME_D3D11_SHUTDOWN: {
                            Microsoft::WRL::ComPtr<ID3D11Device> game_device;
                            const D3D_FEATURE_LEVEL game_feature_level = D3D_FEATURE_LEVEL_11_1;
                            const HRESULT game_device_hr =
                                D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0u, &game_feature_level, 1u,
                                                  D3D11_SDK_VERSION, game_device.GetAddressOf(), nullptr, nullptr);
                            NVSDK_NGX_Result game_init_result = NVSDK_NGX_Result_Fail;
                            NVSDK_NGX_Result game_shutdown_result = NVSDK_NGX_Result_Fail;
                            if (SUCCEEDED(game_device_hr) && rr.d3d11_init_project_id != nullptr && rr.d3d11_shutdown != nullptr) {
                              game_init_result = rr.d3d11_init_project_id(SORA2ND_NGX_PROJECT_ID, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "0.0",
                                                                          ngx_path.c_str(), game_device.Get(),
                                                                          NVSDK_NGX_Version_API, &ngx_common_info);
                              game_shutdown_result = rr.d3d11_shutdown();
                            }
                            ngx_actions_ok =
                                ngx_actions_ok && NVSDK_NGX_SUCCEED(game_init_result) && NVSDK_NGX_SUCCEED(game_shutdown_result);
                            std::printf("[ngx-coexist] INFO phase=%s action=game-d3d11-global-shutdown device_hr=0x%08lx "
                                        "init=0x%08x shutdown=0x%08x\n",
                                        phase_name, static_cast<unsigned long>(game_device_hr),
                                        static_cast<uint32_t>(game_init_result), static_cast<uint32_t>(game_shutdown_result));
                            break;
                          }
                          case NgxAction::RR_RECREATE_FEATURE: {
                            const NVSDK_NGX_Result recreate_result = rr_create_feature(&rr);
                            ngx_actions_ok = ngx_actions_ok && NVSDK_NGX_SUCCEED(recreate_result);
                            std::printf("[ngx-coexist] INFO phase=%s action=rr-recreate-feature result=0x%08x\n", phase_name,
                                        static_cast<uint32_t>(recreate_result));
                            break;
                          }
                        }
                      }
                    }
                    if (extent_cycle && enable_frame != UINT32_MAX && now - extent_step_start >= EXTENT_STEP_DURATION) {
                      const uint32_t step_frames = frame - extent_step_start_frame;
                      const double step_ratio =
                          (step_frames > 0u ? static_cast<double>(extent_step_presented) / step_frames : 0.0);
                      const bool step_ok = state_result == sl::Result::eOk && last_state.status == sl::DLSSGStatus::eOk
                                           && first_failure == sl::Result::eOk && step_ratio >= DLSSG_MIN_PRESENT_RATIO;
                      extent_steps_ok = extent_steps_ok && step_ok;
                      std::printf("[extent-cycle] STEP %s index=%u extent=%ux%u allocation=%ux%u real_frames=%u presented=%llu "
                                  "ratio=%.2f status=%u\n",
                                  (step_ok ? "OK" : "BROKEN"), extent_steps_completed, input_extent.width, input_extent.height,
                                  input_width, input_height, step_frames, static_cast<unsigned long long>(extent_step_presented),
                                  step_ratio, static_cast<uint32_t>(last_state.status));
                      extent_steps_completed += 1u;
                      // The next extent applies from the next frame's tags and constants; reset stays false.
                      const float next_scale = EXTENT_CYCLE_SCALES[extent_steps_completed % EXTENT_CYCLE_SCALES.size()];
                      input_extent.width = static_cast<uint32_t>(static_cast<float>(width) * next_scale);
                      input_extent.height = static_cast<uint32_t>(static_cast<float>(height) * next_scale);
                      constants.mvecScale = sl::float2(1.f / static_cast<float>(input_extent.width),
                                                       1.f / static_cast<float>(input_extent.height));
                      extent_step_presented = 0u;
                      extent_step_start_frame = frame;
                      extent_step_start = now;
                      last_poll = now;
                    }
                    break;
                  }
                }
              };
              std::printf("[dlssg] INFO slReflexSetOptions=%d base_fps_cap=%u frame_limit_us=%u extent_cycle=%d "
                          "input_allocation=%ux%u\n",
                          static_cast<int>(reflex_result), base_fps, reflex_options.frameLimitUs,
                          static_cast<int>(extent_cycle), input_width, input_height);
              run_layout("dlssg-present", windows, &presenter, dlssg_frame);
              const uint32_t frames_after_enable = (enable_frame == UINT32_MAX ? 0u : completed_frames - enable_frame - 1u);
              const double present_ratio =
                  (frames_after_enable > 0u ? static_cast<double>(presented_total) / frames_after_enable : 0.0);
              const bool extent_pass =
                  !extent_cycle || (extent_steps_completed >= 2u * EXTENT_CYCLE_SCALES.size() && extent_steps_ok);
              const bool pass = reflex_result == sl::Result::eOk && options_result == sl::Result::eOk
                                && state_result == sl::Result::eOk && last_state.status == sl::DLSSGStatus::eOk
                                && first_failure == sl::Result::eOk && present_ratio >= DLSSG_MIN_PRESENT_RATIO && extent_pass;
              std::printf("[dlssg] %s real_frames=%u presented=%llu ratio=%.2f generated_presents=%llu status=%u slDLSSGSetOptions=%d "
                          "first_failure=%s:%d frames_to_generate_max=%u base_fps_cap=%u extent_steps=%u extent_ok=%d\n",
                          (pass ? "PASS" : "FAIL"), frames_after_enable, static_cast<unsigned long long>(presented_total),
                          present_ratio, static_cast<unsigned long long>(generated_presents),
                          static_cast<uint32_t>(last_state.status), static_cast<int>(options_result), first_failure_call,
                          static_cast<int>(first_failure), last_state.numFramesToGenerateMax, base_fps, extent_steps_completed,
                          static_cast<int>(extent_steps_ok));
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
    if (ngx_coexist) {
      // Streamline is shut down by now: RR's NGX must still create a feature and shut down cleanly.
      std::printf("[ngx] BEGIN phase=after-slShutdown\n");
      const NVSDK_NGX_Result after_sl_result = rr_create_feature(&rr);
      std::printf("[ngx-coexist] INFO action=rr-recreate-after-slShutdown result=0x%08x\n",
                  static_cast<uint32_t>(after_sl_result));
      const NVSDK_NGX_Result final_shutdown_result = rr_shutdown(&rr, true, rr_final_shutdown1);
      std::printf("[ngx-coexist] INFO action=rr-final-shutdown1 result=0x%08x\n",
                  static_cast<uint32_t>(final_shutdown_result));
      const bool evaluate_ok = !rr_evaluate || (rr_evaluations > 0u && rr_evaluation_failures == 0u);
      const bool pass = phases_completed == NGX_PHASES.size() && phases_ok && ngx_actions_ok && evaluate_ok
                        && NVSDK_NGX_SUCCEED(after_sl_result) && NVSDK_NGX_SUCCEED(final_shutdown_result);
      std::printf("[ngx-coexist] %s order=%s phases=%zu/%zu phases_ok=%d actions_ok=%d rr_device=%s rr_shutdown1=%s "
                  "final_shutdown1=%d evaluations=%u evaluation_failures=%u first_evaluation_failure=0x%08x\n",
                  (pass ? "PASS" : "FAIL"), (rr_first ? "rr-first" : "sl-first"), phases_completed, NGX_PHASES.size(),
                  static_cast<int>(phases_ok), static_cast<int>(ngx_actions_ok), (rr_on_presenter ? "presenter" : "shared"),
                  (rr_runtime_shutdown1 ? "phase" : "never"), static_cast<int>(rr_final_shutdown1), rr_evaluations,
                  rr_evaluation_failures, static_cast<uint32_t>(rr_first_evaluation_failure));
    }
  }

  if (case_filter == "ngx-two-devices") {
    // Q10 control without Streamline: NGX contexts on two D3D12 devices in one process, the frame generation presenter's
    // (ID3D12DeviceFactory) and RR's (D3D12CreateDevice), each with a RayReconstruction feature. --ngx-identity same gives
    // both the game's project ID; different gives the presenter's the Streamline project ID, as slInit does.
    falcom_framegen::Presenter isolated_presenter;
    RrNgxSession isolated_session;
    RrNgxSession shared_session;
    HRESULT isolated_hr = falcom_framegen::CreatePresenterDevice(adapter.Get(), &isolated_presenter);
    if (SUCCEEDED(isolated_hr)) {
      isolated_session.device = isolated_presenter.device;
      isolated_hr = rr_create_objects(&isolated_session);
    }
    HRESULT shared_hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(shared_session.device.GetAddressOf()));
    if (SUCCEEDED(shared_hr)) {
      shared_hr = rr_create_objects(&shared_session);
    }
    const char* isolated_project_id = (ngx_same_identity ? SORA2ND_NGX_PROJECT_ID : falcom_framegen::STREAMLINE_PROJECT_ID);
    std::printf("[ngx-two-devices] INFO isolated_hr=0x%08lx shared_hr=0x%08lx identity=%s\n", static_cast<unsigned long>(isolated_hr),
                static_cast<unsigned long>(shared_hr), (ngx_same_identity ? "same" : "different"));
    rr_init(&isolated_session, "isolated-init", isolated_project_id);
    rr_init(&shared_session, "shared-init", SORA2ND_NGX_PROJECT_ID);
    std::printf("[ngx] BEGIN phase=isolated-recreate-with-both\n");
    const NVSDK_NGX_Result both_result = rr_create_feature(&isolated_session);
    std::printf("[ngx] BEGIN phase=shared-shutdown1\n");
    const NVSDK_NGX_Result shared_shutdown_result = rr_shutdown(&shared_session, true, true);
    std::printf("[ngx] BEGIN phase=isolated-recreate-after-shared-shutdown\n");
    const NVSDK_NGX_Result after_shutdown_result = rr_create_feature(&isolated_session);
    std::printf("[ngx] BEGIN phase=isolated-shutdown1\n");
    const NVSDK_NGX_Result isolated_shutdown_result = rr_shutdown(&isolated_session, true, true);
    const bool pass = ngx_actions_ok && NVSDK_NGX_SUCCEED(both_result) && NVSDK_NGX_SUCCEED(shared_shutdown_result)
                      && NVSDK_NGX_SUCCEED(after_shutdown_result) && NVSDK_NGX_SUCCEED(isolated_shutdown_result);
    std::printf("[ngx-two-devices] %s identity=%s both=0x%08x shared_shutdown1=0x%08x after_shutdown=0x%08x isolated_shutdown1=0x%08x\n",
                (pass ? "PASS" : "FAIL"), (ngx_same_identity ? "same" : "different"), static_cast<uint32_t>(both_result),
                static_cast<uint32_t>(shared_shutdown_result), static_cast<uint32_t>(after_shutdown_result),
                static_cast<uint32_t>(isolated_shutdown_result));
  }

  if (case_filter == "ngx-shutdown") {
    // Q10 Shutdown1 controls. M1c-v2 crashed in NVSDK_NGX_D3D12_Shutdown1 (_nvngx+0x46694) whenever another NGX client was
    // alive. solo: no other client. solo-keep-capability: same, capability parameters left alive. other-context: a second
    // D3D12 context with no feature. d3d11-alive: a game-style D3D11 NGX context (as the game's DLSS keeps for RR today).
    RrNgxSession shared_session;
    HRESULT shared_hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(shared_session.device.GetAddressOf()));
    if (SUCCEEDED(shared_hr)) {
      shared_hr = rr_create_objects(&shared_session);
    }
    std::printf("[ngx-shutdown] INFO variant=%s shared_hr=0x%08lx\n", ngx_shutdown_variant.c_str(), static_cast<unsigned long>(shared_hr));
    rr_init(&shared_session, "shared-init", SORA2ND_NGX_PROJECT_ID);
    falcom_framegen::Presenter isolated_presenter;
    RrNgxSession isolated_session;
    Microsoft::WRL::ComPtr<ID3D11Device> game_device;
    NVSDK_NGX_Result other_result = NVSDK_NGX_Result_Success;
    if (ngx_shutdown_variant == "other-context") {
      HRESULT isolated_hr = falcom_framegen::CreatePresenterDevice(adapter.Get(), &isolated_presenter);
      if (SUCCEEDED(isolated_hr)) {
        isolated_session.device = isolated_presenter.device;
        isolated_hr = rr_create_objects(&isolated_session);
      }
      std::printf("[ngx-shutdown] INFO isolated_hr=0x%08lx\n", static_cast<unsigned long>(isolated_hr));
      rr_init(&isolated_session, "isolated-init", falcom_framegen::STREAMLINE_PROJECT_ID);
      std::printf("[ngx] BEGIN phase=isolated-release\n");
      other_result = rr_shutdown(&isolated_session, true, false);
    } else if (ngx_shutdown_variant == "d3d11-alive") {
      const D3D_FEATURE_LEVEL game_feature_level = D3D_FEATURE_LEVEL_11_1;
      const HRESULT game_device_hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0u, &game_feature_level, 1u,
                                                       D3D11_SDK_VERSION, game_device.GetAddressOf(), nullptr, nullptr);
      other_result = NVSDK_NGX_Result_Fail;
      if (SUCCEEDED(game_device_hr) && shared_session.d3d11_init_project_id != nullptr) {
        std::printf("[ngx] CALL NVSDK_NGX_D3D11_Init_ProjectID\n");
        other_result = shared_session.d3d11_init_project_id(SORA2ND_NGX_PROJECT_ID, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "0.0", ngx_path.c_str(),
                                                            game_device.Get(), NVSDK_NGX_Version_API, &ngx_common_info);
      }
      std::printf("[ngx-shutdown] INFO d3d11_device_hr=0x%08lx d3d11_init=0x%08x\n", static_cast<unsigned long>(game_device_hr),
                  static_cast<uint32_t>(other_result));
    }
    std::printf("[ngx] BEGIN phase=shared-teardown\n");
    const NVSDK_NGX_Result shutdown_result = rr_shutdown(&shared_session, ngx_shutdown_variant != "solo-keep-capability", true);
    std::printf("[ngx] BEGIN phase=shared-reinit-after-shutdown1\n");
    rr_init(&shared_session, "shared-reinit", SORA2ND_NGX_PROJECT_ID);
    std::printf("[ngx] BEGIN phase=shared-final-teardown\n");
    const NVSDK_NGX_Result final_result = rr_shutdown(&shared_session, true, true);
    const bool pass = ngx_actions_ok && NVSDK_NGX_SUCCEED(other_result) && NVSDK_NGX_SUCCEED(shutdown_result)
                      && NVSDK_NGX_SUCCEED(final_result);
    std::printf("[ngx-shutdown] %s variant=%s other=0x%08x shutdown1=0x%08x final_shutdown1=0x%08x\n", (pass ? "PASS" : "FAIL"),
                ngx_shutdown_variant.c_str(), static_cast<uint32_t>(other_result), static_cast<uint32_t>(shutdown_result),
                static_cast<uint32_t>(final_result));
  }

  if (case_filter == "share-formats") {
    // M3: which formats the frame-generation inputs can share from D3D11 to the presenter device. Depth is converted to
    // R32_FLOAT (UAV + SRV), motion in R16G16_FLOAT, the HUD-less image in the typeless back-buffer format.
    constexpr std::array<std::pair<DXGI_FORMAT, UINT>, 10> SHARE_FORMATS = {{
        {DXGI_FORMAT_R24G8_TYPELESS, D3D11_BIND_SHADER_RESOURCE},
        {DXGI_FORMAT_R32_TYPELESS, D3D11_BIND_SHADER_RESOURCE},
        {DXGI_FORMAT_R32G8X24_TYPELESS, D3D11_BIND_SHADER_RESOURCE},
        {DXGI_FORMAT_R16_TYPELESS, D3D11_BIND_SHADER_RESOURCE},
        {DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE},
        {DXGI_FORMAT_R10G10B10A2_TYPELESS, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE},
        {DXGI_FORMAT_R16G16B16A16_TYPELESS, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE},
        {DXGI_FORMAT_B8G8R8A8_TYPELESS, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE},
        {DXGI_FORMAT_R8G8B8A8_TYPELESS, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE},
        {DXGI_FORMAT_R32_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS},
    }};
    const D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_1;
    Microsoft::WRL::ComPtr<ID3D11Device> device11;
    HRESULT share_hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0u, &feature_level, 1u, D3D11_SDK_VERSION,
                                         device11.GetAddressOf(), nullptr, nullptr);
    Microsoft::WRL::ComPtr<ID3D11Device5> device11_5;
    if (SUCCEEDED(share_hr)) {
      share_hr = device11.As(&device11_5);
    }
    falcom_framegen::Presenter presenter;
    if (SUCCEEDED(share_hr)) {
      share_hr = falcom_framegen::CreatePresenterDevice(adapter.Get(), &presenter);
    }
    if (FAILED(share_hr)) {
      std::printf("[share-formats] FAIL setup hr=0x%08lx %s\n", static_cast<unsigned long>(share_hr), presenter.failure.c_str());
    } else {
      bool all_shared = true;
      for (const auto& [share_format, bind_flags] : SHARE_FORMATS) {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        falcom_framegen::UniqueHandle handle;
        const HRESULT create_hr = falcom_framegen::CreateSharedTexture11(device11_5.Get(), 1280u, 720u, share_format, bind_flags,
                                                                         &texture, &handle);
        HRESULT open_hr = create_hr;
        Microsoft::WRL::ComPtr<ID3D12Resource> texture12;
        if (SUCCEEDED(create_hr)) {
          open_hr = presenter.device->OpenSharedHandle(handle.get(), IID_PPV_ARGS(texture12.GetAddressOf()));
        }
        all_shared = all_shared && SUCCEEDED(open_hr);
        std::printf("[share-formats] INFO format=%u bind=0x%x create_hr=0x%08lx open_hr=0x%08lx\n",
                    static_cast<uint32_t>(share_format), bind_flags, static_cast<unsigned long>(create_hr),
                    static_cast<unsigned long>(open_hr));
      }
      std::printf("[share-formats] %s\n", (all_shared ? "PASS" : "FAIL"));
    }
  }

  if (case_filter == "fsrfg") {
    // M5: FSR frame generation on the presenter device (configure + prepare every frame; the swapchain's generation
    // callback forwarded to ffxDispatch). --rr-alive keeps an RR NGX context alive on the shared device throughout;
    // --after-streamline first binds Streamline to the presenter device and replaces its queue (as the add-on does),
    // presents through Streamline's proxy swapchain, then runs FSR FG on the same queue and returns to Streamline.
    // Streamline is never shut down here and RR only releases its feature (Q10).
    const falcom_framegen::FfxRuntime ffx = falcom_framegen::LoadFfx(dll_directory, ffx_preload);
    std::printf("[fsrfg] INFO directory=%s prepare=%s rr_alive=%d after_streamline=%d base_fps_cap=%u\n",
                falcom_framegen::ToUtf8(ffx.directory.wstring()).c_str(), (ffx_prepare_legacy ? "legacy" : "v2"),
                static_cast<int>(rr_alive), static_cast<int>(after_streamline), base_fps);
    RrNgxSession rr;
    if (!ffx.failure.empty()) {
      std::printf("[fsrfg] FAIL %s\n", ffx.failure.c_str());
    } else {
      const LayoutWindows windows = create_layout_windows(layout);
      {
        falcom_framegen::Presenter presenter;
        HRESULT fsr_hr = falcom_framegen::CreatePresenterDevice(adapter.Get(), &presenter);
        if (SUCCEEDED(fsr_hr) && rr_alive) {
          HRESULT rr_hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(rr.device.GetAddressOf()));
          if (SUCCEEDED(rr_hr)) {
            rr_hr = rr_create_objects(&rr);
          }
          std::printf("[fsrfg] INFO rr_device_hr=0x%08lx\n", static_cast<unsigned long>(rr_hr));
          rr_init(&rr, "pre-fsrfg", SORA2ND_NGX_PROJECT_ID);
        }
        const uint32_t case_seconds = seconds;
        falcom_framegen::StreamlineRuntime streamline;
        Microsoft::WRL::ComPtr<ID3D12Device> streamline_device;
        Microsoft::WRL::ComPtr<IDXGIFactory2> streamline_factory;
        if (SUCCEEDED(fsr_hr) && after_streamline) {
          streamline = falcom_framegen::LoadStreamline(dll_directory, &OnStreamlineLog, sl::LogLevel::eDefault);
          sl::Result device_result = sl::Result::eErrorInvalidParameter;
          if (streamline.failure.empty()) {
            device_result = streamline.set_d3d_device(presenter.device.Get());
          }
          void* device_interface = presenter.device.Get();
          if (device_result == sl::Result::eOk && streamline.upgrade_interface(&device_interface) == sl::Result::eOk
              && device_interface != presenter.device.Get()) {
            streamline_device.Attach(static_cast<ID3D12Device*>(device_interface));
          }
          void* native_queue = nullptr;
          if (streamline_device != nullptr) {
            const D3D12_COMMAND_QUEUE_DESC queue_desc = {
                .Type = D3D12_COMMAND_LIST_TYPE_DIRECT,
                .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
                .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
                .NodeMask = 0u,
            };
            Microsoft::WRL::ComPtr<ID3D12CommandQueue> proxy_queue;
            if (SUCCEEDED(streamline_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(proxy_queue.GetAddressOf())))
                && streamline.get_native_interface(proxy_queue.Get(), &native_queue) != sl::Result::eOk) {
              native_queue = nullptr;
            }
          }
          if (native_queue != nullptr) {
            presenter.queue.Attach(static_cast<ID3D12CommandQueue*>(native_queue));
            void* factory_interface = factory.Get();
            if (streamline.upgrade_interface(&factory_interface) == sl::Result::eOk && factory_interface != factory.Get()) {
              streamline_factory.Attach(static_cast<IDXGIFactory2*>(factory_interface));
            }
          }
          std::printf("[fsrfg] INFO streamline failure='%s' slSetD3DDevice=%d device_proxy=%d queue=%d factory_proxy=%d\n",
                      streamline.failure.c_str(), static_cast<int>(device_result), static_cast<int>(streamline_device != nullptr),
                      static_cast<int>(native_queue != nullptr), static_cast<int>(streamline_factory != nullptr));
          if (streamline_factory == nullptr) {
            fsr_hr = E_NOINTERFACE;
          } else {
            fsr_hr = falcom_framegen::CreatePresenterSwapchain(streamline_factory.Get(), windows.presenter_hwnd, width, height,
                                                               format, color_space, &presenter);
            if (SUCCEEDED(fsr_hr)) {
              seconds = 2u;
              run_layout("fsrfg-streamline-before", windows, &presenter, no_frame_hook);
              seconds = case_seconds;
            }
            presenter.swapchain.Reset();
          }
        }
        if (FAILED(fsr_hr)) {
          std::printf("[fsrfg] FAIL setup hr=0x%08lx failure=%s\n", static_cast<unsigned long>(fsr_hr), presenter.failure.c_str());
        } else {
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
          ffxReturnCode_t ffx_result = ffx.create_context(&swapchain_context, &swapchain_create.header, nullptr);
          ffxContext frame_generation_context = nullptr;
          if (ffx_result == FFX_API_RETURN_OK) {
            presenter.swapchain.Attach(ffx_swapchain);
            fsr_hr = falcom_framegen::ApplyPresenterColorSpace(color_space, &presenter);
            ffxCreateContextDescFrameGenerationVersion frame_generation_version = {
                .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION, .pNext = nullptr},
                .version = FFX_FRAMEGENERATION_VERSION,
            };
            ffxCreateBackendDX12Desc backend = {
                .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12, .pNext = &frame_generation_version.header},
                .device = presenter.device.Get(),
            };
            // The probe's depth is all zero with inverted depth (the far plane), as in the dlssg case.
            ffxCreateContextDescFrameGeneration frame_generation_create = {
                .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, .pNext = &backend.header},
                .flags = static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED)
                         | (hdr10 ? static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE) : 0u),
                .displaySize = {.width = width, .height = height},
                .maxRenderSize = {.width = width, .height = height},
                .backBufferFormat = ffxApiGetSurfaceFormatDX12(format),
            };
            ffx_result = ffx.create_context(&frame_generation_context, &frame_generation_create.header, nullptr);
          }
          std::printf("[fsrfg] INFO swapchain_context/frame_generation_context result=%u color_space_hr=0x%08lx\n", ffx_result,
                      static_cast<unsigned long>(fsr_hr));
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
          // Zero-filled committed inputs at half the display size: R32_FLOAT depth (the format the add-on shares, M4a)
          // and R16G16_FLOAT motion.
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
          if (SUCCEEDED(fsr_hr) && ffx_result == FFX_API_RETURN_OK) {
            fsr_hr = create_input(DXGI_FORMAT_R32_FLOAT, &depth);
          }
          if (SUCCEEDED(fsr_hr) && ffx_result == FFX_API_RETURN_OK) {
            fsr_hr = create_input(DXGI_FORMAT_R16G16_FLOAT, &motion);
          }
          // The prepare dispatch is recorded on its own list and executed on the presenter queue before the present.
          Microsoft::WRL::ComPtr<ID3D12CommandAllocator> prepare_allocator;
          Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> prepare_list;
          Microsoft::WRL::ComPtr<ID3D12Fence> prepare_fence;
          const falcom_framegen::UniqueHandle prepare_event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
          uint64_t prepare_fence_value = 0u;
          if (SUCCEEDED(fsr_hr) && ffx_result == FFX_API_RETURN_OK) {
            fsr_hr = presenter.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                              IID_PPV_ARGS(prepare_allocator.GetAddressOf()));
          }
          if (SUCCEEDED(fsr_hr) && ffx_result == FFX_API_RETURN_OK) {
            fsr_hr = presenter.device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, prepare_allocator.Get(), nullptr,
                                                         IID_PPV_ARGS(prepare_list.GetAddressOf()));
          }
          if (SUCCEEDED(fsr_hr) && ffx_result == FFX_API_RETURN_OK) {
            fsr_hr = prepare_list->Close();
          }
          if (SUCCEEDED(fsr_hr) && ffx_result == FFX_API_RETURN_OK) {
            fsr_hr = presenter.device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(prepare_fence.GetAddressOf()));
          }
          if (FAILED(fsr_hr) || ffx_result != FFX_API_RETURN_OK) {
            std::printf("[fsrfg] FAIL fsr setup hr=0x%08lx ffx=%u failure=%s\n", static_cast<unsigned long>(fsr_hr), ffx_result,
                        presenter.failure.c_str());
          } else {
            FsrDispatchCounter counter;
            counter.dispatch = ffx.dispatch;
            counter.context = &frame_generation_context;
            ffxReturnCode_t first_configure_failure = FFX_API_RETURN_OK;
            ffxReturnCode_t first_prepare_failure = FFX_API_RETURN_OK;
            uint32_t enabled_frames = 0u;
            const auto frame_period = std::chrono::microseconds((base_fps == 0u ? 0u : 1000000u / base_fps));
            auto next_frame_start = std::chrono::steady_clock::now();
            const auto fsr_frame = [&](uint32_t frame, FrameStage stage) {
              if (stage == FrameStage::BEFORE_RENDER) {
                // FFX has no Reflex limiter: the real frame rate is capped here so generated frames fit between real ones.
                if (base_fps != 0u) {
                  std::this_thread::sleep_until(next_frame_start);
                  next_frame_start += frame_period;
                }
                return;
              }
              if (stage != FrameStage::BEFORE_PRESENT) return;
              const bool enabled = frame + 1u >= FSRFG_WARMUP_FRAMES;
              if (enabled) {
                enabled_frames += 1u;
              }
              ffxConfigureDescFrameGeneration configure = {
                  .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION, .pNext = nullptr},
                  .swapChain = presenter.swapchain.Get(),
                  .presentCallback = nullptr,
                  .presentCallbackUserContext = nullptr,
                  .frameGenerationCallback = [](ffxDispatchDescFrameGeneration* params, void* user_context) -> ffxReturnCode_t {
                    auto* dispatch_counter = static_cast<FsrDispatchCounter*>(user_context);
                    const ffxReturnCode_t dispatch_result = dispatch_counter->dispatch(dispatch_counter->context, &params->header);
                    if (dispatch_result == FFX_API_RETURN_OK) {
                      dispatch_counter->dispatched.fetch_add(1u, std::memory_order_relaxed);
                    } else {
                      uint32_t expected = FFX_API_RETURN_OK;
                      dispatch_counter->first_failure.compare_exchange_strong(expected, dispatch_result);
                      dispatch_counter->failed.fetch_add(1u, std::memory_order_relaxed);
                    }
                    return dispatch_result;
                  },
                  .frameGenerationCallbackUserContext = &counter,
                  .frameGenerationEnabled = enabled,
                  .allowAsyncWorkloads = false,
                  .HUDLessColor = ffxApiGetResourceDX12(presenter.shared_texture.Get(), FFX_API_RESOURCE_STATE_COMMON),
                  .flags = 0u,
                  .onlyPresentGenerated = false,
                  .generationRect = {.left = 0, .top = 0, .width = static_cast<int32_t>(width), .height = static_cast<int32_t>(height)},
                  .frameID = frame,
              };
              const ffxReturnCode_t configure_result = ffx.configure(&frame_generation_context, &configure.header);
              if (configure_result != FFX_API_RETURN_OK && first_configure_failure == FFX_API_RETURN_OK) {
                first_configure_failure = configure_result;
              }
              if (prepare_fence->GetCompletedValue() < prepare_fence_value) {
                prepare_fence->SetEventOnCompletion(prepare_fence_value, prepare_event.get());
                WaitForSingleObject(prepare_event.get(), INFINITE);
              }
              prepare_allocator->Reset();
              prepare_list->Reset(prepare_allocator.Get(), nullptr);
              ffxReturnCode_t prepare_result = FFX_API_RETURN_OK;
              if (ffx_prepare_legacy) {
#pragma FFX_PRAGMA_WARNING_PUSH
#pragma FFX_PRAGMA_WARNING_DISABLE_DEPRECATIONS
                ffxDispatchDescFrameGenerationPrepareCameraInfo camera_info = {
                    .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_CAMERAINFO, .pNext = nullptr},
                    .cameraPosition = {0.f, 0.f, 0.f},
                    .cameraUp = {0.f, 1.f, 0.f},
                    .cameraRight = {1.f, 0.f, 0.f},
                    .cameraForward = {0.f, 0.f, 1.f},
                };
                ffxDispatchDescFrameGenerationPrepare prepare = {
                    .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE, .pNext = &camera_info.header},
                    .frameID = frame,
                    .flags = 0u,
                    .commandList = prepare_list.Get(),
                    .renderSize = {.width = render_width, .height = render_height},
                    .jitterOffset = {.x = 0.f, .y = 0.f},
                    .motionVectorScale = {.x = 1.f, .y = 1.f},
                    .frameTimeDelta = (base_fps == 0u ? 1.f : 1000.f / static_cast<float>(base_fps)),
                    .unused_reset = false,
                    .cameraNear = 0.1f,
                    .cameraFar = 1000.f,
                    .cameraFovAngleVertical = 1.0471976f,
                    .viewSpaceToMetersFactor = 1.f,
                    .depth = ffxApiGetResourceDX12(depth.Get(), FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ),
                    .motionVectors = ffxApiGetResourceDX12(motion.Get(), FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ),
                };
                prepare_result = ffx.dispatch(&frame_generation_context, &prepare.header);
#pragma FFX_PRAGMA_WARNING_POP
              } else {
                ffxDispatchDescFrameGenerationPrepareV2 prepare = {
                    .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2, .pNext = nullptr},
                    .frameID = frame,
                    .flags = 0u,
                    .commandList = prepare_list.Get(),
                    .renderSize = {.width = render_width, .height = render_height},
                    .jitterOffset = {.x = 0.f, .y = 0.f},
                    .motionVectorScale = {.x = 1.f, .y = 1.f},
                    .frameTimeDelta = (base_fps == 0u ? 1.f : 1000.f / static_cast<float>(base_fps)),
                    .reset = frame + 1u == FSRFG_WARMUP_FRAMES,
                    .cameraNear = 0.1f,
                    .cameraFar = 1000.f,
                    .cameraFovAngleVertical = 1.0471976f,
                    .viewSpaceToMetersFactor = 1.f,
                    .depth = ffxApiGetResourceDX12(depth.Get(), FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ),
                    .motionVectors = ffxApiGetResourceDX12(motion.Get(), FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ),
                    .cameraPosition = {0.f, 0.f, 0.f},
                    .cameraUp = {0.f, 1.f, 0.f},
                    .cameraRight = {1.f, 0.f, 0.f},
                    .cameraForward = {0.f, 0.f, 1.f},
                };
                prepare_result = ffx.dispatch(&frame_generation_context, &prepare.header);
              }
              if (prepare_result != FFX_API_RETURN_OK && first_prepare_failure == FFX_API_RETURN_OK) {
                first_prepare_failure = prepare_result;
              }
              prepare_list->Close();
              std::array<ID3D12CommandList*, 1> prepare_lists = {prepare_list.Get()};
              presenter.queue->ExecuteCommandLists(static_cast<UINT>(prepare_lists.size()), prepare_lists.data());
              prepare_fence_value += 1u;
              presenter.queue->Signal(prepare_fence.Get(), prepare_fence_value);
            };
            run_layout("fsrfg-present", windows, &presenter, fsr_frame);
            const uint64_t dispatched = counter.dispatched.load();
            const double dispatch_ratio = (enabled_frames > 0u ? static_cast<double>(dispatched) / enabled_frames : 0.0);
            const bool pass = first_configure_failure == FFX_API_RETURN_OK && first_prepare_failure == FFX_API_RETURN_OK
                              && counter.failed.load() == 0u && dispatch_ratio >= FSRFG_MIN_DISPATCH_RATIO;
            std::printf("[fsrfg] %s enabled_frames=%u dispatched=%llu ratio=%.2f callback_failures=%llu first_callback_failure=%u "
                        "first_configure_failure=%u first_prepare_failure=%u prepare=%s hdr10=%d\n",
                        (pass ? "PASS" : "FAIL"), enabled_frames, static_cast<unsigned long long>(dispatched), dispatch_ratio,
                        static_cast<unsigned long long>(counter.failed.load()), counter.first_failure.load(),
                        first_configure_failure, first_prepare_failure, (ffx_prepare_legacy ? "legacy" : "v2"),
                        static_cast<int>(hdr10));
          }
          // Teardown: FG off, FG context, wait for the swapchain's queued presents, swapchain context, then the swapchain.
          falcom_framegen::WaitPresenterIdle(&presenter);
          if (frame_generation_context != nullptr) {
            ffxConfigureDescFrameGeneration disable = {
                .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION, .pNext = nullptr},
                .swapChain = presenter.swapchain.Get(),
                .frameGenerationEnabled = false,
            };
            ffx.configure(&frame_generation_context, &disable.header);
            ffx.destroy_context(&frame_generation_context, nullptr);
          }
          if (swapchain_context != nullptr) {
            ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait_for_presents = {
                .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12, .pNext = nullptr},
            };
            ffx.dispatch(&swapchain_context, &wait_for_presents.header);
            ffx.destroy_context(&swapchain_context, nullptr);
          }
          presenter.swapchain.Reset();
          if (streamline_factory != nullptr) {
            // Back to Streamline on the same device and queue, as the add-on does when the mode returns to DLSS-G.
            const HRESULT return_hr = falcom_framegen::CreatePresenterSwapchain(streamline_factory.Get(), windows.presenter_hwnd,
                                                                                width, height, format, color_space, &presenter);
            std::printf("[fsrfg] INFO return to streamline swapchain hr=0x%08lx\n", static_cast<unsigned long>(return_hr));
            if (SUCCEEDED(return_hr)) {
              seconds = 2u;
              run_layout("fsrfg-streamline-after", windows, &presenter, no_frame_hook);
              seconds = case_seconds;
            }
            presenter.swapchain.Reset();
            std::printf("[fsrfg] INFO slShutdown skipped (Q10)\n");
          }
        }
        if (rr_alive) {
          const NVSDK_NGX_Result rr_release = rr_shutdown(&rr, true, false);
          std::printf("[fsrfg] INFO rr release-only teardown result=0x%08x\n", static_cast<uint32_t>(rr_release));
        }
      }
      destroy_layout_windows(windows);
    }
  }
  return 0;
}
