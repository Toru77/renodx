#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdint>

#ifdef FATE_EXTRA_TRACY
#include <algorithm>

#include "./options.hpp"
#endif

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

inline bool QueryUsage(IDXGIAdapter3* adapter, DXGI_QUERY_VIDEO_MEMORY_INFO* info) {
  *info = {};
  if (adapter == nullptr) return false;
  if (FAILED(adapter->QueryVideoMemoryInfo(
          0u, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, info))) {
    return false;
  }
#ifdef FATE_EXTRA_TRACY
  if (options::test_video_memory == 1.f || options::test_video_memory == 2.f) {
    const uint64_t tested_budget =
        (options::test_video_memory == 1.f ? 7372ull : 5529ull) * 1024ull * 1024ull;
    info->Budget = std::min(info->Budget, tested_budget);
  }
#endif
  return true;
}

inline uint64_t FreeBytes(const DXGI_QUERY_VIDEO_MEMORY_INFO& info) {
  if (info.CurrentUsage >= info.Budget) return 0u;
  return info.Budget - info.CurrentUsage;
}

}  // namespace fate_extra::video_memory
