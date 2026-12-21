#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

namespace fate_extra::video_memory {

inline Microsoft::WRL::ComPtr<IDXGIAdapter3> FindAdapter(ID3D12Device* device) {
  if (device == nullptr) return {};
  HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
  auto create_factory =
      dxgi == nullptr
          ? nullptr
          : reinterpret_cast<decltype(&CreateDXGIFactory1)>(GetProcAddress(dxgi, "CreateDXGIFactory1"));
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  Microsoft::WRL::ComPtr<IDXGIAdapter3> result;
  if (create_factory != nullptr
      && SUCCEEDED(create_factory(IID_PPV_ARGS(factory.GetAddressOf())))
      && factory != nullptr) {
    const LUID adapter_luid = device->GetAdapterLuid();
    for (UINT index = 0u;; ++index) {
      Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
      if (FAILED(factory->EnumAdapters1(index, adapter.GetAddressOf()))
          || adapter == nullptr) {
        break;
      }
      DXGI_ADAPTER_DESC1 desc = {};
      if (FAILED(adapter->GetDesc1(&desc))) continue;
      if (desc.AdapterLuid.LowPart != adapter_luid.LowPart
          || desc.AdapterLuid.HighPart != adapter_luid.HighPart) {
        continue;
      }
      Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
      if (SUCCEEDED(adapter.As(&adapter3))) {
        result = adapter3;
      }
      break;
    }
  }
  return result;
}

}  // namespace fate_extra::video_memory
