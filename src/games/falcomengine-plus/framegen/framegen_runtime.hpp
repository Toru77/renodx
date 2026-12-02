#pragma once

// Locates, verifies and loads the frame generation runtimes (NVIDIA Streamline, AMD FidelityFX loader) from the
// directory of the module that contains this code: the add-on in the game, or the probe executable. Runtimes are never
// unloaded once loaded; Streamline must not be unloaded from DllMain, where the loader lock is held.

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>

#include "./nvidia/streamline/include/sl.h"
// sl_security.h defines _UNICODE and UNICODE unconditionally; restore the includer's state afterwards.
#ifndef _UNICODE
#define FALCOM_FRAMEGEN_RESTORE_UNICODE
#endif
#ifndef UNICODE
#define FALCOM_FRAMEGEN_RESTORE_WIN32_UNICODE
#endif
#include "./nvidia/streamline/include/sl_security.h"
#ifdef FALCOM_FRAMEGEN_RESTORE_UNICODE
#undef _UNICODE
#undef FALCOM_FRAMEGEN_RESTORE_UNICODE
#endif
#ifdef FALCOM_FRAMEGEN_RESTORE_WIN32_UNICODE
#undef UNICODE
#undef FALCOM_FRAMEGEN_RESTORE_WIN32_UNICODE
#endif

#include <Softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include "./amd/ffx/api/include/ffx_api.h"
#include "./amd/ffx/framegeneration/include/ffx_framegeneration.h"

namespace falcom_framegen {

inline constexpr std::wstring_view NVIDIA_SIGNER = L"NVIDIA Corporation";
// Subject CN of AMD's FidelityFX DLL certificate (FSR SDK 2.4.0: loader 2.3.0.4555, framegeneration 4.0.2.4555).
inline constexpr std::wstring_view AMD_SIGNER = L"Advanced Micro Devices";
inline constexpr const wchar_t* STREAMLINE_INTERPOSER_FILE = L"sl.interposer.dll";
// Streamline verifies its plugins itself; they are checked for presence so a missing one is reported by name.
inline constexpr std::array<const wchar_t*, 5> STREAMLINE_PLUGIN_FILES = {
    L"sl.common.dll", L"sl.dlss_g.dll", L"sl.reflex.dll", L"sl.pcl.dll", L"nvngx_dlssg.dll"};
inline constexpr const char* STREAMLINE_PROJECT_ID = "9f1c3a52-6d0e-4b8a-a7c4-2e5b8d1f6034";
inline constexpr const wchar_t* FFX_LOADER_FILE = L"amd_fidelityfx_loader_dx12.dll";
inline constexpr std::array<const wchar_t*, 1> FFX_PROVIDER_FILES = {L"amd_fidelityfx_framegeneration_dx12.dll"};

// A runtime is usable only when failure is empty.
struct StreamlineRuntime {
  HMODULE module = nullptr;
  PFun_slInit* init = nullptr;
  PFun_slShutdown* shutdown = nullptr;
  PFun_slSetD3DDevice* set_d3d_device = nullptr;
  PFun_slIsFeatureSupported* is_feature_supported = nullptr;
  PFun_slGetFeatureFunction* get_feature_function = nullptr;
  PFun_slUpgradeInterface* upgrade_interface = nullptr;
  PFun_slGetNativeInterface* get_native_interface = nullptr;
  PFun_slGetNewFrameToken* get_new_frame_token = nullptr;
  PFun_slSetConstants* set_constants = nullptr;
  PFun_slSetTagForFrame* set_tag_for_frame = nullptr;
  std::filesystem::path directory;
  std::string failure;
};

struct FfxRuntime {
  HMODULE module = nullptr;
  PfnFfxCreateContext create_context = nullptr;
  PfnFfxDestroyContext destroy_context = nullptr;
  PfnFfxQuery query = nullptr;
  PfnFfxConfigure configure = nullptr;
  PfnFfxDispatch dispatch = nullptr;
  std::filesystem::path directory;
  std::string failure;
};

inline std::string ToUtf8(std::wstring_view text) {
  if (text.empty()) return {};
  const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  if (length <= 0) return {};
  std::string utf8(static_cast<size_t>(length), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), length, nullptr, nullptr);
  return utf8;
}

// The runtime DLLs live next to the module that contains this code (Q2). A non-empty override_directory (the probe's
// --dll-dir) replaces it. Returns an absolute, normalized path, or an empty path when it cannot be resolved.
inline std::filesystem::path ResolveRuntimeDirectory(const std::filesystem::path& override_directory) {
  if (!override_directory.empty()) {
    std::error_code absolute_error;
    return std::filesystem::absolute(override_directory, absolute_error).lexically_normal();
  }
  HMODULE module = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&ResolveRuntimeDirectory), &module)
      == FALSE) {
    return {};
  }
  std::array<wchar_t, 32768> module_path = {};
  const DWORD length = GetModuleFileNameW(module, module_path.data(), static_cast<DWORD>(module_path.size()));
  if (length == 0u || length >= module_path.size()) return {};
  return std::filesystem::path(module_path.data()).parent_path();
}

// Authenticode check before a runtime DLL is loaded: the embedded signature must verify (no network revocation fetch)
// and the leaf signer's display name must equal expected_signer. Writes "missing <file>" or "signature invalid <file>
// trust=... signer='...'" to failure.
inline bool VerifySignedBy(const std::filesystem::path& file_path, std::wstring_view expected_signer, std::string* failure) {
  const std::string file_name = ToUtf8(file_path.filename().wstring());
  std::error_code exists_error;
  if (!std::filesystem::exists(file_path, exists_error)) {
    *failure = std::format("missing {}", file_name);
    return false;
  }
  WINTRUST_FILE_INFO file_info = {
      .cbStruct = sizeof(WINTRUST_FILE_INFO),
      .pcwszFilePath = file_path.c_str(),
      .hFile = nullptr,
      .pgKnownSubject = nullptr,
  };
  WINTRUST_DATA trust_data = {};
  trust_data.cbStruct = sizeof(WINTRUST_DATA);
  trust_data.dwUIChoice = WTD_UI_NONE;
  trust_data.fdwRevocationChecks = WTD_REVOKE_NONE;
  trust_data.dwUnionChoice = WTD_CHOICE_FILE;
  trust_data.pFile = &file_info;
  trust_data.dwStateAction = WTD_STATEACTION_VERIFY;
  trust_data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
  GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  const LONG trust_result = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &policy, &trust_data);
  std::wstring signer;
  if (trust_result == ERROR_SUCCESS) {
    CRYPT_PROVIDER_DATA* provider_data = WTHelperProvDataFromStateData(trust_data.hWVTStateData);
    CRYPT_PROVIDER_SGNR* provider_signer =
        (provider_data != nullptr ? WTHelperGetProvSignerFromChain(provider_data, 0u, FALSE, 0u) : nullptr);
    if (provider_signer != nullptr && provider_signer->csCertChain > 0u && provider_signer->pasCertChain[0].pCert != nullptr) {
      std::array<wchar_t, 256> signer_name = {};
      CertGetNameStringW(provider_signer->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0u, nullptr,
                         signer_name.data(), static_cast<DWORD>(signer_name.size()));
      signer = signer_name.data();
    }
  }
  trust_data.dwStateAction = WTD_STATEACTION_CLOSE;
  WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &policy, &trust_data);
  if (trust_result == ERROR_SUCCESS && signer == expected_signer) return true;
  *failure = std::format("signature invalid {} trust=0x{:08x} signer='{}'", file_name,
                         static_cast<uint32_t>(trust_result), ToUtf8(signer));
  return false;
}

// Loads a DLL by full path with its own directory first in its dependency search. Rejects the result when a module of
// the same name loaded earlier from another directory was returned instead. Never changes the process DLL search
// (no SetDllDirectory, SetDefaultDllDirectories or AddDllDirectory).
inline HMODULE LoadModuleFromPath(const std::filesystem::path& file_path, std::string* failure) {
  HMODULE module = LoadLibraryExW(file_path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (module == nullptr) {
    const DWORD load_error = GetLastError();
    *failure = std::format("load failed {} error={}", ToUtf8(file_path.filename().wstring()), load_error);
    return nullptr;
  }
  std::array<wchar_t, 32768> loaded_path = {};
  const DWORD loaded_length = GetModuleFileNameW(module, loaded_path.data(), static_cast<DWORD>(loaded_path.size()));
  if (loaded_length == 0u || loaded_length >= loaded_path.size() || _wcsicmp(file_path.c_str(), loaded_path.data()) != 0) {
    FreeLibrary(module);
    *failure = std::format("loaded path mismatch {}", ToUtf8(loaded_path.data()));
    return nullptr;
  }
  return module;
}

// Verifies sl.interposer.dll twice (Authenticode check above and Streamline's own embedded-signature check),
// loads it by full path and calls slInit with the runtime directory as the only plugin path.
inline StreamlineRuntime LoadStreamline(const std::filesystem::path& dll_directory, sl::PFun_LogMessageCallback* log_callback,
                                        sl::LogLevel log_level) {
  StreamlineRuntime runtime = {.directory = ResolveRuntimeDirectory(dll_directory)};
  if (runtime.directory.empty()) {
    runtime.failure = "runtime directory unavailable";
    return runtime;
  }
  for (const wchar_t* plugin_file : STREAMLINE_PLUGIN_FILES) {
    std::error_code exists_error;
    if (!std::filesystem::exists(runtime.directory / plugin_file, exists_error)) {
      runtime.failure = std::format("missing {}", ToUtf8(plugin_file));
      return runtime;
    }
  }
  const std::filesystem::path interposer_path = runtime.directory / STREAMLINE_INTERPOSER_FILE;
  if (!VerifySignedBy(interposer_path, NVIDIA_SIGNER, &runtime.failure)) return runtime;
  if (!sl::security::verifyEmbeddedSignature(interposer_path.c_str())) {
    runtime.failure = "signature invalid sl.interposer.dll (streamline check)";
    return runtime;
  }
  runtime.module = LoadModuleFromPath(interposer_path, &runtime.failure);
  if (runtime.module == nullptr) return runtime;
  runtime.init = reinterpret_cast<PFun_slInit*>(GetProcAddress(runtime.module, "slInit"));
  runtime.shutdown = reinterpret_cast<PFun_slShutdown*>(GetProcAddress(runtime.module, "slShutdown"));
  runtime.set_d3d_device = reinterpret_cast<PFun_slSetD3DDevice*>(GetProcAddress(runtime.module, "slSetD3DDevice"));
  runtime.is_feature_supported = reinterpret_cast<PFun_slIsFeatureSupported*>(GetProcAddress(runtime.module, "slIsFeatureSupported"));
  runtime.get_feature_function = reinterpret_cast<PFun_slGetFeatureFunction*>(GetProcAddress(runtime.module, "slGetFeatureFunction"));
  runtime.upgrade_interface = reinterpret_cast<PFun_slUpgradeInterface*>(GetProcAddress(runtime.module, "slUpgradeInterface"));
  runtime.get_native_interface = reinterpret_cast<PFun_slGetNativeInterface*>(GetProcAddress(runtime.module, "slGetNativeInterface"));
  runtime.get_new_frame_token = reinterpret_cast<PFun_slGetNewFrameToken*>(GetProcAddress(runtime.module, "slGetNewFrameToken"));
  runtime.set_constants = reinterpret_cast<PFun_slSetConstants*>(GetProcAddress(runtime.module, "slSetConstants"));
  runtime.set_tag_for_frame = reinterpret_cast<PFun_slSetTagForFrame*>(GetProcAddress(runtime.module, "slSetTagForFrame"));
  if (runtime.init == nullptr || runtime.shutdown == nullptr || runtime.set_d3d_device == nullptr
      || runtime.is_feature_supported == nullptr || runtime.get_feature_function == nullptr
      || runtime.upgrade_interface == nullptr || runtime.get_native_interface == nullptr
      || runtime.get_new_frame_token == nullptr || runtime.set_constants == nullptr
      || runtime.set_tag_for_frame == nullptr) {
    runtime.failure = "missing export in sl.interposer.dll";
    return runtime;
  }
  const std::wstring plugin_directory = runtime.directory.wstring();
  std::array<const wchar_t*, 1> plugin_paths = {plugin_directory.c_str()};
  const std::array<sl::Feature, 3> features = {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
  sl::Preferences preferences = {};
  preferences.logLevel = log_level;
  preferences.pathsToPlugins = plugin_paths.data();
  preferences.numPathsToPlugins = static_cast<uint32_t>(plugin_paths.size());
  preferences.logMessageCallback = log_callback;
  // Manual hooking: Streamline only proxies the interfaces passed to slUpgradeInterface. No OTA downloads.
  preferences.flags = sl::PreferenceFlags::eUseManualHooking | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
  preferences.featuresToLoad = features.data();
  preferences.numFeaturesToLoad = static_cast<uint32_t>(features.size());
  preferences.engineVersion = "1.0";
  preferences.projectId = STREAMLINE_PROJECT_ID;
  const sl::Result init_result = runtime.init(preferences, sl::kSDKVersion);
  if (init_result != sl::Result::eOk) {
    runtime.failure = std::format("slInit result={}", static_cast<int>(init_result));
  }
  return runtime;
}

// Verifies the AMD signature on every provider and on the loader, then loads the loader by full path. With
// preload_providers the providers are loaded by full path first, so a bare-name load by the loader returns them: the
// locked fallback for a loader that does not search its own directory.
inline FfxRuntime LoadFfx(const std::filesystem::path& dll_directory, bool preload_providers) {
  FfxRuntime runtime = {.directory = ResolveRuntimeDirectory(dll_directory)};
  if (runtime.directory.empty()) {
    runtime.failure = "runtime directory unavailable";
    return runtime;
  }
  for (const wchar_t* provider_file : FFX_PROVIDER_FILES) {
    const std::filesystem::path provider_path = runtime.directory / provider_file;
    if (!VerifySignedBy(provider_path, AMD_SIGNER, &runtime.failure)) return runtime;
    if (preload_providers && LoadModuleFromPath(provider_path, &runtime.failure) == nullptr) return runtime;
  }
  const std::filesystem::path loader_path = runtime.directory / FFX_LOADER_FILE;
  if (!VerifySignedBy(loader_path, AMD_SIGNER, &runtime.failure)) return runtime;
  runtime.module = LoadModuleFromPath(loader_path, &runtime.failure);
  if (runtime.module == nullptr) return runtime;
  runtime.create_context = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(runtime.module, "ffxCreateContext"));
  runtime.destroy_context = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(runtime.module, "ffxDestroyContext"));
  runtime.query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(runtime.module, "ffxQuery"));
  runtime.configure = reinterpret_cast<PfnFfxConfigure>(GetProcAddress(runtime.module, "ffxConfigure"));
  runtime.dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(runtime.module, "ffxDispatch"));
  if (runtime.create_context == nullptr || runtime.destroy_context == nullptr || runtime.query == nullptr
      || runtime.configure == nullptr || runtime.dispatch == nullptr) {
    runtime.failure = "missing export in amd_fidelityfx_loader_dx12.dll";
  }
  return runtime;
}

// The FFX frame interpolation swapchain calls the frame generation callback, possibly on its own thread. It is forwarded
// to ffxDispatch on the frame generation context (as AMD's samples do) and counted (M5 probe, add-on M6).
struct FfxDispatchCounter {
  PfnFfxDispatch dispatch = nullptr;
  ffxContext* context = nullptr;
  std::atomic<uint64_t> dispatched{0u};
  std::atomic<uint64_t> generated{0u};  // Sum of numGeneratedFrames over successful dispatches (output frame rate).
  std::atomic<uint64_t> failed{0u};
  std::atomic<uint32_t> first_failure{FFX_API_RETURN_OK};
};

inline ffxReturnCode_t ForwardFrameGenerationDispatch(ffxDispatchDescFrameGeneration* params, void* user_context) {
  auto* const counter = static_cast<FfxDispatchCounter*>(user_context);
  const ffxReturnCode_t dispatch_result = counter->dispatch(counter->context, &params->header);
  if (dispatch_result == FFX_API_RETURN_OK) {
    counter->dispatched.fetch_add(1u, std::memory_order_relaxed);
    counter->generated.fetch_add(params->numGeneratedFrames, std::memory_order_relaxed);
  } else {
    uint32_t expected = FFX_API_RETURN_OK;
    counter->first_failure.compare_exchange_strong(expected, dispatch_result);
    counter->failed.fetch_add(1u, std::memory_order_relaxed);
  }
  return dispatch_result;
}

}  // namespace falcom_framegen
