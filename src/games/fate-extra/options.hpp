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
inline float ghosting_marked_pixels = 1.f;
inline float ghosting_lost_motion = 1.f;
inline float ghosting_clamp = 1.f;
inline float ghosting_strength = 90.f;
inline float ghosting_stability = 80.f;
inline float ghosting_show_mask = 0.f;
inline float frame_generation = static_cast<float>(FrameGeneration::OFF);
inline float startup_frame_generation = static_cast<float>(FrameGeneration::OFF);
inline float dlss_frame_multiplier = 2.f;
// Filled by the DLSS-G milestone from DLSSGState::numFramesToGenerateMax. Zero hides the multiplier.
inline uint32_t dlss_frames_to_generate_max = 0u;

}  // namespace fate_extra::options
