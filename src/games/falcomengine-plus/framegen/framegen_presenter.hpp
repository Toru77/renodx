#pragma once

// Frame generation presenter core: the D3D12 device, queue and swapchain that real (and later generated) frames are
// presented through, fed from the D3D11 game frame by a shared NT-handle texture and a shared fence (the same handoff
// RR uses, rr_interop.hpp).

#include <Windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <utility>

namespace falcom_framegen {

inline constexpr uint32_t PRESENT_BUFFER_COUNT = 3u;
// CLSID_D3D12DeviceFactory from d3d12.h, spelled out so neither dxguid.lib nor INITGUID is needed (as rt12_probe.hpp
// does for the SDK configuration CLSID).
inline constexpr GUID D3D12_DEVICE_FACTORY_CLSID = {0x114863bf, 0xc386, 0x4aee, {0xb3, 0x9d, 0x8f, 0x0b, 0xbb, 0x06, 0x29, 0x55}};

struct HandleCloser {
  void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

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
  // M13: timestamps around the copy in PresentSharedFrame, one pair per back buffer, read once that back buffer's
  // allocator wait has passed (so never a wait of their own).
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> timestamp_heap;
  Microsoft::WRL::ComPtr<ID3D12Resource> timestamp_readback;
  const uint64_t* timestamp_values = nullptr;
  std::array<bool, PRESENT_BUFFER_COUNT> timestamps_written = {};
  bool timestamps_failed = false;
  float copy_ms = 0.f;
  std::string failure;
};

// D3D12CreateDevice returns one shared device per adapter, so RR (rr_d3d12.hpp) and rt12 (rt12_backend.hpp) already
// share one native device. The frame generation device comes from ID3D12DeviceFactory with the singleton disabled, so
// NGX and Streamline state on it is separate from RR's, and RR's NVSDK_NGX_D3D12_Shutdown1 cannot reach it (Q10).
inline HRESULT CreatePresenterDevice(IDXGIAdapter* adapter, Presenter* presenter) {
  const auto fail = [presenter](const char* step, HRESULT hr) {
    presenter->failure = std::format("{} hr=0x{:08x}", step, static_cast<uint32_t>(hr));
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

// Flip-model description in the game's back-buffer size and format. Tearing is requested when the system supports it,
// so a sync interval of 0 presents unthrottled; pacing belongs to the frame generation swapchain (Q11).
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

// Mirrors the game swapchain's color space (SDR or HDR10) at creation and whenever it changes.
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
    presenter->failure = std::format("color space {} hr=0x{:08x}", static_cast<uint32_t>(color_space), static_cast<uint32_t>(hr));
  }
  return hr;
}

// factory is the native DXGI factory, or a Streamline proxy of it when DLSS-G owns the swapchain.
inline HRESULT CreatePresenterSwapchain(IDXGIFactory2* factory, HWND hwnd, uint32_t width, uint32_t height, DXGI_FORMAT format,
                                        DXGI_COLOR_SPACE_TYPE color_space, Presenter* presenter) {
  const DXGI_SWAP_CHAIN_DESC1 desc = PresenterSwapchainDesc(factory, width, height, format, presenter);
  Microsoft::WRL::ComPtr<IDXGISwapChain1> swapchain1;
  HRESULT hr = factory->CreateSwapChainForHwnd(presenter->queue.Get(), hwnd, &desc, nullptr, nullptr, swapchain1.GetAddressOf());
  if (SUCCEEDED(hr)) {
    hr = swapchain1.As(&presenter->swapchain);
  }
  if (FAILED(hr)) {
    presenter->failure = std::format("CreateSwapChainForHwnd hr=0x{:08x}", static_cast<uint32_t>(hr));
    return hr;
  }
  return ApplyPresenterColorSpace(color_space, presenter);
}

// D3D11 side of the handoff: the texture the final frame is copied into and the fence signalled after the copy, both
// shared through NT handles that OpenSharedFrame opens on the presenter device.
// A D3D11 texture shared through an NT handle, for the presenter device to open.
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
    presenter->failure = std::format("OpenSharedHandle texture hr=0x{:08x}", static_cast<uint32_t>(hr));
    return hr;
  }
  hr = presenter->device->OpenSharedHandle(fence_handle, IID_PPV_ARGS(presenter->shared_fence.ReleaseAndGetAddressOf()));
  if (FAILED(hr)) {
    presenter->failure = std::format("OpenSharedHandle fence hr=0x{:08x}", static_cast<uint32_t>(hr));
  }
  return hr;
}

// Copies source (a texture shared from D3D11, normally the frame) into the current back buffer and presents it. The GPU
// waits for the D3D11 side's signal of shared_fence_value. The shared texture stays in COMMON and is promoted to
// COPY_SOURCE implicitly. Returns the Present status (success codes such as DXGI_STATUS_OCCLUDED included) or the first
// failure. first_list (optional, FSR's prepare) goes out in the same ExecuteCommandLists, ahead of the copy and after the
// wait for the D3D11 signal.
inline HRESULT PresentSharedFrame(ID3D12Resource* source, uint64_t shared_fence_value, UINT sync_interval,
                                  ID3D12CommandList* first_list, Presenter* presenter) {
  const UINT back_buffer_index = presenter->swapchain->GetCurrentBackBufferIndex();
  // The allocator of this back buffer may still be in use by a frame the GPU has not finished.
  if (presenter->frame_fence->GetCompletedValue() < presenter->allocator_fence_values[back_buffer_index]) {
    const HRESULT wait_hr = presenter->frame_fence->SetEventOnCompletion(presenter->allocator_fence_values[back_buffer_index],
                                                                         presenter->frame_event.get());
    if (FAILED(wait_hr)) return wait_hr;
    WaitForSingleObject(presenter->frame_event.get(), INFINITE);
  }
  if (presenter->timestamp_heap == nullptr && !presenter->timestamps_failed) {
    const D3D12_QUERY_HEAP_DESC heap_desc = {.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = PRESENT_BUFFER_COUNT * 2u, .NodeMask = 0u};
    const D3D12_HEAP_PROPERTIES readback_heap = {.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC readback_desc = {
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Alignment = 0u,
        .Width = PRESENT_BUFFER_COUNT * 2u * sizeof(uint64_t),
        .Height = 1u,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = DXGI_FORMAT_UNKNOWN,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
        .Flags = D3D12_RESOURCE_FLAG_NONE,
    };
    void* mapped = nullptr;
    const bool created =
        SUCCEEDED(presenter->device->CreateQueryHeap(&heap_desc, IID_PPV_ARGS(presenter->timestamp_heap.GetAddressOf())))
        && SUCCEEDED(presenter->device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                                                D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                                IID_PPV_ARGS(presenter->timestamp_readback.GetAddressOf())))
        && SUCCEEDED(presenter->timestamp_readback->Map(0u, nullptr, &mapped));
    presenter->timestamps_failed = !created;
    presenter->timestamp_values = (created ? static_cast<const uint64_t*>(mapped) : nullptr);
  }
  // This back buffer's previous frame has finished (the allocator wait above), so its timestamps are final.
  if (presenter->timestamp_values != nullptr && presenter->timestamps_written[back_buffer_index]) {
    uint64_t frequency = 0u;
    if (SUCCEEDED(presenter->queue->GetTimestampFrequency(&frequency)) && frequency != 0u) {
      const uint64_t* const pair = presenter->timestamp_values + (static_cast<size_t>(back_buffer_index) * 2u);
      const auto copy_ms = static_cast<float>(static_cast<double>(pair[1] - pair[0]) * 1000.0 / static_cast<double>(frequency));
      presenter->copy_ms += 0.1f * (copy_ms - presenter->copy_ms);
    }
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
  if (presenter->timestamp_heap != nullptr) {
    presenter->command_list->EndQuery(presenter->timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, back_buffer_index * 2u);
  }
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
  if (presenter->timestamp_heap != nullptr) {
    presenter->command_list->EndQuery(presenter->timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, back_buffer_index * 2u + 1u);
    presenter->command_list->ResolveQueryData(presenter->timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, back_buffer_index * 2u,
                                              2u, presenter->timestamp_readback.Get(),
                                              static_cast<uint64_t>(back_buffer_index) * 2u * sizeof(uint64_t));
    presenter->timestamps_written[back_buffer_index] = true;
  }
  hr = presenter->command_list->Close();
  if (FAILED(hr)) return hr;
  hr = presenter->queue->Wait(presenter->shared_fence.Get(), shared_fence_value);
  if (FAILED(hr)) return hr;
  const std::array<ID3D12CommandList*, 2> command_lists = {first_list, presenter->command_list.Get()};
  const UINT first_index = (first_list != nullptr ? 0u : 1u);
  presenter->queue->ExecuteCommandLists(static_cast<UINT>(command_lists.size()) - first_index,
                                        command_lists.data() + first_index);
  const UINT present_flags = ((sync_interval == 0u && presenter->allow_tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u);
  hr = presenter->swapchain->Present(sync_interval, present_flags);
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

}  // namespace falcom_framegen
