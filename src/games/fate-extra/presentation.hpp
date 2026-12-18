#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <dxgi.h>

#include <array>
#include <cstdint>
#include <exception>
#include <mutex>
#include <unordered_map>

#include <include/reshade.hpp>
#include <source/dxgi/dxgi_factory.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./amd-fsr/framegeneration/include/ffx_framegeneration.h"
#include "./amd-fsr/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h"
#include "./options.hpp"
#include "./streamline.hpp"
#include "./upscaling/fsr.hpp"

namespace fate_extra::presentation {

using CreateCommandQueue = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**);
using CreateSwapChain = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using CreateRenderTargetView = void(STDMETHODCALLTYPE*)(
    ID3D12Device*, ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
using CopyDescriptorsSimple = void(STDMETHODCALLTYPE*)(
    ID3D12Device*, UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE,
    D3D12_DESCRIPTOR_HEAP_TYPE);

struct State {
  reshade::api::device* device = nullptr;
  ID3D12Device* native_device = nullptr;
  ffxContext ffx_swapchain_context = nullptr;
  IDXGISwapChain4* ffx_swapchain = nullptr;
  CreateCommandQueue create_command_queue = nullptr;
  CreateSwapChain create_swap_chain = nullptr;
  CreateRenderTargetView create_render_target_view = nullptr;
  CopyDescriptorsSimple copy_descriptors_simple = nullptr;
  UINT rtv_descriptor_increment = 0u;
  std::unordered_map<SIZE_T, ID3D12Resource*> render_target_resources;
  bool installed = false;
  std::mutex mutex;
  std::mutex descriptor_mutex;
};
inline State state;

inline void STDMETHODCALLTYPE HookCreateRenderTargetView(
    ID3D12Device* self,
    ID3D12Resource* resource,
    const D3D12_RENDER_TARGET_VIEW_DESC* desc,
    D3D12_CPU_DESCRIPTOR_HANDLE dest) {
  state.create_render_target_view(self, resource, desc, dest);
  const std::lock_guard lock(state.descriptor_mutex);
  state.render_target_resources[dest.ptr] = resource;
}

inline void STDMETHODCALLTYPE HookCopyDescriptorsSimple(
    ID3D12Device* self,
    UINT count,
    D3D12_CPU_DESCRIPTOR_HANDLE dest,
    D3D12_CPU_DESCRIPTOR_HANDLE src,
    D3D12_DESCRIPTOR_HEAP_TYPE type) {
  state.copy_descriptors_simple(self, count, dest, src, type);
  if (type != D3D12_DESCRIPTOR_HEAP_TYPE_RTV) return;
  const std::lock_guard lock(state.descriptor_mutex);
  for (UINT i = 0u; i < count; ++i) {
    const SIZE_T offset = static_cast<SIZE_T>(i) * state.rtv_descriptor_increment;
    const auto source = state.render_target_resources.find(src.ptr + offset);
    if (source == state.render_target_resources.end()) continue;
    state.render_target_resources[dest.ptr + offset] = source->second;
  }
}

inline ID3D12Resource* ResolveRenderTargetDescriptor(SIZE_T ptr) {
  const std::lock_guard lock(state.descriptor_mutex);
  const auto resource = state.render_target_resources.find(ptr);
  return (resource == state.render_target_resources.end() ? nullptr : resource->second);
}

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
  if (inside) {
    return state.create_swap_chain(self, device, desc, swapchain);
  }
  bool matches = false;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Device* queue_device = nullptr;
  if (device != nullptr && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&queue))) && queue != nullptr
      && SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&queue_device))) && queue_device != nullptr) {
    if (streamline::state.proxy_device != nullptr) {
      void* native = queue_device;
      if (streamline::state.api.GetNativeInterface(queue_device, &native) == sl::Result::eOk) {
        matches = native == state.native_device;
        if (native != nullptr) {
          static_cast<IUnknown*>(native)->Release();
        }
      }
    } else {
      matches = queue_device == state.native_device;
    }
  }
  if (queue_device != nullptr) queue_device->Release();
  if (!matches) {
    if (queue != nullptr) queue->Release();
    static bool logged_mismatch = false;
    if (!logged_mismatch) {
      logged_mismatch = true;
      renodx::utils::log::w("fate-extra presentation: swapchain device is not the hooked device.");
    }
    return state.create_swap_chain(self, device, desc, swapchain);
  }
  if (options::startup_frame_generation == static_cast<float>(options::FrameGeneration::FSR)
      && upscaling::fsr::Load()) {
    if (state.ffx_swapchain_context != nullptr) {
      ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait_for_presents = {
          .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12,
                     .pNext = nullptr},
      };
      upscaling::fsr::state.dispatch(&state.ffx_swapchain_context, &wait_for_presents.header);
      upscaling::fsr::state.destroy(&state.ffx_swapchain_context, nullptr);
      state.ffx_swapchain_context = nullptr;
      state.ffx_swapchain = nullptr;
    }
    ffxCreateContextDescFrameGenerationSwapChainVersionDX12 swapchain_version = {
        .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12, .pNext = nullptr},
        .version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION,
    };
    ffxCreateContextDescFrameGenerationSwapChainNewDX12 swapchain_new = {
        .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_NEW_DX12,
                   .pNext = &swapchain_version.header},
        .swapchain = &state.ffx_swapchain,
        .desc = desc,
        .dxgiFactory = nullptr,
        .gameQueue = queue,
    };
    const auto try_factory = [&](IDXGIFactory* factory) -> ffxReturnCode_t {
      state.ffx_swapchain_context = nullptr;
      state.ffx_swapchain = nullptr;
      swapchain_new.dxgiFactory = factory;
      inside = true;
      const auto result = upscaling::fsr::state.create(&state.ffx_swapchain_context, &swapchain_new.header, nullptr);
      inside = false;
      if (result == FFX_API_RETURN_OK && state.ffx_swapchain != nullptr) {
        return result;
      }
      if (state.ffx_swapchain_context != nullptr) {
        upscaling::fsr::state.destroy(&state.ffx_swapchain_context, nullptr);
      }
      state.ffx_swapchain_context = nullptr;
      state.ffx_swapchain = nullptr;
      return result;
    };
    const char* factory_name = nullptr;
    if (streamline::state.proxy_device != nullptr) {
      void* upgraded = self;
      const sl::Result upgrade_result = streamline::state.api.upgrade_interface(&upgraded);
      if (upgrade_result == sl::Result::eOk && upgraded != nullptr && upgraded != self) {
        auto* factory = static_cast<IDXGIFactory*>(upgraded);
        const auto result = try_factory(factory);
        factory->Release();
        if (result == FFX_API_RETURN_OK && state.ffx_swapchain != nullptr) {
          factory_name = "Streamline";
        } else {
          static bool logged_attempt = false;
          if (!logged_attempt) {
            logged_attempt = true;
            renodx::utils::log::e(
                "fate-extra presentation: FidelityFX frame generation swapchain creation through the Streamline factory failed (",
                result, ").");
          }
        }
      }
    }
    if (factory_name == nullptr) {
      const auto result = try_factory(self);
      if (result == FFX_API_RETURN_OK && state.ffx_swapchain != nullptr) {
        factory_name = "native";
      } else {
        static bool logged_attempt = false;
        if (!logged_attempt) {
          logged_attempt = true;
          renodx::utils::log::e(
              "fate-extra presentation: FidelityFX frame generation swapchain creation through the native factory failed (",
              result, ").");
        }
      }
    }
    if (factory_name != nullptr) {
      if (queue != nullptr) queue->Release();
      *swapchain = state.ffx_swapchain;
      return S_OK;
    }
  }
  if (streamline::state.proxy_device == nullptr) {
    if (queue != nullptr) queue->Release();
    return state.create_swap_chain(self, device, desc, swapchain);
  }
  void* upgraded = self;
  const sl::Result upgrade_result = streamline::state.api.upgrade_interface(&upgraded);
  if (upgrade_result != sl::Result::eOk || upgraded == nullptr || upgraded == self) {
    static bool logged_upgrade_failure = false;
    if (!logged_upgrade_failure) {
      logged_upgrade_failure = true;
      renodx::utils::log::e("fate-extra presentation: swapchain factory upgrade failed (",
                            static_cast<uint32_t>(upgrade_result), ").");
    }
    if (queue != nullptr) queue->Release();
    return state.create_swap_chain(self, device, desc, swapchain);
  }
  inside = true;
  const HRESULT result = static_cast<IDXGIFactory*>(upgraded)->CreateSwapChain(device, desc, swapchain);
  inside = false;
  static_cast<IDXGIFactory*>(upgraded)->Release();
  if (queue != nullptr) queue->Release();
  if (FAILED(result)) {
    static bool logged_create_failure = false;
    if (!logged_create_failure) {
      logged_create_failure = true;
      renodx::utils::log::e("fate-extra presentation: swapchain creation through Streamline failed (",
                            static_cast<uint32_t>(result), ").");
    }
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
  state.create_render_target_view = reinterpret_cast<CreateRenderTargetView>(
      (*reinterpret_cast<void***>(native_device))[20]);
  state.copy_descriptors_simple = reinterpret_cast<CopyDescriptorsSimple>(
      (*reinterpret_cast<void***>(native_device))[24]);
  state.create_swap_chain = reinterpret_cast<CreateSwapChain>((*reinterpret_cast<void***>(native_factory))[10]);
  state.rtv_descriptor_increment = native_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  factory->Release();
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.create_command_queue, &HookCreateCommandQueue),
        renodx::utils::detour::Function(&state.create_swap_chain, &HookCreateSwapChain),
        renodx::utils::detour::Function(&state.create_render_target_view, &HookCreateRenderTargetView),
        renodx::utils::detour::Function(&state.copy_descriptors_simple, &HookCopyDescriptorsSimple),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.create_command_queue = nullptr;
    state.create_swap_chain = nullptr;
    state.create_render_target_view = nullptr;
    state.copy_descriptors_simple = nullptr;
    state.native_device = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra presentation: hook installation failed: ", error.what());
    return;
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (state.device != device) return;
  if (state.ffx_swapchain_context != nullptr) {
    ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait_for_presents = {
        .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12,
                   .pNext = nullptr},
    };
    upscaling::fsr::state.dispatch(&state.ffx_swapchain_context, &wait_for_presents.header);
    upscaling::fsr::state.destroy(&state.ffx_swapchain_context, nullptr);
    state.ffx_swapchain_context = nullptr;
  }
  state.ffx_swapchain = nullptr;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.create_command_queue, &HookCreateCommandQueue),
        renodx::utils::detour::Function(&state.create_swap_chain, &HookCreateSwapChain),
        renodx::utils::detour::Function(&state.create_render_target_view, &HookCreateRenderTargetView),
        renodx::utils::detour::Function(&state.copy_descriptors_simple, &HookCopyDescriptorsSimple),
    };
    renodx::utils::detour::Uninstall(hooks);
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra presentation: hook removal failed: ", error.what());
  }
  state.create_command_queue = nullptr;
  state.create_swap_chain = nullptr;
  state.create_render_target_view = nullptr;
  state.copy_descriptors_simple = nullptr;
  state.rtv_descriptor_increment = 0u;
  {
    const std::lock_guard lock(state.descriptor_mutex);
    state.render_target_resources.clear();
  }
  state.native_device = nullptr;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::presentation
