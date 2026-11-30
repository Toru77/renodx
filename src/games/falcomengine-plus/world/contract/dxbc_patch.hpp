#pragma once

// A74 offline DXBC patcher. M1.1 provides only the container checksum and the
// NONE/REHASH levels; no instruction or declaration token is changed.
//
// fxc container checksum (verified against every DevKit dump, and by WARP for a
// non-zero short tail): an MD5 variant over bytes [20, size), stored at bytes
// [4, 20) as four little-endian words.
// Full 64-byte blocks use the standard MD5 transform. The final block carries
// the uint32 bit count in its first word and (bit_count >> 2) | 1 in its last
// word instead of RFC 1321's trailing 64-bit length; a tail of 56+ bytes spills
// into one extra block.

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "./dxbc_reflect.hpp"

namespace falcom_world::dxbc {

static_assert(std::endian::native == std::endian::little);

enum class PatchLevel : uint8_t {
  NONE = 0u,
  REHASH = 1u,
};

inline constexpr size_t CHECKSUM_OFFSET = 4u;
inline constexpr size_t CHECKSUM_SIZE = 16u;

[[nodiscard]] inline bool ComputeHash(const uint8_t* data, size_t size, std::array<uint8_t, CHECKSUM_SIZE>* out) {
  if (data == nullptr || size < 32u) {
    return false;
  }
  const internal::Span span(data, size);
  uint32_t magic = 0u;
  uint32_t stored_size = 0u;
  if (!span.Read32(0u, &magic) || magic != 0x43425844u) {
    return false;
  }
  if (!span.Read32(24u, &stored_size) || stored_size != size) {
    return false;
  }

  constexpr uint32_t ROUND_CONSTANTS[64] = {
      0xD76AA478u, 0xE8C7B756u, 0x242070DBu, 0xC1BDCEEEu, 0xF57C0FAFu, 0x4787C62Au, 0xA8304613u, 0xFD469501u,
      0x698098D8u, 0x8B44F7AFu, 0xFFFF5BB1u, 0x895CD7BEu, 0x6B901122u, 0xFD987193u, 0xA679438Eu, 0x49B40821u,
      0xF61E2562u, 0xC040B340u, 0x265E5A51u, 0xE9B6C7AAu, 0xD62F105Du, 0x02441453u, 0xD8A1E681u, 0xE7D3FBC8u,
      0x21E1CDE6u, 0xC33707D6u, 0xF4D50D87u, 0x455A14EDu, 0xA9E3E905u, 0xFCEFA3F8u, 0x676F02D9u, 0x8D2A4C8Au,
      0xFFFA3942u, 0x8771F681u, 0x6D9D6122u, 0xFDE5380Cu, 0xA4BEEA44u, 0x4BDECFA9u, 0xF6BB4B60u, 0xBEBFBC70u,
      0x289B7EC6u, 0xEAA127FAu, 0xD4EF3085u, 0x04881D05u, 0xD9D4D039u, 0xE6DB99E5u, 0x1FA27CF8u, 0xC4AC5665u,
      0xF4292244u, 0x432AFF97u, 0xAB9423A7u, 0xFC93A039u, 0x655B59C3u, 0x8F0CCC92u, 0xFFEFF47Du, 0x85845DD1u,
      0x6FA87E4Fu, 0xFE2CE6E0u, 0xA3014314u, 0x4E0811A1u, 0xF7537E82u, 0xBD3AF235u, 0x2AD7D2BBu, 0xEB86D391u};
  constexpr uint32_t ROUND_SHIFTS[4][4] = {
      {7u, 12u, 17u, 22u}, {5u, 9u, 14u, 20u}, {4u, 11u, 16u, 23u}, {6u, 10u, 15u, 21u}};

  std::array<uint32_t, 4> state = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u};
  const auto transform = [&state, &ROUND_CONSTANTS, &ROUND_SHIFTS](const uint8_t* block) {
    uint32_t words[16] = {};
    std::memcpy(words, block, 64u);
    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    for (size_t i = 0u; i < 64u; ++i) {
      uint32_t mixed = 0u;
      size_t word_index = 0u;
      switch (i / 16u) {
        case 0:
          mixed = (b & c) | (~b & d);
          word_index = i;
          break;
        case 1:
          mixed = (d & b) | (~d & c);
          word_index = (5u * i + 1u) % 16u;
          break;
        case 2:
          mixed = b ^ c ^ d;
          word_index = (3u * i + 5u) % 16u;
          break;
        default:
          mixed = c ^ (b | ~d);
          word_index = (7u * i) % 16u;
          break;
      }
      const uint32_t rotated = std::rotl(
          a + mixed + ROUND_CONSTANTS[i] + words[word_index], ROUND_SHIFTS[i / 16u][i % 4u]);
      a = d;
      d = c;
      c = b;
      b += rotated;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
  };

  const uint8_t* hashed = data + 20u;
  const size_t hashed_size = size - 20u;
  for (size_t offset = 0u; offset + 64u <= hashed_size; offset += 64u) {
    transform(hashed + offset);
  }

  std::array<uint8_t, 64> block = {};
  const uint32_t bit_count = static_cast<uint32_t>(hashed_size * 8u);
  const uint32_t bit_count_tag = (bit_count >> 2u) | 1u;
  const size_t tail = hashed_size % 64u;
  if (tail < 56u) {
    std::memcpy(block.data(), &bit_count, 4u);
    std::memcpy(block.data() + 4u, hashed + hashed_size - tail, tail);
    block[4u + tail] = 0x80u;
  } else {
    std::memcpy(block.data(), hashed + hashed_size - tail, tail);
    block[tail] = 0x80u;
    transform(block.data());
    block.fill(0u);
    std::memcpy(block.data(), &bit_count, 4u);
  }
  std::memcpy(block.data() + 60u, &bit_count_tag, 4u);
  transform(block.data());

  std::memcpy(out->data(), state.data(), 16u);
  return true;
}

struct PatchedShader {
  bool valid = false;
  std::vector<uint8_t> code;
  std::string error;
};

[[nodiscard]] inline PatchedShader Patch(const uint8_t* data, size_t size, PatchLevel level) {
  if (level > PatchLevel::REHASH) {
    return {.error = "unsupported patch level " + std::to_string(static_cast<int>(level))};
  }
  std::array<uint8_t, CHECKSUM_SIZE> checksum = {};
  if (!ComputeHash(data, size, &checksum)) {
    return {.error = "DXBC container rejected (null, size < 32, magic, or stored total size != size), size=" +
                     std::to_string(size)};
  }
  PatchedShader patched = {.valid = true, .code = std::vector<uint8_t>(data, data + size)};
  if (level >= PatchLevel::REHASH) {
    std::memcpy(patched.code.data() + CHECKSUM_OFFSET, checksum.data(), CHECKSUM_SIZE);
  }
  return patched;
}

}  // namespace falcom_world::dxbc
