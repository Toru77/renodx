#pragma once

// MFG-1: DLSS Multi Frame Generation on RTX 40 (Ada). Streamline's DLSS-G plug-in caps the generated-frame count at the
// provider's reported maximum (1 on Ada), and the DLSS-G provider rejects counts above 1 on Ada. On an Ada adapter only,
// both checks are lifted in this process's memory: one unique site each, bytes verified before and after, otherwise
// nothing changes and DLSS-G stays at 2x. Every other GPU (RTX 50 included) runs NVIDIA's code unmodified. No file on disk
// is changed.

#include <Windows.h>
#include <psapi.h>
#include <winternl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <string_view>

namespace falcom_framegen::mfg {

inline constexpr uint32_t ARCHITECTURE_ADA = 0x190u;  // NV_GPU_ARCHITECTURE_AD100

enum class PatchState : uint32_t {
  NOT_APPLICABLE,  // not an Ada adapter: nothing is patched
  NOT_LOADED,      // the module is not loaded (yet)
  PATCHED,         // lifted (or found lifted)
  NO_SITE,         // no site: a build without this check or cap (provider 310.1-310.6), or an unknown layout
  AMBIGUOUS,       // more than one site: never patched
  FAILED,          // the site did not verify, or the write failed
};

inline const char* PatchStateName(PatchState state) {
  switch (state) {
    case PatchState::NOT_APPLICABLE: return "not applicable";
    case PatchState::NOT_LOADED:     return "not loaded";
    case PatchState::PATCHED:        return "lifted";
    case PatchState::NO_SITE:        return "no site";
    case PatchState::AMBIGUOUS:      return "ambiguous";
    case PatchState::FAILED:         return "failed";
  }
  return "unknown";
}

// NVAPI x64 ABI (public nvapi.h): nvapi_QueryInterface ids and the two structures used.
struct NvGpuArchInfo {
  uint32_t version;
  uint32_t architecture;
  uint32_t implementation;
  uint32_t revision;
};
struct NvLogicalGpuData {
  uint32_t version;
  void* os_adapter_id;  // LUID* filled by NvAPI
  uint32_t physical_gpu_count;
  std::array<void*, 64> physical_gpus;
  std::array<uint32_t, 8> reserved;
};
static_assert(sizeof(NvGpuArchInfo) == 16u);
static_assert(sizeof(NvLogicalGpuData) == 568u && offsetof(NvLogicalGpuData, os_adapter_id) == 8u
              && offsetof(NvLogicalGpuData, physical_gpus) == 24u);
inline constexpr uint32_t NVAPI_INITIALIZE = 0x0150E828u;
inline constexpr uint32_t NVAPI_ENUM_PHYSICAL_GPUS = 0xE5AC921Fu;
inline constexpr uint32_t NVAPI_GPU_GET_ARCH_INFO = 0xD8265D24u;
inline constexpr uint32_t NVAPI_GET_LOGICAL_GPU_FROM_PHYSICAL_GPU = 0xADD604D1u;
inline constexpr uint32_t NVAPI_GPU_GET_LOGICAL_GPU_INFO = 0x842B066Eu;

// The NVIDIA architecture (NV_GPU_ARCHITECTURE_*) of the one GPU whose LUID is luid; 0 when NvAPI is unavailable, a call
// fails or not exactly one GPU matches (linked multi-GPU included). nvapi64.dll stays loaded (Streamline loads it too).
inline uint32_t AdapterArchitecture(const LUID& luid) {
  static const HMODULE nvapi = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (nvapi == nullptr) return 0u;
  using QueryInterface = void*(__cdecl*)(uint32_t);
  const auto query = reinterpret_cast<QueryInterface>(GetProcAddress(nvapi, "nvapi_QueryInterface"));
  if (query == nullptr) return 0u;
  const auto initialize = reinterpret_cast<int(__cdecl*)()>(query(NVAPI_INITIALIZE));
  const auto enum_physical = reinterpret_cast<int(__cdecl*)(void**, uint32_t*)>(query(NVAPI_ENUM_PHYSICAL_GPUS));
  const auto get_arch_info = reinterpret_cast<int(__cdecl*)(void*, NvGpuArchInfo*)>(query(NVAPI_GPU_GET_ARCH_INFO));
  const auto get_logical = reinterpret_cast<int(__cdecl*)(void*, void**)>(query(NVAPI_GET_LOGICAL_GPU_FROM_PHYSICAL_GPU));
  const auto get_logical_info =
      reinterpret_cast<int(__cdecl*)(void*, NvLogicalGpuData*)>(query(NVAPI_GPU_GET_LOGICAL_GPU_INFO));
  if (initialize == nullptr || enum_physical == nullptr || get_arch_info == nullptr || get_logical == nullptr
      || get_logical_info == nullptr || initialize() != 0) {
    return 0u;
  }
  std::array<void*, 64> physical = {};
  uint32_t count = 0u;
  if (enum_physical(physical.data(), &count) != 0 || count == 0u || count > physical.size()) return 0u;
  uint32_t architecture = 0u;
  uint32_t matches = 0u;
  for (uint32_t index = 0u; index < count; ++index) {
    void* logical = nullptr;
    LUID gpu_luid = {};
    NvLogicalGpuData logical_data = {.version = static_cast<uint32_t>(sizeof(NvLogicalGpuData)) | (1u << 16),
                                     .os_adapter_id = &gpu_luid};
    if (get_logical(physical[index], &logical) != 0 || logical == nullptr || get_logical_info(logical, &logical_data) != 0) {
      continue;
    }
    if (gpu_luid.LowPart != luid.LowPart || gpu_luid.HighPart != luid.HighPart) continue;
    NvGpuArchInfo arch_info = {.version = static_cast<uint32_t>(sizeof(NvGpuArchInfo)) | (2u << 16)};
    if (get_arch_info(physical[index], &arch_info) != 0) return 0u;
    architecture = arch_info.architecture;
    matches += 1u;
  }
  return (matches == 1u ? architecture : 0u);
}

// Calls match(code, bytes_left) at every offset of module's executable sections. Returns the one matching address, or
// nullptr with *count = 0 (none) or > 1 (ambiguous). No allocation and no locks (safe under the loader lock).
template <typename Match>
inline uint8_t* FindUniqueCode(HMODULE module, const Match& match, uint32_t* count) {
  *count = 0u;
  auto* const base = reinterpret_cast<uint8_t*>(module);
  const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000) return nullptr;
  const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return nullptr;
  const size_t image_size = nt->OptionalHeader.SizeOfImage;
  uint8_t* found = nullptr;
  const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
  for (WORD index = 0u; index < nt->FileHeader.NumberOfSections; ++index, ++section) {
    if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0u || section->VirtualAddress >= image_size) continue;
    const size_t size = std::min<size_t>(image_size - section->VirtualAddress, section->Misc.VirtualSize);
    uint8_t* const begin = base + section->VirtualAddress;
    for (size_t offset = 0u; offset < size; ++offset) {
      if (!match(begin + offset, size - offset)) continue;
      *count += 1u;
      found = begin + offset;
    }
  }
  return (*count == 1u ? found : nullptr);
}

// Rewrites expected with replacement (same size) at address, with the page made writable only around the copy; the old
// protection is restored and the instruction cache flushed. False when the bytes are not expected or a call fails.
inline bool ReplaceCode(uint8_t* address, const uint8_t* expected, const uint8_t* replacement, size_t size) {
  if (std::memcmp(address, expected, size) != 0) return false;
  DWORD old_protection = 0u;
  if (VirtualProtect(address, size, PAGE_EXECUTE_READWRITE, &old_protection) == FALSE) return false;
  std::memcpy(address, replacement, size);
  DWORD ignored = 0u;
  VirtualProtect(address, size, old_protection, &ignored);
  FlushInstructionCache(GetCurrentProcess(), address, size);
  return std::memcmp(address, replacement, size) == 0;
}

// Streamline DLSS-G plug-in (sl.dlss_g.dll): mov edx, <compiled maximum 1/3/5>; cmp ecx, edx; cmovb edx, ecx. The cmovb
// takes min(provider maximum, compiled maximum); without it the compiled maximum stays.
inline constexpr std::array<uint8_t, 3> PLUGIN_CAP = {0x0F, 0x42, 0xD1};
inline constexpr std::array<uint8_t, 3> PLUGIN_CAP_LIFTED = {0x90, 0x90, 0x90};

inline bool PluginCapSite(const uint8_t* code, size_t left) {
  if (left < 10u || code[0] != 0xBA || code[5] != 0x3B || code[6] != 0xCA) return false;
  uint32_t maximum = 0u;
  std::memcpy(&maximum, code + 1, sizeof(maximum));
  return (maximum == 1u || maximum == 3u || maximum == 5u)
         && (std::memcmp(code + 7, PLUGIN_CAP.data(), 3) == 0 || std::memcmp(code + 7, PLUGIN_CAP_LIFTED.data(), 3) == 0);
}

// Lifts the plug-in's cap. Must run after slInit (which loads the plug-ins) and before slSetD3DDevice (which starts them
// and caches the cap). *compiled_maximum: the plug-in's own generated-frame maximum (5 = 6x).
inline PatchState PatchStreamlinePlugin(uint32_t* compiled_maximum) {
  const HMODULE plugin = GetModuleHandleW(L"sl.dlss_g.dll");
  if (plugin == nullptr) return PatchState::NOT_LOADED;
  uint32_t count = 0u;
  uint8_t* const site = FindUniqueCode(plugin, PluginCapSite, &count);
  if (site == nullptr) return (count == 0u ? PatchState::NO_SITE : PatchState::AMBIGUOUS);
  std::memcpy(compiled_maximum, site + 1, sizeof(*compiled_maximum));
  if (std::memcmp(site + 7, PLUGIN_CAP_LIFTED.data(), 3) == 0) return PatchState::PATCHED;
  return (ReplaceCode(site + 7, PLUGIN_CAP.data(), PLUGIN_CAP_LIFTED.data(), 3) ? PatchState::PATCHED : PatchState::FAILED);
}

// DLSS-G provider (nvngx_dlssg*.dll, 310.7+): test dl, dl; je rel32 (+0x103); mov esi, 5 is its frame count/index check.
// The je becomes jmp short +4 (over the rest of the rel32). The je target must be cmp r8d, 1 inside the same function.
inline constexpr std::array<uint8_t, 13> PROVIDER_CHECK = {0x84, 0xD2, 0x0F, 0x84, 0x03, 0x01, 0x00,
                                                           0x00, 0xBE, 0x05, 0x00, 0x00, 0x00};
inline constexpr std::array<uint8_t, 2> PROVIDER_CHECK_BRANCH = {0x0F, 0x84};
inline constexpr std::array<uint8_t, 2> PROVIDER_CHECK_LIFTED = {0xEB, 0x04};
inline constexpr std::array<uint8_t, 4> PROVIDER_CHECK_TARGET = {0x41, 0x83, 0xF8, 0x01};

inline bool ProviderCheckSite(const uint8_t* code, size_t left) {
  return left >= PROVIDER_CHECK.size() && std::memcmp(code, PROVIDER_CHECK.data(), 2) == 0
         && std::memcmp(code + 4, PROVIDER_CHECK.data() + 4, PROVIDER_CHECK.size() - 4) == 0
         && (std::memcmp(code + 2, PROVIDER_CHECK_BRANCH.data(), 2) == 0
             || std::memcmp(code + 2, PROVIDER_CHECK_LIFTED.data(), 2) == 0);
}

// Provider state, written by InspectProvider (also from the DLL-load notification) and read by the present thread.
inline std::atomic<HMODULE> g_provider_module{nullptr};
inline std::atomic<uint32_t> g_provider_state{static_cast<uint32_t>(PatchState::NOT_LOADED)};

// Verifies and lifts one provider's check. No allocation, no locks, no loads: safe under the loader lock.
inline void InspectProvider(HMODULE provider) {
  uint32_t count = 0u;
  uint8_t* const site = FindUniqueCode(provider, ProviderCheckSite, &count);
  PatchState state = (count == 0u ? PatchState::NO_SITE : PatchState::AMBIGUOUS);
  if (site != nullptr) {
    auto* const base = reinterpret_cast<uint8_t*>(provider);
    int32_t displacement = 0;
    std::memcpy(&displacement, site + 4, sizeof(displacement));
    const uint8_t* const target = site + 8 + displacement;
    DWORD64 image_base = 0u;
    const RUNTIME_FUNCTION* const function = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(site), &image_base, nullptr);
    const auto site_rva = static_cast<DWORD>(site - base);
    const auto target_rva = static_cast<DWORD>(target - base);
    const bool verified = (reinterpret_cast<uintptr_t>(site + 2) & 1u) == 0u && function != nullptr
                          && image_base == reinterpret_cast<DWORD64>(base) && function->BeginAddress <= site_rva
                          && function->EndAddress >= target_rva + PROVIDER_CHECK_TARGET.size()
                          && std::memcmp(target, PROVIDER_CHECK_TARGET.data(), PROVIDER_CHECK_TARGET.size()) == 0;
    state = PatchState::FAILED;
    if (verified && std::memcmp(site + 2, PROVIDER_CHECK_LIFTED.data(), 2) == 0) {
      state = PatchState::PATCHED;
    } else if (verified && ReplaceCode(site + 2, PROVIDER_CHECK_BRANCH.data(), PROVIDER_CHECK_LIFTED.data(), 2)) {
      state = PatchState::PATCHED;
    }
  }
  g_provider_module.store(provider, std::memory_order_relaxed);
  g_provider_state.store(static_cast<uint32_t>(state), std::memory_order_release);
}

// LDR_DLL_NOTIFICATION_DATA (loaded/unloaded share this layout); not in the Windows SDK headers.
struct LdrDllNotificationData {
  ULONG flags;
  const UNICODE_STRING* full_dll_name;
  const UNICODE_STRING* base_dll_name;
  void* dll_base;
  ULONG size_of_image;
};
inline constexpr ULONG LDR_DLL_NOTIFICATION_REASON_LOADED = 1u;

// Runs under the loader lock: compares the name and inspects the provider; never takes g_state.mutex, never calls ReShade
// or loads a library.
inline VOID CALLBACK OnDllNotification(ULONG reason, const LdrDllNotificationData* data, void* /*context*/) {
  if (reason != LDR_DLL_NOTIFICATION_REASON_LOADED || data == nullptr || data->base_dll_name == nullptr
      || data->base_dll_name->Buffer == nullptr) {
    return;
  }
  constexpr std::wstring_view PROVIDER_PREFIX = L"nvngx_dlssg";
  if (data->base_dll_name->Length / sizeof(wchar_t) < PROVIDER_PREFIX.size()
      || _wcsnicmp(data->base_dll_name->Buffer, PROVIDER_PREFIX.data(), PROVIDER_PREFIX.size()) != 0) {
    return;
  }
  InspectProvider(static_cast<HMODULE>(data->dll_base));
}

// Registers the DLL-load notification once for the process. The add-on module is pinned first: the callback stays valid
// until process exit, so it is never unregistered (no unregister under the loader lock at detach).
inline bool WatchProviderLoads() {
  static const bool registered = [] {
    HMODULE own_module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&OnDllNotification), &own_module);
    using RegisterNotification = LONG(NTAPI*)(ULONG, decltype(&OnDllNotification), void*, void**);
    const auto register_notification = reinterpret_cast<RegisterNotification>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrRegisterDllNotification"));
    void* cookie = nullptr;
    return register_notification != nullptr && register_notification(0u, &OnDllNotification, nullptr, &cookie) >= 0;
  }();
  return registered;
}

// Inspects providers already loaded (any nvngx_dlssg* module). Present thread, outside the loader lock.
inline void InspectLoadedProviders() {
  std::array<HMODULE, 1024> modules = {};
  DWORD needed = 0u;
  if (K32EnumProcessModules(GetCurrentProcess(), modules.data(), static_cast<DWORD>(sizeof(modules)), &needed) == FALSE) return;
  const size_t count = std::min<size_t>(needed / sizeof(HMODULE), modules.size());
  for (size_t index = 0u; index < count; ++index) {
    std::array<wchar_t, MAX_PATH> name = {};
    if (K32GetModuleBaseNameW(GetCurrentProcess(), modules[index], name.data(), static_cast<DWORD>(name.size())) != 0u
        && _wcsnicmp(name.data(), L"nvngx_dlssg", 11) == 0) {
      InspectProvider(modules[index]);
    }
  }
}

// "major.minor.build.revision" from a module's VS_FIXEDFILEINFO (its version resource), "" when absent. Present thread.
inline std::string ModuleVersion(HMODULE module) {
  const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(VS_VERSION_INFO), MAKEINTRESOURCEW(16));  // RT_VERSION
  const HGLOBAL loaded = (resource != nullptr ? LoadResource(module, resource) : nullptr);
  const auto* const bytes = static_cast<const uint8_t*>(loaded != nullptr ? LockResource(loaded) : nullptr);
  const DWORD size = (resource != nullptr ? SizeofResource(module, resource) : 0u);
  for (DWORD offset = 0u; bytes != nullptr && offset + sizeof(VS_FIXEDFILEINFO) <= size; offset += 4u) {
    VS_FIXEDFILEINFO info = {};
    std::memcpy(&info, bytes + offset, sizeof(info));
    if (info.dwSignature != 0xFEEF04BDu) continue;
    return std::format("{}.{}.{}.{}", HIWORD(info.dwFileVersionMS), LOWORD(info.dwFileVersionMS),
                       HIWORD(info.dwFileVersionLS), LOWORD(info.dwFileVersionLS));
  }
  return {};
}

}  // namespace falcom_framegen::mfg
