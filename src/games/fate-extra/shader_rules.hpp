#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <unordered_map>

#include <include/reshade.hpp>

#include "../../mods/shader.hpp"
#include "../../utils/command_action.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/log.hpp"
#include "../../utils/pipeline.hpp"
#include "../../utils/shader.hpp"
#include "./shader_rules/recognize.hpp"
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

namespace fate_extra::shader_rules {

consteval uint32_t KnownHash(uint32_t hash) {
#ifdef FATE_EXTRA_TEST_CHANGED_HASHES
  return hash ^ 0x5A5A5A5Au;
#else
  return hash;
#endif
}

inline constexpr std::array<uint32_t, 2> UPSCALING_HASHES = {
    KnownHash(0xB391BE5Eu),
    KnownHash(0x12301DF1u),
};
inline constexpr uint32_t FINAL_ENCODE_HASH = KnownHash(0x2AB94508u);
inline constexpr uint32_t DEPTH_HASH = KnownHash(0xDC3991ABu);
inline constexpr uint32_t PORTRAIT_NORMAL_HASH = KnownHash(0x703E1A8Au);
inline constexpr uint32_t PORTRAIT_EFFECT_HASH = KnownHash(0xA8073CBBu);
inline constexpr uint32_t ARENA_FADE_HASH = KnownHash(0xB5740866u);
inline constexpr uint32_t RADIAL_FADE_HASH = KnownHash(0xCFB19DC1u);
inline constexpr uint32_t MASK_FADE_HASH = KnownHash(0xFFE9E42Cu);

struct Config {
  std::span<const uint8_t> depth_code;
  std::span<const uint8_t> arena_fade_code;
  std::span<const uint8_t> radial_fade_code;
  std::span<const uint8_t> mask_fade_code;
  void (*upscaling_drawn)(reshade::api::command_list*) = nullptr;
  void (*frame_generation_drawn)(reshade::api::command_list*) = nullptr;
  bool (*hdr_fade_should_replace)(reshade::api::command_list*) = nullptr;
};

struct MatchResult {
  Rule rule = Rule::UPSCALING;
  CheckResult result = CheckResult::DIFFERENT;
};

struct State {
  std::shared_mutex mutex;
  std::unordered_map<uint32_t, MatchResult> results;
  bool upscaling_seen = false;
  bool frame_generation_seen = false;
  bool frame_generation_known_seen = false;
  bool depth_seen = false;
  uint32_t frame_generation_matches = 0u;
  std::atomic_bool frame_generation_enabled = false;
  std::atomic<reshade::api::device*> pipeline_device = nullptr;
};
inline State state;
inline Config config;
inline renodx::mods::shader::CustomShader upscaling_shader;
inline renodx::mods::shader::CustomShader frame_generation_shader;
inline renodx::mods::shader::CustomShader arena_fade_shader;
inline renodx::mods::shader::CustomShader radial_fade_shader;
inline renodx::mods::shader::CustomShader mask_fade_shader;

inline constexpr const char* FeatureName(Rule rule) {
  switch (rule) {
    case Rule::UPSCALING:
      return "upscaling";
    case Rule::FRAME_GENERATION:
      return "frame generation";
    case Rule::DEPTH:
      return "depth";
    case Rule::PORTRAIT_NORMAL:
      return "portrait normal";
    case Rule::PORTRAIT_EFFECT:
      return "portrait effect";
    case Rule::ARENA_FADE:
      return "arena fade";
    case Rule::MASK_FADE:
      return "mask fade";
    case Rule::RADIAL_FADE:
      return "radial fade";
  }
  return "unknown";
}

inline uint32_t ResolvePortraitHash(uint32_t hash) {
  const std::shared_lock lock(state.mutex);
  const auto it = state.results.find(hash);
  if (it == state.results.end() || it->second.result != CheckResult::MATCH) return hash;
  switch (it->second.rule) {
    case Rule::PORTRAIT_NORMAL:
      return PORTRAIT_NORMAL_HASH;
    case Rule::PORTRAIT_EFFECT:
      return PORTRAIT_EFFECT_HASH;
    default:
      return hash;
  }
}

inline void OnFrameGenerationDrawn(reshade::api::command_list* list) {
  if (!state.frame_generation_enabled.load(std::memory_order_acquire)) return;
  config.frame_generation_drawn(list);
}

inline bool OnCreatePipeline(
    reshade::api::device* device,
    reshade::api::pipeline_layout,
    uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return false;
  if (state.pipeline_device.load(std::memory_order_relaxed) != device) {
    state.pipeline_device.store(device, std::memory_order_release);
  }
  if (subobjects == nullptr) return false;
  const auto register_draw_callback =
      [](uint32_t shader_hash, const renodx::mods::shader::CustomShader* shader) {
        renodx::utils::command_action::Register(
            renodx::mods::shader::OnCommandAction,
            {
                .shader_hash = shader_hash,
                .command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW
                                 | renodx::utils::command_action::COMMAND_TYPE_DISPATCH
                                 | renodx::utils::command_action::COMMAND_TYPE_DISPATCH_MESH
                                 | renodx::utils::command_action::COMMAND_TYPE_INDIRECT,
            },
            shader);
      };
  bool modified = false;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const auto& subobject = subobjects[index];
    if (subobject.type != reshade::api::pipeline_subobject_type::pixel_shader
        && subobject.type != reshade::api::pipeline_subobject_type::compute_shader) {
      continue;
    }
    auto* desc = static_cast<reshade::api::shader_desc*>(subobject.data);
    if (desc == nullptr || desc->code == nullptr || desc->code_size == 0u) continue;
    const std::span<const uint8_t> code(static_cast<const uint8_t*>(desc->code), desc->code_size);
    const std::optional<Rule> rule = FindCandidate(code);
    if (!rule.has_value()) continue;
    const uint32_t hash = renodx::utils::hash::ComputeCRC32(code.data(), code.size());
    {
      const std::unique_lock lock(state.mutex);
      bool known = false;
      switch (*rule) {
        case Rule::UPSCALING:
          known = (hash == UPSCALING_HASHES[0] || hash == UPSCALING_HASHES[1]);
          if (known) {
            state.upscaling_seen = true;
          }
          break;
        case Rule::FRAME_GENERATION:
          known = (hash == FINAL_ENCODE_HASH);
          if (known) {
            state.frame_generation_seen = true;
            state.frame_generation_known_seen = true;
            state.frame_generation_enabled.store(false, std::memory_order_release);
          }
          break;
        case Rule::DEPTH:
          known = (hash == DEPTH_HASH);
          if (known) {
            state.depth_seen = true;
          }
          break;
        case Rule::PORTRAIT_NORMAL:
          known = (hash == PORTRAIT_NORMAL_HASH);
          break;
        case Rule::PORTRAIT_EFFECT:
          known = (hash == PORTRAIT_EFFECT_HASH);
          break;
        case Rule::ARENA_FADE:
          known = (hash == ARENA_FADE_HASH);
          break;
        case Rule::MASK_FADE:
          known = (hash == MASK_FADE_HASH);
          break;
        case Rule::RADIAL_FADE:
          known = (hash == RADIAL_FADE_HASH);
          break;
      }
      if (known) continue;
      auto it = state.results.find(hash);
      if (it == state.results.end()) {
        CheckResult result = CheckResult::DIFFERENT;
        {
#ifdef FATE_EXTRA_TRACY
          ZoneScopedN("Check shader rules");
#endif
          result = Check(*rule, code);
        }
        it = state.results.emplace(hash, MatchResult{.rule = *rule, .result = result}).first;
        const char* feature = FeatureName(*rule);
        if (result == CheckResult::MATCH) {
          renodx::utils::log::i(std::format(
              "fate-extra shader rules: {} shader changed; found it as 0x{:08X}",
              feature, hash));
          switch (*rule) {
            case Rule::UPSCALING:
              state.upscaling_seen = true;
              register_draw_callback(hash, &upscaling_shader);
              break;
            case Rule::FRAME_GENERATION:
              state.frame_generation_seen = true;
              ++state.frame_generation_matches;
              if (state.frame_generation_matches == 1u) {
                if (!state.frame_generation_known_seen) {
                  state.frame_generation_enabled.store(true, std::memory_order_release);
                  register_draw_callback(hash, &frame_generation_shader);
                }
              } else if (state.frame_generation_matches == 2u) {
                state.frame_generation_enabled.store(false, std::memory_order_release);
                renodx::utils::log::w(
                    "fate-extra shader rules: a second frame generation shader matched; frame generation disabled.");
              }
              break;
            case Rule::DEPTH:
              state.depth_seen = true;
              break;
            case Rule::PORTRAIT_NORMAL:
            case Rule::PORTRAIT_EFFECT:
              break;
            case Rule::ARENA_FADE:
              renodx::utils::shader::AddRuntimeReplacement(device, hash, config.arena_fade_code);
              register_draw_callback(hash, &arena_fade_shader);
              break;
            case Rule::MASK_FADE:
              renodx::utils::shader::AddRuntimeReplacement(device, hash, config.mask_fade_code);
              register_draw_callback(hash, &mask_fade_shader);
              break;
            case Rule::RADIAL_FADE:
              renodx::utils::shader::AddRuntimeReplacement(device, hash, config.radial_fade_code);
              register_draw_callback(hash, &radial_fade_shader);
              break;
          }
        } else if (result == CheckResult::DATA_MOVED || result == CheckResult::CALCULATION_CHANGED) {
          renodx::utils::log::w(std::format(
              "fate-extra shader rules: shader 0x{:08X} is close to the {} shader but {}; not used.",
              hash,
              feature,
              (result == CheckResult::DATA_MOVED ? "its data moved" : "its calculation changed")));
        }
      }
      if (it->second.rule == Rule::DEPTH && it->second.result == CheckResult::MATCH) {
        desc->code = config.depth_code.data();
        desc->code_size = config.depth_code.size();
        desc->entry_point = nullptr;
        modified = true;
      }
    }
  }
  return modified;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || state.pipeline_device.load(std::memory_order_acquire) != device) return;
  std::string missing;
  {
    const std::unique_lock lock(state.mutex);
    const auto add_missing = [&](bool seen, Rule rule) {
      if (seen) return;
      if (!missing.empty()) missing += ", ";
      missing += FeatureName(rule);
    };
    add_missing(state.upscaling_seen, Rule::UPSCALING);
    add_missing(state.frame_generation_seen, Rule::FRAME_GENERATION);
    add_missing(state.depth_seen, Rule::DEPTH);
    state.upscaling_seen = false;
    state.frame_generation_seen = false;
    state.depth_seen = false;
    state.pipeline_device.store(nullptr, std::memory_order_release);
  }
  if (missing.empty()) return;
  renodx::utils::log::i(std::format(
      "fate-extra shader rules: never seen: {} (normal if no scene was loaded)", missing));
}

inline void Use(DWORD fdw_reason, const Config& new_config) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      config = new_config;
      upscaling_shader = {
          .crc32 = UPSCALING_HASHES[0],
          .on_drawn = config.upscaling_drawn,
      };
      frame_generation_shader = {
          .crc32 = FINAL_ENCODE_HASH,
          .on_drawn = OnFrameGenerationDrawn,
      };
      arena_fade_shader = {
          .crc32 = ARENA_FADE_HASH,
          .code = config.arena_fade_code,
          .on_replace = config.hdr_fade_should_replace,
      };
      radial_fade_shader = {
          .crc32 = RADIAL_FADE_HASH,
          .code = config.radial_fade_code,
          .on_replace = config.hdr_fade_should_replace,
      };
      mask_fade_shader = {
          .crc32 = MASK_FADE_HASH,
          .code = config.mask_fade_code,
          .on_replace = config.hdr_fade_should_replace,
      };
      renodx::utils::pipeline::RegisterOnCreateCallback(OnCreatePipeline);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      break;
    case DLL_PROCESS_DETACH:
      renodx::utils::pipeline::UnregisterOnCreateCallback(OnCreatePipeline);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      break;
    default:
      break;
  }
}

}  // namespace fate_extra::shader_rules
