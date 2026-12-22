#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string_view>
#include <vector>
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#endif

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::font_setup {

using namespace std::string_view_literals;

using PrepareFont = int32_t(__fastcall*)(uint8_t* size, uint8_t pedantic);

inline constexpr std::size_t MAX_ENTRIES = 32u;
inline constexpr std::size_t METRICS_BYTES = 0x1Cu;
inline constexpr std::size_t SCALED_METRICS_BYTES = 0x30u;
inline constexpr std::size_t SETUP_STATE_BYTES = 0xA0u;

struct Key {
  const uint8_t* size_object = nullptr;
  const uint8_t* face = nullptr;
  const uint8_t* setup_program = nullptr;
  uint32_t setup_program_size = 0u;
  uint8_t pedantic = 0u;
  std::array<uint8_t, METRICS_BYTES> metrics = {};
  std::array<uint8_t, SCALED_METRICS_BYTES> scaled_metrics = {};
  std::array<uint8_t, 4> modes = {};
  uint32_t cvt_count = 0u;
  uint8_t* cvt = nullptr;
  uint16_t storage_count = 0u;
  uint8_t* storage = nullptr;
  uint16_t twilight_count = 0u;
  uint8_t* twilight_original = nullptr;
  uint8_t* twilight_current = nullptr;
  uint32_t function_count = 0u;
  uint8_t* functions = nullptr;
  uint32_t instruction_count = 0u;
  uint8_t* instructions = nullptr;
  uint32_t raw_cvt_count = 0u;
  const uint8_t* raw_cvt = nullptr;
  bool operator==(const Key& other) const = default;
};

struct Layout {
  std::size_t cvt = 0u;
  std::size_t storage = 0u;
  std::size_t twilight_original = 0u;
  std::size_t twilight_current = 0u;
  std::size_t functions = 0u;
  std::size_t instructions = 0u;
  std::size_t state = 0u;
  std::size_t raw_cvt = 0u;
};

struct Entry {
  bool valid = false;
  uint64_t age = 0u;
  Key key = {};
  Layout layout = {};
  std::vector<uint8_t> data;
};

struct State {
  std::shared_mutex mutex;
  PrepareFont prepare_font = nullptr;
  reshade::api::device* device = nullptr;
  std::array<Entry, MAX_ENTRIES> entries = {};
  uint64_t next_age = 0u;
  bool installed = false;
#ifdef FATE_EXTRA_TRACY
  uint64_t setups_run = 0u;
  uint64_t setups_reused = 0u;
  uint64_t setup_differences = 0u;
  bool difference_warned = false;
#endif
};
inline State state;

inline constexpr std::array<int, 25> PREPARE_FONT_PATTERN = {
    0x40, 0x53, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x28, 0x8B, 0x81, 0x98, 0x01, 0x00,
    0x00, 0x44, 0x0F, 0xB6, 0xF2, 0x48, 0x8B, 0xD9, 0x85, 0xC0, 0x79, 0x07,
};

inline constexpr std::array<int, 30> FONT_LOAD_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x44, 0x89, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x55,
    0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x40,
};

inline constexpr std::array<pattern_scan::ByteCheck, 15> PREPARE_FONT_CHECKS = {{
    {.offset = 0x26u, .bytes = "\x8B\x83\x9C\x01\x00\x00"sv},
    {.offset = 0x39u, .bytes = "\x48\x8B\x2B"sv},
    {.offset = 0x4Cu, .bytes = "\x44\x39\xBB\x34\x01\x00\x00"sv},
    {.offset = 0x60u, .bytes = "\x48\x8B\x85\xD8\x03\x00\x00"sv},
    {.offset = 0x6Cu, .bytes = "\x0F\xBF\x0C\x78"sv},
    {.offset = 0x75u, .bytes = "\x48\x8B\x8B\x38\x01\x00\x00"sv},
    {.offset = 0x7Eu, .bytes = "\x89\x04\xB9"sv},
    {.offset = 0x9Bu, .bytes = "\x66\x44\x3B\xBB\x5C\x01\x00\x00"sv},
    {.offset = 0xB4u, .bytes = "\x48\x8D\x0C\xC5\x00\x00\x00\x00"sv},
    {.offset = 0xBCu, .bytes = "\x48\x8B\x83\x60\x01\x00\x00"sv},
    {.offset = 0xD3u, .bytes = "\x48\x8B\x83\x68\x01\x00\x00"sv},
    {.offset = 0xF8u, .bytes = "\x66\x44\x3B\xBB\x40\x01\x00\x00"sv},
    {.offset = 0x110u, .bytes = "\x48\x8B\x83\x48\x01\x00\x00"sv},
    {.offset = 0x11Bu, .bytes = "\x44\x89\x3C\x88"sv},
    {.offset = 0x16Fu, .bytes = "\x89\x83\x30\x01\x00\x00"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 7> FONT_INIT_CHECKS = {{
    {.offset = 0x100u, .bytes = "\x89\x83\x98\x00\x00\x00"sv},
    {.offset = 0x10Du, .bytes = "\x89\x83\xAC\x00\x00\x00"sv},
    {.offset = 0x113u, .bytes = "\x41\x8D\x50\x18"sv},
    {.offset = 0x12Cu, .bytes = "\x8B\x86\xD0\x03\x00\x00"sv},
    {.offset = 0x179u, .bytes = "\x48\x89\x83\xA0\x00\x00\x00"sv},
    {.offset = 0x1A7u, .bytes = "\x41\x8D\x50\x18"sv},
    {.offset = 0x1B0u, .bytes = "\x48\x89\x83\xB0\x00\x00\x00"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 4> SETUP_PROGRAM_CHECKS = {{
    {.offset = 0x1Au, .bytes = "\x48\x8B\x99\x90\x01\x00\x00"sv},
    {.offset = 0x5Bu, .bytes = "\x48\x8B\x87\xC8\x03\x00\x00"sv},
    {.offset = 0x62u, .bytes = "\x8B\x8F\xC0\x03\x00\x00"sv},
    {.offset = 0x158u, .bytes = "\x89\x86\x94\x00\x00\x00"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 6> METRICS_COPY_CHECKS = {{
    {.offset = 0x78u, .bytes = "\x41\x8B\x80\x90\x00\x00\x00"sv},
    {.offset = 0x85u, .bytes = "\x41\x0F\x10\x40\x64"sv},
    {.offset = 0x91u, .bytes = "\x41\x0F\x10\x48\x74"sv},
    {.offset = 0x9Du, .bytes = "\xF2\x41\x0F\x10\x80\x84\x00\x00\x00"sv},
    {.offset = 0xAEu, .bytes = "\x49\x8B\x40\x40"sv},
    {.offset = 0xC9u, .bytes = "\x8B\x40\x18"sv},
}};

inline constexpr std::array<pattern_scan::ByteCheck, 4> FONT_LOAD_CHECKS = {{
    {.offset = 0x11Du, .bytes = "\x88\x87\x72\x03\x00\x00"sv},
    {.offset = 0x187u, .bytes = "\x44\x3A\xA7\x71\x03\x00\x00"sv},
    {.offset = 0x19Au, .bytes = "\x44\x3A\xB7\x76\x03\x00\x00"sv},
    {.offset = 0x1ADu, .bytes = "\x3A\x9F\x70\x03\x00\x00"sv},
}};

inline int32_t __fastcall HookPrepareFont(uint8_t* size, uint8_t pedantic) {
  if (size == nullptr) {
    return state.prepare_font(nullptr, pedantic);
  }

  bool original_called = false;
  int32_t original_result = 0;
  try {
    const std::unique_lock lock(state.mutex);
    const auto valid_region = [](std::size_t count, const void* pointer) {
      return (count == 0u) == (pointer == nullptr);
    };
    const auto call_original = [&]() -> int32_t {
      original_result = state.prepare_font(size, pedantic);
      original_called = true;
      return original_result;
    };
#ifdef FATE_EXTRA_TRACY
    const auto get_zone_text = [&]() -> std::string {
      const uint8_t* metrics = nullptr;
      std::memcpy(&metrics, size + 0x40, sizeof(metrics));
      if (metrics == nullptr) return {};
      uint16_t x_pixels = 0u;
      uint16_t y_pixels = 0u;
      std::memcpy(&x_pixels, metrics + 0x00, sizeof(x_pixels));
      std::memcpy(&y_pixels, metrics + 0x02, sizeof(y_pixels));
      return std::format("{}x{}", x_pixels, y_pixels);
    };
#endif
    const auto call_traced_original = [&]() -> int32_t {
#ifdef FATE_EXTRA_TRACY
      ZoneScopedN("Prepare font");
      const std::string text = get_zone_text();
      if (!text.empty()) {
        ZoneText(text.data(), text.size());
      }
      ++state.setups_run;
      TracyPlot("Font setups run", static_cast<int64_t>(state.setups_run));
#endif
      return call_original();
    };

    int32_t bytecode_ready = 0;
    int32_t cvt_ready = 0;
    std::memcpy(&bytecode_ready, size + 0x198, sizeof(bytecode_ready));
    std::memcpy(&cvt_ready, size + 0x19C, sizeof(cvt_ready));

    if (options::prepare_fonts_once == 0.f) {
      for (auto& entry : state.entries) {
        if (!entry.valid) continue;
        entry.valid = false;
        entry.key = {};
        entry.data.clear();
      }
      if (bytecode_ready < 0 || (bytecode_ready == 0 && cvt_ready < 0)) {
        return call_traced_original();
      }
      return call_original();
    }

    const auto build_key = [&]() -> std::optional<Key> {
      Key key = {};
      key.size_object = size;
      key.pedantic = pedantic;

      const uint8_t* face = nullptr;
      std::memcpy(&face, size + 0x00, sizeof(face));
      if (face == nullptr) return std::nullopt;
      key.face = face;

      const uint8_t* context = nullptr;
      std::memcpy(&context, size + 0x190, sizeof(context));
      if (context == nullptr) return std::nullopt;

      const uint8_t* setup_program = nullptr;
      uint32_t setup_program_size = 0u;
      std::memcpy(&setup_program, face + 0x3C8, sizeof(setup_program));
      std::memcpy(&setup_program_size, face + 0x3C0, sizeof(setup_program_size));
      if (setup_program == nullptr || setup_program_size == 0u) return std::nullopt;
      key.setup_program = setup_program;
      key.setup_program_size = setup_program_size;

      const uint8_t* metrics = nullptr;
      std::memcpy(&metrics, size + 0x40, sizeof(metrics));
      if (metrics == nullptr) return std::nullopt;
      std::memcpy(key.metrics.data(), metrics, key.metrics.size());
      std::memcpy(key.scaled_metrics.data(), size + 0x64, key.scaled_metrics.size());
      key.modes = {context[0x370], context[0x371], context[0x372], context[0x376]};

      std::memcpy(&key.cvt_count, size + 0x134, sizeof(key.cvt_count));
      std::memcpy(&key.cvt, size + 0x138, sizeof(key.cvt));
      if (!valid_region(key.cvt_count, key.cvt)) return std::nullopt;

      std::memcpy(&key.storage_count, size + 0x140, sizeof(key.storage_count));
      std::memcpy(&key.storage, size + 0x148, sizeof(key.storage));
      if (!valid_region(key.storage_count, key.storage)) return std::nullopt;

      std::memcpy(&key.twilight_count, size + 0x15C, sizeof(key.twilight_count));
      std::memcpy(&key.twilight_original, size + 0x160, sizeof(key.twilight_original));
      std::memcpy(&key.twilight_current, size + 0x168, sizeof(key.twilight_current));
      if (!valid_region(key.twilight_count, key.twilight_original)
          || !valid_region(key.twilight_count, key.twilight_current)) {
        return std::nullopt;
      }

      std::memcpy(&key.function_count, size + 0x98, sizeof(key.function_count));
      std::memcpy(&key.functions, size + 0xA0, sizeof(key.functions));
      if (!valid_region(key.function_count, key.functions)) return std::nullopt;

      std::memcpy(&key.instruction_count, size + 0xAC, sizeof(key.instruction_count));
      std::memcpy(&key.instructions, size + 0xB0, sizeof(key.instructions));
      if (!valid_region(key.instruction_count, key.instructions)) return std::nullopt;

      std::memcpy(&key.raw_cvt_count, face + 0x3D0, sizeof(key.raw_cvt_count));
      std::memcpy(&key.raw_cvt, face + 0x3D8, sizeof(key.raw_cvt));
      if (!valid_region(key.raw_cvt_count, key.raw_cvt)) return std::nullopt;

      return key;
    };

    const auto store_entry = [&](const Key& key) {
      const std::size_t cvt_bytes = static_cast<std::size_t>(key.cvt_count) * sizeof(int32_t);
      const std::size_t storage_bytes = static_cast<std::size_t>(key.storage_count) * sizeof(int32_t);
      const std::size_t twilight_bytes = static_cast<std::size_t>(key.twilight_count) * 8u;
      const std::size_t function_bytes = static_cast<std::size_t>(key.function_count) * 0x18u;
      const std::size_t instruction_bytes = static_cast<std::size_t>(key.instruction_count) * 0x18u;
      const std::size_t raw_bytes = static_cast<std::size_t>(key.raw_cvt_count) * sizeof(int16_t);

      Layout layout = {};
      std::size_t offset = 0u;
      layout.cvt = offset;
      offset += cvt_bytes;
      layout.storage = offset;
      offset += storage_bytes;
      layout.twilight_original = offset;
      offset += twilight_bytes;
      layout.twilight_current = offset;
      offset += twilight_bytes;
      layout.functions = offset;
      offset += function_bytes;
      layout.instructions = offset;
      offset += instruction_bytes;
      layout.state = offset;
      offset += SETUP_STATE_BYTES;
      layout.raw_cvt = offset;
      offset += raw_bytes;

      Entry* target = nullptr;
      for (auto& entry : state.entries) {
        if (!entry.valid) {
          target = &entry;
          break;
        }
      }
      if (target == nullptr) {
        target = &state.entries[0];
        for (auto& entry : state.entries) {
          if (entry.age < target->age) {
            target = &entry;
          }
        }
      }
      target->valid = false;
      target->age = ++state.next_age;
      target->key = key;
      target->layout = layout;
      target->data.resize(offset);

      auto* const data = target->data.data();
      if (cvt_bytes != 0u) std::memcpy(data + layout.cvt, key.cvt, cvt_bytes);
      if (storage_bytes != 0u) std::memcpy(data + layout.storage, key.storage, storage_bytes);
      if (twilight_bytes != 0u) {
        std::memcpy(data + layout.twilight_original, key.twilight_original, twilight_bytes);
        std::memcpy(data + layout.twilight_current, key.twilight_current, twilight_bytes);
      }
      if (function_bytes != 0u) std::memcpy(data + layout.functions, key.functions, function_bytes);
      if (instruction_bytes != 0u) {
        std::memcpy(data + layout.instructions, key.instructions, instruction_bytes);
      }
      std::memcpy(data + layout.state, size + 0x94, SETUP_STATE_BYTES);
      if (raw_bytes != 0u) std::memcpy(data + layout.raw_cvt, key.raw_cvt, raw_bytes);
      target->valid = true;
    };

    if (bytecode_ready < 0) {
      for (auto& entry : state.entries) {
        if (!entry.valid || entry.key.size_object != size) continue;
        entry.valid = false;
        entry.key = {};
        entry.data.clear();
      }
      original_result = call_traced_original();
      std::memcpy(&cvt_ready, size + 0x19C, sizeof(cvt_ready));
      if (original_result == 0 && cvt_ready == 0) {
        const auto key = build_key();
        if (key.has_value()) {
          store_entry(*key);
        }
      }
      return original_result;
    }

    if (bytecode_ready > 0 || cvt_ready >= 0) {
      return call_original();
    }

    const auto key_optional = build_key();
    if (!key_optional.has_value()) {
      return call_traced_original();
    }
    const Key& key = *key_optional;

    Entry* found = nullptr;
    for (auto& entry : state.entries) {
      if (!entry.valid || !(entry.key == key)) continue;
      const std::size_t raw_bytes = static_cast<std::size_t>(key.raw_cvt_count) * sizeof(int16_t);
      if (raw_bytes != 0u
          && std::memcmp(entry.data.data() + entry.layout.raw_cvt, key.raw_cvt, raw_bytes) != 0) {
        continue;
      }
      found = &entry;
      break;
    }

    if (found != nullptr) {
      const uint8_t* const data = found->data.data();
      const Key& cached_key = found->key;
      const std::size_t cvt_bytes = static_cast<std::size_t>(cached_key.cvt_count) * sizeof(int32_t);
      const std::size_t storage_bytes = static_cast<std::size_t>(cached_key.storage_count) * sizeof(int32_t);
      const std::size_t twilight_bytes = static_cast<std::size_t>(cached_key.twilight_count) * 8u;
      const std::size_t function_bytes = static_cast<std::size_t>(cached_key.function_count) * 0x18u;
      const std::size_t instruction_bytes = static_cast<std::size_t>(cached_key.instruction_count) * 0x18u;
      if (cvt_bytes != 0u) std::memcpy(cached_key.cvt, data + found->layout.cvt, cvt_bytes);
      if (storage_bytes != 0u) std::memcpy(cached_key.storage, data + found->layout.storage, storage_bytes);
      if (twilight_bytes != 0u) {
        std::memcpy(cached_key.twilight_original, data + found->layout.twilight_original, twilight_bytes);
        std::memcpy(cached_key.twilight_current, data + found->layout.twilight_current, twilight_bytes);
      }
      if (function_bytes != 0u) std::memcpy(cached_key.functions, data + found->layout.functions, function_bytes);
      if (instruction_bytes != 0u) {
        std::memcpy(cached_key.instructions, data + found->layout.instructions, instruction_bytes);
      }
      std::memcpy(size + 0x94, data + found->layout.state, SETUP_STATE_BYTES);
      const int32_t ready = 0;
      std::memcpy(size + 0x19C, &ready, sizeof(ready));

#ifdef FATE_EXTRA_TRACY
      ++state.setups_reused;
      TracyPlot("Font setups reused", static_cast<int64_t>(state.setups_reused));
      if (state.setups_reused % 16u == 0u) {
        const int32_t not_ready = -1;
        std::memcpy(size + 0x19C, &not_ready, sizeof(not_ready));
        {
          ZoneScopedN("Check font setup");
          const std::string text = get_zone_text();
          if (!text.empty()) {
            ZoneText(text.data(), text.size());
          }
          original_result = call_original();
        }

        const auto compare_region = [&](const char* name, const void* current, std::size_t bytes,
                                        std::size_t offset) -> bool {
          const auto* const original_bytes = static_cast<const uint8_t*>(current);
          const uint8_t* const cached_bytes = data + offset;
          for (std::size_t i = 0u; i < bytes; ++i) {
            if (original_bytes[i] == cached_bytes[i]) continue;
            if (!state.difference_warned) {
              state.difference_warned = true;
              renodx::utils::log::w(
                  "fate-extra font_setup: reused font setup differs from the original in ", name,
                  " at byte ", i, " (reused ", static_cast<uint32_t>(cached_bytes[i]),
                  ", original ", static_cast<uint32_t>(original_bytes[i]), ").");
            }
            return false;
          }
          return true;
        };
        bool same = compare_region("control values", cached_key.cvt, cvt_bytes, found->layout.cvt);
        same = compare_region("storage", cached_key.storage, storage_bytes, found->layout.storage) && same;
        same = compare_region(
                   "twilight original", cached_key.twilight_original, twilight_bytes,
                   found->layout.twilight_original)
               && same;
        same = compare_region(
                   "twilight current", cached_key.twilight_current, twilight_bytes,
                   found->layout.twilight_current)
               && same;
        same = compare_region("state", size + 0x94, SETUP_STATE_BYTES, found->layout.state) && same;
        if (!same) {
          ++state.setup_differences;
        }
        TracyPlot("Font setup differences", static_cast<int64_t>(state.setup_differences));
        return original_result;
      }
#endif
      return 0;
    }

    original_result = call_traced_original();
    std::memcpy(&cvt_ready, size + 0x19C, sizeof(cvt_ready));
    if (original_result == 0 && cvt_ready == 0) {
      store_entry(key);
    }
    return original_result;
  } catch (...) {
    if (!original_called) {
      original_result = state.prepare_font(size, pedantic);
    }
    return original_result;
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra font_setup: main module .text section is unavailable; Prepare Fonts Once unavailable.");
      return;
    }
    const uint8_t* const prepare =
        pattern_scan::FindUniquePattern(text.begin, text.size, PREPARE_FONT_PATTERN);
    if (prepare == nullptr) {
      renodx::utils::log::w(
          "fate-extra font_setup: prepare font pattern not found; Prepare Fonts Once unavailable.");
      return;
    }
    const uint8_t* const font_load =
        pattern_scan::FindUniquePattern(text.begin, text.size, FONT_LOAD_PATTERN);
    const uint8_t* const init = pattern_scan::ResolveCall(text, prepare + 0x19);
    const uint8_t* const setup = pattern_scan::ResolveCall(text, prepare + 0x175);
    const uint8_t* const metrics =
        setup != nullptr ? pattern_scan::ResolveCall(text, setup + 0x2D) : nullptr;
    if (font_load == nullptr
        || pattern_scan::ResolveCall(text, font_load + 0xB1) != prepare
        || !pattern_scan::MatchesAll(text, prepare, PREPARE_FONT_CHECKS)
        || !pattern_scan::MatchesAll(text, init, FONT_INIT_CHECKS)
        || !pattern_scan::MatchesAll(text, setup, SETUP_PROGRAM_CHECKS)
        || !pattern_scan::MatchesAll(text, metrics, METRICS_COPY_CHECKS)
        || !pattern_scan::MatchesAll(text, font_load, FONT_LOAD_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra font_setup: prepare font checks do not match; Prepare Fonts Once unavailable.");
      return;
    }
    state.prepare_font = reinterpret_cast<PrepareFont>(const_cast<uint8_t*>(prepare));
  }

  if (state.prepare_font == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.prepare_font, &HookPrepareFont),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.prepare_font = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra font_setup: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.prepare_font != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.prepare_font, &HookPrepareFont),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra font_setup: hook removal failed: ", error.what());
    return;
  }
  const std::unique_lock lock(state.mutex);
  for (auto& entry : state.entries) {
    entry = Entry{};
  }
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::font_setup
