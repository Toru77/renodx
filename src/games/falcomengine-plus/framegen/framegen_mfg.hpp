#pragma once

// MFG-1: DLSS Multi Frame Generation on RTX 40 (Ada). Streamline's DLSS-G plug-in caps the generated-frame count at the
// provider's reported maximum (1 on Ada), and the DLSS-G provider rejects counts above 1 on Ada. On an Ada adapter only,
// both checks are lifted in this process's memory: one unique site each, bytes verified before and after, otherwise
// nothing changes and DLSS-G stays at 2x. A third change on Ada rewrites the provider's sm_89 EstimateIntermMvecsScatter
// PTX, which places every generated frame at the midpoint (0.5f), so that it reads each frame's temporal position; the
// kernel registration is pointed at a verified, rewritten copy before DLSS-G first turns on, otherwise DLSS-G is held at
// 2x. Every other GPU (RTX 50 included) runs NVIDIA's code unmodified. No file on disk is changed.

#include <Windows.h>
#include <psapi.h>
#include <winternl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace falcom_framegen::mfg {

inline constexpr uint32_t ARCHITECTURE_ADA = 0x190u;  // NV_GPU_ARCHITECTURE_AD100

enum class PatchState : uint32_t {
  NOT_APPLICABLE,  // not an Ada adapter: nothing is patched
  NOT_LOADED,      // the module is not loaded (yet)
  NOT_READY,       // M17: the provider's kernel registration is not filled in yet
  PATCHED,         // lifted (or found lifted)
  NO_SITE,         // no site: a build without this check or cap (provider 310.1-310.6), or an unknown layout
                   // (midpoint: no profile for the provider version, or no registration table)
  AMBIGUOUS,       // more than one site: never patched
  FAILED,          // the site did not verify, or the write failed
};

inline const char* PatchStateName(PatchState state) {
  switch (state) {
    case PatchState::NOT_APPLICABLE: return "not applicable";
    case PatchState::NOT_LOADED:     return "not loaded";
    case PatchState::NOT_READY:      return "not ready";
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

// The section headers of a mapped 64-bit image and its SizeOfImage; empty when the headers do not verify. No allocation
// and no locks (also used under the loader lock).
inline std::span<const IMAGE_SECTION_HEADER> ImageSections(HMODULE module, size_t* image_size) {
  *image_size = 0u;
  const auto* const base = reinterpret_cast<const uint8_t*>(module);
  const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000) return {};
  const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return {};
  *image_size = nt->OptionalHeader.SizeOfImage;
  return {IMAGE_FIRST_SECTION(nt), nt->FileHeader.NumberOfSections};
}

// Calls match(code, bytes_left) at every offset of module's executable sections. Returns the one matching address, or
// nullptr with *count = 0 (none) or > 1 (ambiguous). No allocation and no locks (safe under the loader lock).
template <typename Match>
inline uint8_t* FindUniqueCode(HMODULE module, const Match& match, uint32_t* count) {
  *count = 0u;
  size_t image_size = 0u;
  uint8_t* found = nullptr;
  for (const IMAGE_SECTION_HEADER& section : ImageSections(module, &image_size)) {
    if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0u || section.VirtualAddress >= image_size) continue;
    const size_t size = std::min<size_t>(image_size - section.VirtualAddress, section.Misc.VirtualSize);
    uint8_t* const begin = reinterpret_cast<uint8_t*>(module) + section.VirtualAddress;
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

// A module's file version (major, minor, build, revision) from its VS_FIXEDFILEINFO; false when absent. Present thread.
inline bool ModuleFileVersion(HMODULE module, std::array<uint16_t, 4>* version) {
  const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(VS_VERSION_INFO), MAKEINTRESOURCEW(16));  // RT_VERSION
  const HGLOBAL loaded = (resource != nullptr ? LoadResource(module, resource) : nullptr);
  const auto* const bytes = static_cast<const uint8_t*>(loaded != nullptr ? LockResource(loaded) : nullptr);
  const DWORD size = (resource != nullptr ? SizeofResource(module, resource) : 0u);
  for (DWORD offset = 0u; bytes != nullptr && offset + sizeof(VS_FIXEDFILEINFO) <= size; offset += 4u) {
    VS_FIXEDFILEINFO info = {};
    std::memcpy(&info, bytes + offset, sizeof(info));
    if (info.dwSignature != 0xFEEF04BDu) continue;
    *version = {HIWORD(info.dwFileVersionMS), LOWORD(info.dwFileVersionMS), HIWORD(info.dwFileVersionLS),
                LOWORD(info.dwFileVersionLS)};
    return true;
  }
  return false;
}

// "major.minor.build.revision", "" when absent. Present thread.
inline std::string ModuleVersion(HMODULE module) {
  std::array<uint16_t, 4> version = {};
  if (!ModuleFileVersion(module, &version)) return {};
  return std::format("{}.{}.{}.{}", version[0], version[1], version[2], version[3]);
}

// ---- M17: RTX 40 midpoint fix ----

template <typename T>
inline T ReadValue(const uint8_t* bytes) {
  T value = {};
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}

template <typename T>
inline void WriteValue(uint8_t* bytes, T value) {
  std::memcpy(bytes, &value, sizeof(value));
}

using Sha256Digest = std::array<uint8_t, 32>;

// FIPS 180-4 SHA-256. Byte is uint8_t at run time, char in the compile-time tests below.
template <typename Byte>
constexpr Sha256Digest Sha256(const Byte* bytes, size_t size) {
  constexpr std::array<uint32_t, 64> ROUND = {
      0x428A2F98u, 0x71374491u, 0xB5C0FBCFu, 0xE9B5DBA5u, 0x3956C25Bu, 0x59F111F1u, 0x923F82A4u, 0xAB1C5ED5u,
      0xD807AA98u, 0x12835B01u, 0x243185BEu, 0x550C7DC3u, 0x72BE5D74u, 0x80DEB1FEu, 0x9BDC06A7u, 0xC19BF174u,
      0xE49B69C1u, 0xEFBE4786u, 0x0FC19DC6u, 0x240CA1CCu, 0x2DE92C6Fu, 0x4A7484AAu, 0x5CB0A9DCu, 0x76F988DAu,
      0x983E5152u, 0xA831C66Du, 0xB00327C8u, 0xBF597FC7u, 0xC6E00BF3u, 0xD5A79147u, 0x06CA6351u, 0x14292967u,
      0x27B70A85u, 0x2E1B2138u, 0x4D2C6DFCu, 0x53380D13u, 0x650A7354u, 0x766A0ABBu, 0x81C2C92Eu, 0x92722C85u,
      0xA2BFE8A1u, 0xA81A664Bu, 0xC24B8B70u, 0xC76C51A3u, 0xD192E819u, 0xD6990624u, 0xF40E3585u, 0x106AA070u,
      0x19A4C116u, 0x1E376C08u, 0x2748774Cu, 0x34B0BCB5u, 0x391C0CB3u, 0x4ED8AA4Au, 0x5B9CCA4Fu, 0x682E6FF3u,
      0x748F82EEu, 0x78A5636Fu, 0x84C87814u, 0x8CC70208u, 0x90BEFFFAu, 0xA4506CEBu, 0xBEF9A3F7u, 0xC67178F2u};
  std::array<uint32_t, 8> hash = {0x6A09E667u, 0xBB67AE85u, 0x3C6EF372u, 0xA54FF53Au,
                                  0x510E527Fu, 0x9B05688Cu, 0x1F83D9ABu, 0x5BE0CD19u};
  const uint64_t bit_count = static_cast<uint64_t>(size) * 8u;
  const size_t padded = ((size + 8u) / 64u + 1u) * 64u;  // message, 0x80, zeros, 64-bit length
  for (size_t block = 0u; block < padded; block += 64u) {
    std::array<uint32_t, 64> words = {};
    for (size_t index = 0u; index < 64u; ++index) {
      const size_t position = block + index;
      uint32_t byte = 0u;
      if (position < size) {
        byte = static_cast<uint8_t>(bytes[position]);
      } else if (position == size) {
        byte = 0x80u;
      } else if (position >= padded - 8u) {
        byte = static_cast<uint8_t>(bit_count >> (8u * (padded - 1u - position)));
      }
      words[index / 4u] |= byte << (24u - 8u * (index % 4u));
    }
    for (size_t index = 16u; index < 64u; ++index) {
      const uint32_t s0 = std::rotr(words[index - 15u], 7) ^ std::rotr(words[index - 15u], 18) ^ (words[index - 15u] >> 3);
      const uint32_t s1 = std::rotr(words[index - 2u], 17) ^ std::rotr(words[index - 2u], 19) ^ (words[index - 2u] >> 10);
      words[index] = words[index - 16u] + s0 + words[index - 7u] + s1;
    }
    std::array<uint32_t, 8> v = hash;  // a b c d e f g h
    for (size_t index = 0u; index < 64u; ++index) {
      const uint32_t t1 = v[7] + (std::rotr(v[4], 6) ^ std::rotr(v[4], 11) ^ std::rotr(v[4], 25))
                          + ((v[4] & v[5]) ^ (~v[4] & v[6])) + ROUND[index] + words[index];
      const uint32_t t2 = (std::rotr(v[0], 2) ^ std::rotr(v[0], 13) ^ std::rotr(v[0], 22))
                          + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
      v = {t1 + t2, v[0], v[1], v[2], v[3] + t1, v[4], v[5], v[6]};
    }
    for (size_t index = 0u; index < hash.size(); ++index) {
      hash[index] += v[index];
    }
  }
  Sha256Digest digest = {};
  for (size_t index = 0u; index < digest.size(); ++index) {
    digest[index] = static_cast<uint8_t>(hash[index / 4u] >> (24u - 8u * (index % 4u)));
  }
  return digest;
}

// 64 upper-case hex digits.
constexpr Sha256Digest DigestFromHex(std::string_view hex) {
  const auto nibble = [](char digit) { return static_cast<uint32_t>(digit <= '9' ? digit - '0' : digit - 'A' + 10); };
  Sha256Digest digest = {};
  for (size_t index = 0u; index < digest.size(); ++index) {
    digest[index] = static_cast<uint8_t>((nibble(hex[2u * index]) << 4) | nibble(hex[2u * index + 1u]));
  }
  return digest;
}

static_assert(Sha256("", 0u) == DigestFromHex("E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855"));
static_assert(Sha256("abc", 3u) == DigestFromHex("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"));
static_assert(Sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56u)
              == DigestFromHex("248D6A61D20638B8E5C026930C3E6039A33CE45964FF2167F6ECEDD419DB06C1"));

// NVIDIA's fatbin LZ (LZ4 block tokens): token high nibble = literal count, low nibble + 4 = match length, 15 extends
// with bytes added while they are 0xFF; a 16-bit little-endian back offset (1..written) follows each literal run unless
// the input ends there; matches copy byte by byte (they may overlap). Succeeds only when input and output are both
// consumed exactly.
constexpr bool DecompressNvidiaLz(const uint8_t* input, size_t input_size, uint8_t* output, size_t output_size) {
  size_t in = 0u;
  size_t out = 0u;
  const auto extend = [&](size_t* length) {
    uint8_t extension = 0xFFu;
    while (extension == 0xFFu) {
      if (in >= input_size) return false;
      extension = input[in++];
      *length += extension;
    }
    return true;
  };
  while (in < input_size) {
    const uint8_t token = input[in++];
    size_t literals = token >> 4;
    if (literals == 15u && !extend(&literals)) return false;
    if (literals > input_size - in || literals > output_size - out) return false;
    for (size_t index = 0u; index < literals; ++index) {
      output[out++] = input[in++];
    }
    if (in == input_size) break;
    if (input_size - in < 2u) return false;
    const size_t back = static_cast<size_t>(input[in]) | (static_cast<size_t>(input[in + 1u]) << 8);
    in += 2u;
    if (back == 0u || back > out) return false;
    size_t match = 4u + (token & 0x0Fu);
    if ((token & 0x0Fu) == 15u && !extend(&match)) return false;
    if (match > output_size - out) return false;
    for (size_t index = 0u; index < match; ++index, ++out) {
      output[out] = output[out - back];
    }
  }
  return in == input_size && out == output_size;
}

static_assert([] {
  // 'a', then an 8-byte match at offset 1, then the final literals "bc"; then 15+0 literals.
  constexpr std::array<uint8_t, 7> MATCH = {0x14u, 'a', 0x01u, 0x00u, 0x20u, 'b', 'c'};
  std::array<uint8_t, 11> match_out = {};
  constexpr std::array<uint8_t, 17> LONG = {0xF0u, 0x00u, 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H',
                                            'I', 'J', 'K', 'L', 'M', 'N', 'O'};
  std::array<uint8_t, 15> long_out = {};
  return DecompressNvidiaLz(MATCH.data(), MATCH.size(), match_out.data(), match_out.size())
         && match_out == std::array<uint8_t, 11>{'a', 'a', 'a', 'a', 'a', 'a', 'a', 'a', 'a', 'b', 'c'}
         && DecompressNvidiaLz(LONG.data(), LONG.size(), long_out.data(), long_out.size()) && long_out[14] == 'O';
}());

// 310.9.0/310.9.1/310.9.16 registration table: 48-byte descriptors {+0x00 name, +0x08 fatbin, +0x10 uint32 size (0
// until the provider fills it), +0x18 entry name "Kernel_<name>"}. 310.9.16 inserts BlendCandidatesFGLite at slot 1.
inline constexpr std::array<std::string_view, 26> TEMPORAL_KERNEL_NAMES = {
    "BlendCandidatesFused", "BlendCandidatesFGLite", "Copy4Channel", "DL1Net_Input", "DL1Net_Output", "DetectMenus",
    "DetectMenusHudless", "Distortion", "DownsampleDistortion", "DownsampleRGBAndEstimateUIFused",
    "EstimateIntermMvecsScatter", "EstimatePrev2CurrScatter", "InitMvecQualityMask", "InputMvecProcessing",
    "MenuDetectionOutput", "OutputPull", "OutputPullMiddle", "OutputPush", "OutputPushFine", "Prev2CurrUnpackPull",
    "Prev2CurrPullMiddle", "Prev2CurrPush", "Prev2CurrPushFine", "Scatter3d", "WarpBlendingWeights", "ZeroBuffer"};

struct TemporalProfile {
  uint32_t kernel_count;
  uint32_t slot;  // EstimateIntermMvecsScatter
  bool fg_lite;   // the table includes BlendCandidatesFGLite (slot 1)
};
inline constexpr TemporalProfile TEMPORAL_310_9 = {.kernel_count = 25u, .slot = 9u, .fg_lite = false};
inline constexpr TemporalProfile TEMPORAL_310_9_16 = {.kernel_count = 26u, .slot = 10u, .fg_lite = true};

constexpr std::string_view TemporalKernelName(const TemporalProfile& profile, uint32_t slot) {
  return TEMPORAL_KERNEL_NAMES[(profile.fg_lite || slot == 0u) ? slot : slot + 1u];
}
static_assert(TemporalKernelName(TEMPORAL_310_9, TEMPORAL_310_9.slot) == "EstimateIntermMvecsScatter"
              && TemporalKernelName(TEMPORAL_310_9_16, TEMPORAL_310_9_16.slot) == "EstimateIntermMvecsScatter"
              && TemporalKernelName(TEMPORAL_310_9, 1u) == "Copy4Channel"
              && TemporalKernelName(TEMPORAL_310_9, 24u) == "ZeroBuffer"
              && TemporalKernelName(TEMPORAL_310_9_16, 25u) == "ZeroBuffer");

// The temporal kernel's fatbin (identical in the three versions): a 16-byte header {u32 magic, u16 header size at +6,
// u64 payload size at +8}, then entries with 104-byte headers {u16 kind 1 at +0, u32 header size 104 at +4, u64 payload
// at +8, u32 compressed size at +16, u32 arch at +28, u64 flags at +40, u64 raw size at +56}: sm_120, then sm_89.
inline constexpr size_t DESCRIPTOR_BYTES = 48u;
inline constexpr uint32_t FATBIN_MAGIC = 0xBA55ED50u;
inline constexpr size_t FATBIN_HEADER_BYTES = 16u;
inline constexpr uint64_t FATBIN_MAXIMUM_BYTES = 64ull << 20;
inline constexpr size_t FATBIN_SOURCE_BYTES = 98704u;
inline constexpr size_t FATBIN_OUTPUT_BYTES = 127504u;
inline constexpr size_t FATBIN_OUTPUT_CAPACITY = 384u * 1024u;
inline constexpr Sha256Digest FATBIN_SOURCE_SHA =
    DigestFromHex("FBA7599CC9CDC1EED947AD5ADB94436052E8C17AD7FD268C2590AB36A0C731E9");
inline constexpr Sha256Digest PTX_SOURCE_SHA =
    DigestFromHex("D1EB7A60C57915238AA228511DA16386F95AAAA5A0D1C1B7903F1DA8FB9519B4");
inline constexpr Sha256Digest FATBIN_OUTPUT_SHA =
    DigestFromHex("579ACF3317ED39B45AC0ABBC70F4DC812A53AE0F8B11E528B7B5542681E8BEF4");
inline constexpr size_t ENTRY_HEADER_BYTES = 104u;
inline constexpr uint64_t ENTRY_FLAGS_COMPRESSED = 0x2041u;
inline constexpr uint64_t ENTRY_FLAGS_UNCOMPRESSED = 0x41u;
struct FatbinEntry {
  size_t offset;
  uint32_t arch;
  uint64_t payload;
  uint32_t compressed;
  uint64_t raw;
};
inline constexpr FatbinEntry SM120_ENTRY = {.offset = 16u, .arch = 120u, .payload = 28040u, .compressed = 28040u, .raw = 90732u};
inline constexpr FatbinEntry SM89_ENTRY = {.offset = 16u + 28144u, .arch = 89u, .payload = 30408u, .compressed = 30402u, .raw = 99626u};

// In the sm_89 PTX: 104 "mul.ftz.f32 …, 0f3F000000;" (0.5) place every generated frame at the midpoint. The kernel's
// temporal position t (parameter +32) is loaded after the unique join label; the first 52 multiply by 1 - t
// (current to previous), the last 52 by t (previous to current).
inline constexpr std::string_view PTX_JOIN_LABEL = "$L__BB0_3:";
inline constexpr std::string_view PTX_MIDPOINT = "0f3F000000";
inline constexpr std::string_view PTX_MULTIPLY = "mul.ftz.f32 ";
inline constexpr size_t PTX_MIDPOINT_COUNT = 104u;
inline constexpr std::string_view PTX_TEMPORAL_INPUT =
    "ld.param.f32 %f134, [Kernel_EstimateIntermMvecsScatter_param_0+32];\r\n"
    "mov.f32 %f135, 0f3F800000;\r\n"
    "sub.ftz.f32 %f136, %f135, %f134;\r\n";
inline constexpr std::string_view PTX_CURRENT_TO_PREVIOUS = "%f136";  // 1 - t
inline constexpr std::string_view PTX_PREVIOUS_TO_CURRENT = "%f134";  // t
static_assert(SM120_ENTRY.offset + ENTRY_HEADER_BYTES + SM120_ENTRY.payload == SM89_ENTRY.offset
              && SM89_ENTRY.offset + ENTRY_HEADER_BYTES + SM89_ENTRY.payload <= FATBIN_SOURCE_BYTES
              && SM89_ENTRY.offset + ENTRY_HEADER_BYTES
                         + ((SM89_ENTRY.raw + PTX_TEMPORAL_INPUT.size()
                             - PTX_MIDPOINT_COUNT * (PTX_MIDPOINT.size() - PTX_CURRENT_TO_PREVIOUS.size()) + 7u)
                            & ~size_t{7})
                     == FATBIN_OUTPUT_BYTES);

// True when [address, address + bytes) lies inside one readable section of module's image.
inline bool ReadableInImage(HMODULE module, uintptr_t address, uint64_t bytes) {
  size_t image_size = 0u;
  const auto base = reinterpret_cast<uintptr_t>(module);
  for (const IMAGE_SECTION_HEADER& section : ImageSections(module, &image_size)) {
    if ((section.Characteristics & IMAGE_SCN_MEM_READ) == 0u || section.VirtualAddress >= image_size) continue;
    const uintptr_t begin = base + section.VirtualAddress;
    const uint64_t size = std::min<uint64_t>(section.Misc.VirtualSize, image_size - section.VirtualAddress);
    if (address >= begin && bytes <= size && address - begin <= size - bytes) return true;
  }
  return false;
}

// Descriptor at descriptor is slot's kernel of profile, with a valid fatbin (its supplied size 0 or matching); the
// temporal slot's fatbin must also be the known source.
inline bool TemporalDescriptorMatches(HMODULE provider, const TemporalProfile& profile, uint32_t slot, uintptr_t descriptor) {
  if (!ReadableInImage(provider, descriptor, DESCRIPTOR_BYTES)) return false;
  const auto* const fields = reinterpret_cast<const uint8_t*>(descriptor);
  const auto name = ReadValue<uintptr_t>(fields);
  const auto fatbin = ReadValue<uintptr_t>(fields + 0x08);
  const auto supplied = ReadValue<uint32_t>(fields + 0x10);
  const auto entry = ReadValue<uintptr_t>(fields + 0x18);
  const std::string_view expected = TemporalKernelName(profile, slot);
  constexpr std::string_view ENTRY_PREFIX = "Kernel_";
  if (!ReadableInImage(provider, name, expected.size() + 1u)
      || !ReadableInImage(provider, entry, ENTRY_PREFIX.size() + expected.size() + 1u)
      || !ReadableInImage(provider, fatbin, FATBIN_HEADER_BYTES)) {
    return false;
  }
  const auto* const name_text = reinterpret_cast<const char*>(name);
  const auto* const entry_text = reinterpret_cast<const char*>(entry);
  if (std::string_view(name_text, expected.size()) != expected || name_text[expected.size()] != '\0'
      || std::string_view(entry_text, ENTRY_PREFIX.size()) != ENTRY_PREFIX
      || std::string_view(entry_text + ENTRY_PREFIX.size(), expected.size()) != expected
      || entry_text[ENTRY_PREFIX.size() + expected.size()] != '\0') {
    return false;
  }
  const auto* const header = reinterpret_cast<const uint8_t*>(fatbin);
  const uint16_t header_bytes = ReadValue<uint16_t>(header + 6);
  const uint64_t payload = ReadValue<uint64_t>(header + 8);
  if (ReadValue<uint32_t>(header) != FATBIN_MAGIC || header_bytes < FATBIN_HEADER_BYTES || payload > FATBIN_MAXIMUM_BYTES
      || !ReadableInImage(provider, fatbin, header_bytes + payload)
      || (supplied != 0u && supplied != header_bytes + payload)) {
    return false;
  }
  return slot != profile.slot
         || (header_bytes + payload == FATBIN_SOURCE_BYTES && Sha256(header, FATBIN_SOURCE_BYTES) == FATBIN_SOURCE_SHA);
}

// The one registration-table entry (in a read-only section, 8-byte aligned) whose profile.kernel_count descriptors all
// match; nullptr with *count = 0 (none) or > 1 (ambiguous). Present thread.
inline void** FindTemporalDescriptor(HMODULE provider, const TemporalProfile& profile, uint32_t* count) {
  *count = 0u;
  size_t image_size = 0u;
  void** found = nullptr;
  const size_t table_bytes = profile.kernel_count * sizeof(uintptr_t);
  for (const IMAGE_SECTION_HEADER& section : ImageSections(provider, &image_size)) {
    if ((section.Characteristics & IMAGE_SCN_MEM_READ) == 0u
        || (section.Characteristics & (IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE)) != 0u
        || section.VirtualAddress >= image_size) {
      continue;
    }
    const size_t size = std::min<size_t>(section.Misc.VirtualSize, image_size - section.VirtualAddress);
    auto* const begin = reinterpret_cast<uint8_t*>(provider) + section.VirtualAddress;
    for (size_t offset = 0u; offset + table_bytes <= size; offset += sizeof(uintptr_t)) {
      auto* const table = reinterpret_cast<uintptr_t*>(begin + offset);
      if (!TemporalDescriptorMatches(provider, profile, profile.slot, table[profile.slot])) continue;
      bool all = true;
      for (uint32_t slot = 0u; slot < profile.kernel_count && all; ++slot) {
        all = slot == profile.slot || TemporalDescriptorMatches(provider, profile, slot, table[slot]);
      }
      if (!all) continue;
      *count += 1u;
      found = reinterpret_cast<void**>(&table[profile.slot]);
    }
  }
  return (*count == 1u ? found : nullptr);
}

// fatbin: a copy of the source (FATBIN_SOURCE_BYTES) in a FATBIN_OUTPUT_CAPACITY buffer. Its sm_89 entry becomes the
// rewritten PTX, uncompressed; entries after it are dropped (as in the verified output). Returns the new size, or 0
// with *failure set.
inline size_t BuildTemporalFatbin(uint8_t* fatbin, std::string* failure) {
  const auto entry_matches = [fatbin](const FatbinEntry& entry, uint64_t flags) {
    const uint8_t* const header = fatbin + entry.offset;
    return ReadValue<uint16_t>(header) == 1u && ReadValue<uint32_t>(header + 4) == ENTRY_HEADER_BYTES
           && ReadValue<uint64_t>(header + 8) == entry.payload && ReadValue<uint32_t>(header + 16) == entry.compressed
           && ReadValue<uint32_t>(header + 28) == entry.arch && ReadValue<uint64_t>(header + 40) == flags
           && ReadValue<uint64_t>(header + 56) == entry.raw;
  };
  if (ReadValue<uint32_t>(fatbin) != FATBIN_MAGIC || ReadValue<uint16_t>(fatbin + 6) != FATBIN_HEADER_BYTES
      || ReadValue<uint64_t>(fatbin + 8) + FATBIN_HEADER_BYTES != FATBIN_SOURCE_BYTES
      || !entry_matches(SM120_ENTRY, ENTRY_FLAGS_COMPRESSED) || !entry_matches(SM89_ENTRY, ENTRY_FLAGS_COMPRESSED)) {
    *failure = "fatbin layout";
    return 0u;
  }
  std::vector<uint8_t> scratch(SM89_ENTRY.raw);
  uint8_t* const destination = fatbin + SM89_ENTRY.offset + ENTRY_HEADER_BYTES;
  if (!DecompressNvidiaLz(destination, SM89_ENTRY.compressed, scratch.data(), scratch.size())) {
    *failure = "sm_89 decompression";
    return 0u;
  }
  if (Sha256(scratch.data(), scratch.size()) != PTX_SOURCE_SHA) {
    *failure = "sm_89 PTX hash";
    return 0u;
  }
  const std::string_view ptx(reinterpret_cast<const char*>(scratch.data()), scratch.size());
  const size_t label = ptx.find(PTX_JOIN_LABEL);
  const size_t label_end = (label != std::string_view::npos ? ptx.find('\n', label) : std::string_view::npos);
  if (label_end == std::string_view::npos || ptx.find(PTX_JOIN_LABEL, label + 1u) != std::string_view::npos) {
    *failure = "PTX join label";
    return 0u;
  }
  const size_t insertion = label_end + 1u;
  std::array<size_t, PTX_MIDPOINT_COUNT> midpoints = {};
  size_t midpoint_count = 0u;
  for (size_t at = ptx.find(PTX_MIDPOINT); at != std::string_view::npos; at = ptx.find(PTX_MIDPOINT, at + 1u)) {
    const size_t newline = ptx.rfind('\n', at);
    const size_t line = (newline == std::string_view::npos ? 0u : newline + 1u);
    if (at + PTX_MIDPOINT.size() >= ptx.size() || ptx[at + PTX_MIDPOINT.size()] != ';'
        || !ptx.substr(line, at - line).starts_with(PTX_MULTIPLY)) {
      continue;
    }
    if (midpoint_count == midpoints.size() || at <= insertion) {
      *failure = "PTX midpoint count";
      return 0u;
    }
    midpoints[midpoint_count++] = at;
  }
  if (midpoint_count != midpoints.size()) {
    *failure = "PTX midpoint count";
    return 0u;
  }
  size_t written = 0u;
  const auto append = [&](std::string_view text) {
    std::memcpy(destination + written, text.data(), text.size());
    written += text.size();
  };
  append(ptx.substr(0u, insertion));
  append(PTX_TEMPORAL_INPUT);
  size_t source = insertion;
  for (size_t index = 0u; index < midpoints.size(); ++index) {
    append(ptx.substr(source, midpoints[index] - source));
    append(index < midpoints.size() / 2u ? PTX_CURRENT_TO_PREVIOUS : PTX_PREVIOUS_TO_CURRENT);
    source = midpoints[index] + PTX_MIDPOINT.size();
  }
  append(ptx.substr(source));
  const size_t padded = (written + 7u) & ~size_t{7};
  std::memset(destination + written, 0, padded - written);
  uint8_t* const sm89 = fatbin + SM89_ENTRY.offset;
  WriteValue<uint64_t>(sm89 + 8, padded);
  WriteValue<uint32_t>(sm89 + 16, 0u);
  WriteValue<uint64_t>(sm89 + 40, ENTRY_FLAGS_UNCOMPRESSED);
  WriteValue<uint64_t>(sm89 + 56, 0u);
  const size_t total = SM89_ENTRY.offset + ENTRY_HEADER_BYTES + padded;
  WriteValue<uint64_t>(fatbin + 8, total - FATBIN_HEADER_BYTES);
  return total;
}

// Points the provider's temporal-kernel registration at a verified rewritten copy of its fatbin. Present thread, outside
// the loader lock, before DLSS-G first turns on (the provider compiles its kernels when the feature is created). On
// success the provider is pinned (never reloaded unpatched) and the copy is never freed: the provider keeps reading it.
// *detail: version, table entry and sizes, or why it did not apply.
inline PatchState PatchTemporalKernel(HMODULE provider, std::string* detail) {
  std::array<uint16_t, 4> version = {};
  if (provider == nullptr || !ModuleFileVersion(provider, &version)) {
    *detail = "no provider version";
    return (provider == nullptr ? PatchState::NOT_LOADED : PatchState::NO_SITE);
  }
  const std::string version_text = ModuleVersion(provider);
  const bool v310_9 = version[0] == 310u && version[1] == 9u && (version[2] == 0u || version[2] == 1u);
  const bool v310_9_16 = version[0] == 310u && version[1] == 9u && version[2] == 16u;
  if (!v310_9 && !v310_9_16) {
    *detail = std::format("no midpoint profile for provider {}", version_text);
    return PatchState::NO_SITE;
  }
  const TemporalProfile& profile = (v310_9_16 ? TEMPORAL_310_9_16 : TEMPORAL_310_9);
  uint32_t count = 0u;
  void** const entry = FindTemporalDescriptor(provider, profile, &count);
  if (entry == nullptr) {
    *detail = std::format("provider {}: {} temporal kernel tables", version_text, count);
    return (count == 0u ? PatchState::NO_SITE : PatchState::AMBIGUOUS);
  }
  const auto entry_rva = reinterpret_cast<uintptr_t>(entry) - reinterpret_cast<uintptr_t>(provider);
  const auto failure_detail = [&](const std::string& reason) {
    return std::format("provider {} entry rva 0x{:x}: {}", version_text, entry_rva, reason);
  };
  MEMORY_BASIC_INFORMATION memory = {};
  const SIZE_T queried = VirtualQuery(entry, &memory, sizeof(memory));
  const DWORD entry_protection = memory.Protect & 0xFFu;
  if (queried != sizeof(memory) || memory.State != MEM_COMMIT || memory.Type != MEM_IMAGE
      || memory.AllocationBase != provider
      || (entry_protection != PAGE_READONLY && entry_protection != PAGE_EXECUTE_READ)) {
    *detail = failure_detail("table entry not read-only image memory");
    return PatchState::FAILED;
  }
  auto* const original = static_cast<uint8_t*>(*entry);
  const uintptr_t source = ReadValue<uintptr_t>(original + 0x08);
  const uint32_t supplied = ReadValue<uint32_t>(original + 0x10);
  if (supplied == 0u) {
    *detail = failure_detail("descriptor not filled yet");
    return PatchState::NOT_READY;
  }
  if (supplied != FATBIN_SOURCE_BYTES) {
    *detail = failure_detail(std::format("descriptor size {}", supplied));
    return PatchState::FAILED;
  }
  auto* const block = static_cast<uint8_t*>(VirtualAlloc(nullptr, DESCRIPTOR_BYTES + FATBIN_OUTPUT_CAPACITY,
                                                        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  if (block == nullptr) {
    *detail = failure_detail("allocation");
    return PatchState::FAILED;
  }
  std::memcpy(block, original, DESCRIPTOR_BYTES);
  uint8_t* const fatbin = block + DESCRIPTOR_BYTES;
  std::memcpy(fatbin, reinterpret_cast<const uint8_t*>(source), FATBIN_SOURCE_BYTES);
  std::string failure;
  size_t output = 0u;
  if (Sha256(fatbin, FATBIN_SOURCE_BYTES) != FATBIN_SOURCE_SHA) {
    failure = "source fatbin hash";
  } else {
    output = BuildTemporalFatbin(fatbin, &failure);
  }
  if (output != 0u && (output != FATBIN_OUTPUT_BYTES || Sha256(fatbin, output) != FATBIN_OUTPUT_SHA)) {
    failure = "output fatbin hash";
    output = 0u;
  }
  if (output == 0u) {
    VirtualFree(block, 0, MEM_RELEASE);
    *detail = failure_detail(failure);
    return PatchState::FAILED;
  }
  WriteValue<uintptr_t>(block + 0x08, reinterpret_cast<uintptr_t>(fatbin));
  WriteValue<uint32_t>(block + 0x10, static_cast<uint32_t>(output));
  DWORD ignored = 0u;
  if (VirtualProtect(block, DESCRIPTOR_BYTES + FATBIN_OUTPUT_CAPACITY, PAGE_READONLY, &ignored) == FALSE) {
    VirtualFree(block, 0, MEM_RELEASE);
    *detail = failure_detail("protect copy");
    return PatchState::FAILED;
  }
  HMODULE pinned = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(provider), &pinned) == FALSE) {
    VirtualFree(block, 0, MEM_RELEASE);
    *detail = failure_detail("pin");
    return PatchState::FAILED;
  }
  DWORD old_protection = 0u;
  bool visible = false;
  if (VirtualProtect(entry, sizeof(void*), PAGE_READWRITE, &old_protection) != FALSE) {
    auto* const slot = reinterpret_cast<void* volatile*>(entry);
    if (*slot == original) {
      // An interlocked write does not fault a shared copy-on-write image page private on every Windows build; a
      // same-value ordinary write does. The change itself is one compare-exchange (the provider only reads it).
      *slot = original;
      visible = InterlockedCompareExchangePointer(slot, block, original) == original;
    }
    DWORD ignored_protection = 0u;
    VirtualProtect(entry, sizeof(void*), old_protection, &ignored_protection);
  }
  if (!visible || *entry != block) {
    if (!visible) {
      VirtualFree(block, 0, MEM_RELEASE);
    }
    *detail = failure_detail("publish");
    return PatchState::FAILED;
  }
  *detail = std::format("provider {} slot {} entry rva 0x{:x}, fatbin {} -> {} bytes", version_text, profile.slot,
                        entry_rva, FATBIN_SOURCE_BYTES, output);
  return PatchState::PATCHED;
}

}  // namespace falcom_framegen::mfg
