/*
 * Copyright (C) 2026 Carlos Lopez, speedlemur
 * SPDX-License-Identifier: MIT
 *
 * Offline gate for the RTGI patcher classifier against a DevKit shader dump.
 * Usage: fh6-rtgi-patcher-test.exe <dump-dir>
 */

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../../../utils/hash.hpp"
#include "./rtgi_signature.hpp"

namespace {

// Bytecode CRC32 of each target in the dump; the unmodified bytes must classify by debug name.
constexpr std::array<std::pair<uint32_t, rtgi_patcher::Role>, rtgi_patcher::ROLE_COUNT> EXPECTED_TARGETS = {{
    {0x209AB6A4u, rtgi_patcher::Role::SPATIAL_FILTER_DISK},
    {0x4DAF8A48u, rtgi_patcher::Role::TEMPORAL_FILTER_HIGH},
    {0x14FA42ABu, rtgi_patcher::Role::RESOLVE_HIGH},
    {0x596D3E8Fu, rtgi_patcher::Role::TEMPORAL_FILTER_MEDIUM},
    {0x0B33C6D8u, rtgi_patcher::Role::UPSCALE_2X_MEDIUM},
    {0x06829E83u, rtgi_patcher::Role::SSR_CHOSEN_MIP_VERTICAL},
    {0x7A3FD6D7u, rtgi_patcher::Role::SSR_PREPARE_INPUTS_FULL_RATE},
    {0xA0A6661Du, rtgi_patcher::Role::SSR_TIDY_CHECKERBOARD},
}};
constexpr size_t EXPECTED_CSO_COUNT = 3486u;
constexpr size_t EXPECTED_HASH_NAMED_CSO_COUNT = 3479u;
constexpr size_t EXPECTED_LIVE_CSO_COUNT = 7u;
constexpr size_t EXPECTED_DEBUG_NAME_MATCH_COUNT = 15u;
constexpr size_t CONTAINER_PART_COUNT_OFFSET = 28u;
constexpr size_t CONTAINER_PART_OFFSETS_OFFSET = 32u;
constexpr size_t PART_DATA_OFFSET = 8u;

}  // namespace

int main(int argc, char** argv) {
  namespace directx = renodx::utils::shader::compiler::directx;
  if (argc != 2) {
    std::cerr << "USAGE: " << argv[0] << " <dump-dir>\n";
    return EXIT_FAILURE;
  }

  size_t failure_count = 0u;
  const auto fail = [&failure_count](const std::string& file_name, const std::string& message) {
    std::cerr << "FAIL: " << file_name << ": " << message << "\n";
    ++failure_count;
  };
  const auto read_u32 = [](const std::vector<uint8_t>& bytes, size_t offset) {
    uint32_t value = 0u;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
  };
  const auto find_part = [&read_u32](const std::vector<uint8_t>& bytes, uint32_t four_cc) -> std::optional<size_t> {
    const uint32_t part_count = read_u32(bytes, CONTAINER_PART_COUNT_OFFSET);
    for (uint32_t part_index = 0u; part_index < part_count; ++part_index) {
      const size_t part_offset = read_u32(bytes, CONTAINER_PART_OFFSETS_OFFSET + (size_t{part_index} * sizeof(uint32_t)));
      if (read_u32(bytes, part_offset) == four_cc) return part_offset;
    }
    return std::nullopt;
  };
  // Renaming the ILDN part to ILDX is equivalent to stripping it: Classify finds parts only by FourCC.
  const auto strip_debug_name = [&find_part](std::vector<uint8_t> bytes) {
    if (const auto part_offset = find_part(bytes, directx::FourCC('I', 'L', 'D', 'N')); part_offset.has_value()) {
      bytes[*part_offset + 3u] = 'X';
    }
    return bytes;
  };
  // Adds 100 to NumThreadsX, or to the first resource's lower bound, inside PSV0.
  const auto perturb_psv0 = [&find_part, &read_u32](std::vector<uint8_t> bytes, bool perturb_first_resource) {
    const size_t psv0_offset = *find_part(bytes, directx::FourCC('P', 'S', 'V', '0')) + PART_DATA_OFFSET;
    const uint32_t runtime_info_size = read_u32(bytes, psv0_offset);
    const size_t field_offset = psv0_offset
                                + (perturb_first_resource
                                       ? (sizeof(uint32_t) + runtime_info_size + (4u * sizeof(uint32_t)))
                                       : (sizeof(uint32_t) + rtgi_patcher::PSV_RUNTIME_INFO_NUM_THREADS_OFFSET));
    const uint32_t value = read_u32(bytes, field_offset) + 100u;
    std::memcpy(bytes.data() + field_offset, &value, sizeof(value));
    return bytes;
  };

  size_t cso_count = 0u;
  size_t hash_named_cso_count = 0u;
  size_t live_cso_count = 0u;
  size_t debug_name_match_count = 0u;
  for (const auto& entry : std::filesystem::directory_iterator(argv[1])) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cso") continue;
    const std::string file_name = entry.path().filename().string();
    ++cso_count;
    if (file_name.starts_with("0x")) ++hash_named_cso_count;
    if (file_name.starts_with("live")) ++live_cso_count;

    std::ifstream file(entry.path(), std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const uint32_t shader_hash = renodx::utils::hash::ComputeCRC32(bytes.data(), bytes.size());
    const auto expected = std::ranges::find(EXPECTED_TARGETS, shader_hash, &std::pair<uint32_t, rtgi_patcher::Role>::first);

    const rtgi_patcher::Classification classification = rtgi_patcher::Classify(bytes);
    const rtgi_patcher::Classification stripped_classification = rtgi_patcher::Classify(strip_debug_name(bytes));
    if (expected == EXPECTED_TARGETS.end()) {
      if (classification.kind != rtgi_patcher::MatchKind::NONE) fail(file_name, "false positive (debug name tier)");
      if (stripped_classification.kind != rtgi_patcher::MatchKind::NONE) fail(file_name, "false positive (PSV0 fallback tier)");
      continue;
    }

    const rtgi_patcher::Role expected_role = expected->second;
    if (classification.kind == rtgi_patcher::MatchKind::DEBUG_NAME && classification.role == expected_role) {
      ++debug_name_match_count;
    } else {
      fail(file_name, "target not matched by debug name");
    }

    const bool shares_abi = (expected_role == rtgi_patcher::Role::TEMPORAL_FILTER_HIGH
                             || expected_role == rtgi_patcher::Role::TEMPORAL_FILTER_MEDIUM);
    if (shares_abi) {
      if (stripped_classification.kind != rtgi_patcher::MatchKind::PSV0_AMBIGUOUS) fail(file_name, "stripped temporal filter not ambiguous");
    } else if (rtgi_patcher::TARGETS[static_cast<size_t>(expected_role)].psv0_fallback) {
      if (stripped_classification.kind != rtgi_patcher::MatchKind::PSV0
          || stripped_classification.role != expected_role) {
        fail(file_name, "stripped target not matched by PSV0 fallback");
      }
    } else if (stripped_classification.kind != rtgi_patcher::MatchKind::NONE) {
      fail(file_name, "stripped target matched without a PSV0 fallback");
    }

    for (const bool perturb_first_resource : {false, true}) {
      const std::vector<uint8_t> perturbed = perturb_psv0(bytes, perturb_first_resource);
      const rtgi_patcher::Classification perturbed_classification = rtgi_patcher::Classify(perturbed);
      if (perturbed_classification.kind != rtgi_patcher::MatchKind::DEBUG_NAME_ABI_MISMATCH
          || perturbed_classification.role != expected_role) {
        fail(file_name, "perturbed PSV0 not reported as ABI mismatch");
      }
      if (rtgi_patcher::Classify(strip_debug_name(perturbed)).kind != rtgi_patcher::MatchKind::NONE) {
        fail(file_name, "stripped perturbed PSV0 still matched");
      }
    }

    for (size_t length = 0u; length < bytes.size(); ++length) {
      if (rtgi_patcher::Classify(std::span(bytes).first(length)).kind != rtgi_patcher::MatchKind::NONE) {
        fail(file_name, "truncated bytecode matched at length " + std::to_string(length));
        break;
      }
    }
  }

  if (cso_count != EXPECTED_CSO_COUNT) fail("<dump>", "cso count " + std::to_string(cso_count));
  if (hash_named_cso_count != EXPECTED_HASH_NAMED_CSO_COUNT) fail("<dump>", "0x cso count " + std::to_string(hash_named_cso_count));
  if (live_cso_count != EXPECTED_LIVE_CSO_COUNT) fail("<dump>", "live cso count " + std::to_string(live_cso_count));
  if (debug_name_match_count != EXPECTED_DEBUG_NAME_MATCH_COUNT) {
    fail("<dump>", "debug name matches " + std::to_string(debug_name_match_count));
  }

  std::cout << "cso=" << cso_count << " hash_named=" << hash_named_cso_count << " live=" << live_cso_count
            << " debug_name_matches=" << debug_name_match_count << " failures=" << failure_count << "\n";
  std::cout << (failure_count == 0u ? "PASS" : "FAIL") << "\n";
  return (failure_count == 0u ? EXIT_SUCCESS : EXIT_FAILURE);
}
