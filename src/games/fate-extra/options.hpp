#pragma once

#include <cstdint>

namespace fate_extra::options {

enum class Upscaler : uint8_t {
  TAAU,
  FSR,
  DLSS,
};

enum class FrameGeneration : uint8_t {
  OFF,
  FSR,
  DLSS,
};

inline float upscaler = static_cast<float>(Upscaler::TAAU);
inline float dlss_preset = 0.f;
inline float frame_generation = static_cast<float>(FrameGeneration::OFF);
inline float startup_frame_generation = static_cast<float>(FrameGeneration::OFF);
inline float dlss_frame_multiplier = 2.f;
// Filled by the DLSS-G milestone from DLSSGState::numFramesToGenerateMax. Zero hides the multiplier.
inline uint32_t dlss_frames_to_generate_max = 0u;
inline float dlss_ui_mask = 0.f;
inline float dlss_ui_mask_view = 0.f;

}  // namespace fate_extra::options
