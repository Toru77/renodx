#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"

namespace fate_extra::skip_intro_logos {

using ExecIsSkipLogoTitle = void(__fastcall*)(void* context, void* stack, void* result);

struct State {
  ExecIsSkipLogoTitle exec_is_skip_logo_title = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
};
inline State state;

inline void __fastcall HookExecIsSkipLogoTitle(void* context, void* stack, void* result) {
  state.exec_is_skip_logo_title(context, stack, result);
  if (options::skip_intro_logos != 0.f && result != nullptr) {
    *static_cast<uint8_t*>(result) = 1u;
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const HMODULE module = GetModuleHandleW(nullptr);
    if (module == nullptr) {
      renodx::utils::log::w(
          "fate-extra skip_intro_logos: main module is unavailable; Skip Intro Logos unavailable.");
      return;
    }
    const auto* const base = reinterpret_cast<const uint8_t*>(module);
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
      renodx::utils::log::w(
          "fate-extra skip_intro_logos: main module headers are invalid; Skip Intro Logos unavailable.");
      return;
    }
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
      renodx::utils::log::w(
          "fate-extra skip_intro_logos: main module headers are invalid; Skip Intro Logos unavailable.");
      return;
    }
    const IMAGE_SECTION_HEADER* text_section = nullptr;
    const IMAGE_SECTION_HEADER* rdata_section = nullptr;
    const auto* const sections = IMAGE_FIRST_SECTION(nt);
    for (WORD index = 0u; index < nt->FileHeader.NumberOfSections; ++index) {
      const IMAGE_SECTION_HEADER& section = sections[index];
      if (std::memcmp(section.Name, ".text", 5) == 0) {
        text_section = &section;
      } else if (std::memcmp(section.Name, ".rdata", 6) == 0) {
        rdata_section = &section;
      }
    }
    const std::size_t image_size = nt->OptionalHeader.SizeOfImage;
    if (text_section == nullptr || rdata_section == nullptr
        || text_section->VirtualAddress >= image_size
        || rdata_section->VirtualAddress >= image_size) {
      renodx::utils::log::w(
          "fate-extra skip_intro_logos: main module sections are unavailable; Skip Intro Logos unavailable.");
      return;
    }

    const uint8_t* const text_begin = base + text_section->VirtualAddress;
    const uintptr_t text_begin_address = reinterpret_cast<uintptr_t>(text_begin);
    const uintptr_t text_end_address = text_begin_address
        + std::min<std::size_t>(text_section->Misc.VirtualSize, image_size - text_section->VirtualAddress);
    const uint8_t* const rdata_begin = base + rdata_section->VirtualAddress;
    const std::size_t rdata_size =
        std::min<std::size_t>(rdata_section->Misc.VirtualSize, image_size - rdata_section->VirtualAddress);

    constexpr char EXEC_NAME[] = "IsSkipLogoTitle";
    const uint8_t* name_match = nullptr;
    for (std::size_t offset = 0u; offset + sizeof(EXEC_NAME) <= rdata_size; ++offset) {
      if (std::memcmp(rdata_begin + offset, EXEC_NAME, sizeof(EXEC_NAME)) != 0) continue;
      if (name_match != nullptr) {
        renodx::utils::log::w(
            "fate-extra skip_intro_logos: IsSkipLogoTitle name is ambiguous; Skip Intro Logos unavailable.");
        return;
      }
      name_match = rdata_begin + offset;
    }
    if (name_match == nullptr) {
      renodx::utils::log::w(
          "fate-extra skip_intro_logos: IsSkipLogoTitle name was not found; Skip Intro Logos unavailable.");
      return;
    }
    const uintptr_t str_va = reinterpret_cast<uintptr_t>(name_match);

    // UFunction exec prologue: mov rax, [rdx + 0x20] loads FFrame::Code.
    constexpr std::array<uint8_t, 4> EXEC_PROLOGUE = {0x48, 0x8B, 0x42, 0x20};
    const uint8_t* exec_function = nullptr;
    for (std::size_t offset = 0u; offset + 2u * sizeof(uintptr_t) <= rdata_size; offset += 8u) {
      uintptr_t pair[2];
      std::memcpy(pair, rdata_begin + offset, sizeof(pair));
      if (pair[0] != str_va) continue;
      if (pair[1] < text_begin_address || pair[1] >= text_end_address) continue;
      if (text_end_address - pair[1] < EXEC_PROLOGUE.size()) continue;
      const auto* const candidate = reinterpret_cast<const uint8_t*>(pair[1]);
      if (std::memcmp(candidate, EXEC_PROLOGUE.data(), EXEC_PROLOGUE.size()) != 0) continue;
      if (exec_function != nullptr && exec_function != candidate) {
        renodx::utils::log::w(
            "fate-extra skip_intro_logos: multiple IsSkipLogoTitle candidates matched; Skip Intro Logos unavailable.");
        return;
      }
      exec_function = candidate;
    }
    if (exec_function == nullptr) {
      renodx::utils::log::w(
          "fate-extra skip_intro_logos: IsSkipLogoTitle exec function was not found; Skip Intro Logos unavailable.");
      return;
    }
    state.exec_is_skip_logo_title =
        reinterpret_cast<ExecIsSkipLogoTitle>(const_cast<uint8_t*>(exec_function));
  }

  if (state.exec_is_skip_logo_title == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.exec_is_skip_logo_title, &HookExecIsSkipLogoTitle),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.exec_is_skip_logo_title = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra skip_intro_logos: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.exec_is_skip_logo_title != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.exec_is_skip_logo_title, &HookExecIsSkipLogoTitle),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra skip_intro_logos: hook removal failed: ", error.what());
    return;
  }
  // The scan runs once per process, so keep the target for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::skip_intro_logos
