#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./material_copies.hpp"
#include "./options.hpp"
#include "./outline_fade.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::film_grain {

inline constexpr std::size_t COLLECTION_OFFSET = 0x30u;
inline constexpr std::size_t SERIAL_OFFSET = 0x10u;

struct State {
  outline_fade::CollectionSetScalarFn setter = nullptr;
  reshade::api::device* device = nullptr;
  uint64_t collection_name = 0u;
  uint64_t strength_name = 0u;
  uint8_t* instance = nullptr;
  int32_t instance_index = 0;
  int32_t instance_serial = 0;
  uint64_t instance_name = 0u;
  float wanted = 0.f;
  bool last_off = false;
  bool installed = false;
};
inline State state;

inline bool __fastcall HookCollectionSetScalar(void* instance, uint64_t name, float value) {
  if (name != state.strength_name) {
    return state.setter(instance, name, value);
  }
  uint8_t* const object = static_cast<uint8_t*>(instance);
  if (object == nullptr) {
    return state.setter(instance, name, value);
  }
  const uint8_t* const collection =
      material_copies::ReadAt<const uint8_t*>(object, COLLECTION_OFFSET);
  if (collection == nullptr
      || material_copies::ReadAt<uint64_t>(collection, outline_fade::OBJECT_NAME_OFFSET)
             != state.collection_name) {
    return state.setter(instance, name, value);
  }

  state.instance = object;
  state.instance_index =
      material_copies::ReadAt<int32_t>(object, outline_fade::OBJECT_INDEX_OFFSET);
  state.instance_serial = 0;
  if (const uint8_t* item = game_objects::GetItemByIndex(state.instance_index); item != nullptr) {
    state.instance_serial = material_copies::ReadAt<int32_t>(item, SERIAL_OFFSET);
  }
  state.instance_name =
      material_copies::ReadAt<uint64_t>(object, outline_fade::OBJECT_NAME_OFFSET);
  state.wanted = value;

  if (options::film_grain == 0.f) {
    return state.setter(instance, name, 0.f);
  }
  return state.setter(instance, name, value);
}

inline void OnGameTick() {
  if (!state.installed) return;
  const bool off = options::film_grain == 0.f;
  if (off == state.last_off) return;
  state.last_off = off;
  if (state.instance == nullptr
      || !outline_fade::IsAliveNamed(
          state.instance, state.instance_index, state.instance_serial, state.instance_name)) {
    return;
  }
  state.setter(state.instance, state.strength_name, off ? 0.f : state.wanted);
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    if (!game_objects::Initialize()) {
      renodx::utils::log::w(
          "fate-extra film_grain: game objects unavailable; Film Grain unavailable.");
      return;
    }
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra film_grain: main module .text section is unavailable; "
          "Film Grain unavailable.");
      return;
    }
    const uint8_t* const collection_set_scalar = pattern_scan::FindUniquePattern(
        text.begin, text.size, outline_fade::COLLECTION_SET_SCALAR_PATTERN);
    if (collection_set_scalar == nullptr) {
      renodx::utils::log::w(
          "fate-extra film_grain: pattern was not found; Film Grain unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(
            text, collection_set_scalar, outline_fade::COLLECTION_SET_SCALAR_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra film_grain: fields do not match; Film Grain unavailable.");
      return;
    }
    state.collection_name = game_objects::MakeName(L"MPC_PPMGlobalParameter");
    state.strength_name = game_objects::MakeName(L"GrainStrenght");
    if (state.collection_name == 0u || state.strength_name == 0u) {
      renodx::utils::log::w(
          "fate-extra film_grain: names are unavailable; Film Grain unavailable.");
      return;
    }
    state.setter = reinterpret_cast<outline_fade::CollectionSetScalarFn>(
        const_cast<uint8_t*>(collection_set_scalar));
  }

  if (state.setter == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.setter, &HookCollectionSetScalar),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.setter = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra film_grain: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.setter != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.setter, &HookCollectionSetScalar),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra film_grain: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the scan results for the next device.
  state.instance = nullptr;
  state.instance_index = 0;
  state.instance_serial = 0;
  state.instance_name = 0u;
  state.wanted = 0.f;
  state.last_off = false;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::film_grain
