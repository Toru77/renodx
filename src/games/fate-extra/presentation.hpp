#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <dxgi.h>

#include <array>
#include <cstdint>
#include <exception>
#include <mutex>

#include <include/reshade.hpp>
#include <source/dxgi/dxgi_factory.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./streamline.hpp"

namespace fate_extra::presentation {

using CreateCommandQueue = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**);
using CreateSwapChain = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);

struct State {
  reshade::api::device* device = nullptr;
  ID3D12Device* native_device = nullptr;
  CreateCommandQueue create_command_queue = nullptr;
  CreateSwapChain create_swap_chain = nullptr;
  bool installed = false;
  std::mutex mutex;
};
inline State state;

inline HRESULT STDMETHODCALLTYPE HookCreateCommandQueue(
    ID3D12Device* self, const D3D12_COMMAND_QUEUE_DESC* desc, REFIID iid, void** queue) {
  static thread_local bool inside = false;
  if (inside || self != state.native_device) {
    return state.create_command_queue(self, desc, iid, queue);
  }
  std::lock_guard lock(state.mutex);
  if (streamline::state.proxy_device == nullptr) {
    uint32_t vendor = 0u;
    if (state.device->get_property(reshade::api::device_properties::vendor_id, &vendor)
        && vendor == 0x10deu) {
      streamline::Initialize(state.device);
    }
  }
  if (streamline::state.proxy_device == nullptr) {
    return state.create_command_queue(self, desc, iid, queue);
  }
  inside = true;
  const HRESULT result = streamline::state.proxy_device->CreateCommandQueue(desc, iid, queue);
  inside = false;
  if (SUCCEEDED(result) && queue != nullptr && *queue != nullptr) {
    void* native = nullptr;
    if (streamline::state.api.GetNativeInterface(*queue, &native) == sl::Result::eOk && native != nullptr) {
      if (native != *queue) {
        static_cast<IUnknown*>(*queue)->Release();
        *queue = native;
      } else {
        static_cast<IUnknown*>(native)->Release();
      }
      return result;
    }
    static_cast<IUnknown*>(*queue)->Release();
    *queue = nullptr;
    return state.create_command_queue(self, desc, iid, queue);
  }
  return result;
}

inline HRESULT STDMETHODCALLTYPE HookCreateSwapChain(
    IDXGIFactory* self, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** swapchain) {
  static thread_local bool inside = false;
  if (inside || streamline::state.proxy_device == nullptr) {
    return state.create_swap_chain(self, device, desc, swapchain);
  }
  bool matches = false;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Device* queue_device = nullptr;
  if (device != nullptr && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&queue))) && queue != nullptr
      && SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&queue_device))) && queue_device != nullptr) {
    void* native = queue_device;
    if (streamline::state.api.GetNativeInterface(queue_device, &native) == sl::Result::eOk) {
      matches = native == state.native_device;
      if (native != nullptr) {
        static_cast<IUnknown*>(native)->Release();
      }
    }
  }
  if (queue_device != nullptr) queue_device->Release();
  if (queue != nullptr) queue->Release();
  if (!matches) {
    static bool logged_mismatch = false;
    if (!logged_mismatch) {
      logged_mismatch = true;
      renodx::utils::log::i("fate-extra presentation: swapchain device is not the hooked device.");
    }
    return state.create_swap_chain(self, device, desc, swapchain);
  }
  void* upgraded = self;
  const sl::Result upgrade_result = streamline::state.api.upgrade_interface(&upgraded);
  if (upgrade_result != sl::Result::eOk || upgraded == nullptr || upgraded == self) {
    static bool logged_upgrade_failure = false;
    if (!logged_upgrade_failure) {
      logged_upgrade_failure = true;
      renodx::utils::log::i("fate-extra presentation: swapchain factory upgrade failed (",
                            static_cast<uint32_t>(upgrade_result), ").");
    }
    return state.create_swap_chain(self, device, desc, swapchain);
  }
  inside = true;
  const HRESULT result = static_cast<IDXGIFactory*>(upgraded)->CreateSwapChain(device, desc, swapchain);
  inside = false;
  static_cast<IDXGIFactory*>(upgraded)->Release();
  if (FAILED(result)) {
    renodx::utils::log::i("fate-extra presentation: swapchain creation through Streamline failed (",
                          static_cast<uint32_t>(result), ").");
  } else {
    renodx::utils::log::i("fate-extra presentation: swapchain created through Streamline.");
  }
  return result;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;
  auto* native_device = reinterpret_cast<ID3D12Device*>(device->get_native());
  if (native_device == nullptr) {
    renodx::utils::log::e("fate-extra presentation: native D3D12 device is unavailable.");
    return;
  }
  HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
  auto create_factory = dxgi == nullptr
                            ? nullptr
                            : reinterpret_cast<decltype(&CreateDXGIFactory1)>(GetProcAddress(dxgi, "CreateDXGIFactory1"));
  if (create_factory == nullptr) {
    renodx::utils::log::e("fate-extra presentation: CreateDXGIFactory1 is unavailable.");
    return;
  }
  IDXGIFactory* factory = nullptr;
  if (FAILED(create_factory(IID_PPV_ARGS(&factory))) || factory == nullptr) {
    renodx::utils::log::e("fate-extra presentation: CreateDXGIFactory1 failed.");
    return;
  }
  IDXGIFactory* native_factory = factory;
  DXGIFactory* reshade_factory = nullptr;
  UINT size = sizeof(reshade_factory);
  if (SUCCEEDED(factory->GetPrivateData(__uuidof(DXGIFactory), &size, &reshade_factory))
      && size == sizeof(reshade_factory) && reshade_factory != nullptr && reshade_factory->_orig != nullptr) {
    native_factory = reshade_factory->_orig;
  }
  state.device = device;
  state.native_device = native_device;
  state.create_command_queue = reinterpret_cast<CreateCommandQueue>((*reinterpret_cast<void***>(native_device))[8]);
  state.create_swap_chain = reinterpret_cast<CreateSwapChain>((*reinterpret_cast<void***>(native_factory))[10]);
  factory->Release();
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.create_command_queue, &HookCreateCommandQueue),
        renodx::utils::detour::Function(&state.create_swap_chain, &HookCreateSwapChain),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.create_command_queue = nullptr;
    state.create_swap_chain = nullptr;
    state.native_device = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra presentation: hook installation failed: ", error.what());
    return;
  }
  renodx::utils::log::i("fate-extra presentation: hooks installed.");
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (state.device != device) return;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.create_command_queue, &HookCreateCommandQueue),
        renodx::utils::detour::Function(&state.create_swap_chain, &HookCreateSwapChain),
    };
    renodx::utils::detour::Uninstall(hooks);
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra presentation: hook removal failed: ", error.what());
  }
  state.create_command_queue = nullptr;
  state.create_swap_chain = nullptr;
  state.native_device = nullptr;
  state.device = nullptr;
  state.installed = false;
  renodx::utils::log::i("fate-extra presentation: hooks removed.");
}

}  // namespace fate_extra::presentation
