#pragma once

// A74 offline DXBC patcher.
//
// M1.1 provides the container checksum and the NONE/REHASH levels; M1.2 adds the SHEX/SHDR token decoder, and REHASH requires the decoded program to re-encode token-identically.
// NONE and REHASH change no instruction or declaration token. M1.3 adds DECL: dcl_resource_texture2d
// (float,float,float,float) t49 after the last SRV declaration and dcl_temps + 1, then rebuilds the container.
// M1.4 adds ONE_SITE: after a t17/s14 sample_l, ftou/mov/ld t49/lt/movc selects FRR.rgb (t17 swizzle) when FRR.a > 0.
// M1.5 adds ALL_SITES (every site) and refuses a temp LOD whose component the destination overwrites (LodClobbered).
// M2.1 adds FRR_EXPORT: t50/u7 declarations, SV_Position .xyz (SHEX and ISGN rw mask), dcl_temps + 2 and a 17-instruction block: LOD export atomic_umax u7 = (depth24 << 8) | lod8, and FRR.rgb only where FRR.a > 0 and t50 >> 8 equals this fragment's depth24.
//
// fxc container checksum (verified against every DevKit dump, and by WARP for a
// non-zero short tail): an MD5 variant over bytes [20, size), stored at bytes
// [4, 20) as four little-endian words.
// Full 64-byte blocks use the standard MD5 transform. The final block carries
// the uint32 bit count in its first word and (bit_count >> 2) | 1 in its last
// word instead of RFC 1321's trailing 64-bit length; a tail of 56+ bytes spills
// into one extra block.

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "./dxbc_reflect.hpp"
#include "./shader_contract.hpp"

namespace falcom_world::dxbc {

static_assert(std::endian::native == std::endian::little);

enum class PatchLevel : uint8_t {
  NONE = 0u,
  REHASH = 1u,
  DECL = 2u,
  ONE_SITE = 3u,
  ALL_SITES = 4u,
  FRR_EXPORT = 5u,
};

inline constexpr size_t CHECKSUM_OFFSET = 4u;
inline constexpr size_t CHECKSUM_SIZE = 16u;

inline constexpr uint32_t EXTENDED_TOKEN_BIT = 0x80000000u;
inline constexpr uint32_t OPCODE_SAMPLE_L = 0x48u;
inline constexpr uint32_t OPCODE_DCL_RESOURCE = 0x58u;
inline constexpr uint32_t OPCODE_DCL_GLOBAL_FLAGS = 0x6Au;
inline constexpr uint32_t OPCODE_DCL_STREAM = 0x8Fu;
inline constexpr uint32_t OPCODE_DCL_RESOURCE_STRUCTURED = 0xA2u;
inline constexpr uint32_t OPCODE_DCL_GS_INSTANCE_COUNT = 0xCEu;
inline constexpr uint32_t OPCODE_DCL_CONSTANT_BUFFER = 0x59u;
inline constexpr uint32_t OPCODE_DCL_SAMPLER = 0x5Au;
inline constexpr uint32_t OPCODE_DCL_TEMPS = 0x68u;
inline constexpr uint32_t OPCODE_DCL_RESOURCE_RAW = 0xA1u;
inline constexpr uint32_t PS_5_0_VERSION_TOKEN = 0x00000050u;
inline constexpr uint32_t MAX_TEMPS = 4096u;
inline constexpr uint32_t OPERAND_TYPE_TEMP = 0u;
inline constexpr uint32_t OPERAND_TYPE_IMMEDIATE32 = 4u;
inline constexpr uint32_t OPERAND_TYPE_IMMEDIATE64 = 5u;
inline constexpr uint32_t OPERAND_TYPE_SAMPLER = 6u;
inline constexpr uint32_t OPERAND_TYPE_RESOURCE = 7u;
inline constexpr uint32_t INDEX_IMMEDIATE32 = 0u;
inline constexpr uint32_t INDEX_IMMEDIATE64 = 1u;
inline constexpr uint32_t INDEX_RELATIVE = 2u;
inline constexpr uint32_t INDEX_IMMEDIATE32_PLUS_RELATIVE = 3u;
inline constexpr uint32_t INDEX_IMMEDIATE64_PLUS_RELATIVE = 4u;
inline constexpr uint32_t MAX_RELATIVE_DEPTH = 1u;
inline constexpr size_t TOKENS_IDENTICAL = SIZE_MAX;
inline constexpr uint32_t OPCODE_RESINFO = 0x3Du;
inline constexpr uint32_t OPCODE_DCL_INPUT_PS_SIV = 0x64u;
inline constexpr uint32_t OPERAND_TYPE_INPUT = 1u;
inline constexpr uint32_t OPERAND_TYPE_OUTPUT = 2u;
inline constexpr uint32_t OPCODE_MOV = 0x36u;
inline constexpr uint32_t OPCODE_DCL_UAV_TYPED = 0x9Cu;
inline constexpr uint32_t OPCODE_DCL_UAV_RAW = 0x9Du;
inline constexpr uint32_t OPCODE_DCL_UAV_STRUCTURED = 0x9Eu;

struct Operand {
  uint32_t token = 0u;
  std::vector<uint32_t> extended_tokens;
  // Immediate-operand values, or index immediates in index order (64-bit = 2 tokens).
  std::vector<uint32_t> immediates;
  std::vector<Operand> relative;  // relative-index operands, in index order

  [[nodiscard]] uint32_t Type() const { return (token >> 12u) & 0xFFu; }
  [[nodiscard]] uint32_t Representation(uint32_t index) const { return (token >> (22u + 3u * index)) & 7u; }
};

struct Instruction {
  size_t token_offset = 0u;  // dword index of the opcode token in the program chunk
  uint32_t opcode_token = 0u;
  std::vector<uint32_t> extended_opcode_tokens;
  std::vector<Operand> operands;
  std::vector<uint32_t> declaration_tokens;  // declarations and customdata: tokens after the opcode token
  bool declaration = false;                  // declarations and customdata, whose payload stays opaque

  [[nodiscard]] uint32_t Opcode() const { return opcode_token & 0x7FFu; }
};

struct Program {
  bool valid = false;
  uint32_t version_token = 0u;
  std::vector<Instruction> instructions;
  std::string error;
};

namespace internal {

[[nodiscard]] inline bool ProgramChunk(const uint8_t* data, size_t size, Span* out) {
  return ChunkData(data, size, FourCC('S', 'H', 'E', 'X'), out)
      || ChunkData(data, size, FourCC('S', 'H', 'D', 'R'), out);
}

// Recursive: a relative index is a full operand.
[[nodiscard]] inline bool ReadOperand(
    const Span& program, size_t end, uint32_t depth, size_t* cursor, Operand* out, std::string* error) {
  const auto read = [&program, end, cursor, error](uint32_t* value) {
    if (*cursor >= end || !program.Read32(*cursor * 4u, value)) {
      *error = "operand runs past instruction end at token " + std::to_string(*cursor);
      return false;
    }
    ++*cursor;
    return true;
  };

  if (!read(&out->token)) {
    return false;
  }
  while ((out->extended_tokens.empty() ? out->token : out->extended_tokens.back()) & EXTENDED_TOKEN_BIT) {
    uint32_t token = 0u;
    if (!read(&token)) {
      return false;
    }
    out->extended_tokens.push_back(token);
  }

  const uint32_t components = out->token & 3u;
  if (components == 3u) {
    *error = "N-component operand";
    return false;
  }

  const uint32_t type = out->Type();
  if (type == OPERAND_TYPE_IMMEDIATE32 || type == OPERAND_TYPE_IMMEDIATE64) {
    if (((out->token >> 20u) & 3u) != 0u || components == 0u) {
      *error = "immediate with index or no components";
      return false;
    }
    const size_t count =
        (type == OPERAND_TYPE_IMMEDIATE32 ? (components == 1u ? 1u : 4u) : (components == 1u ? 2u : 4u));
    for (size_t i = 0u; i < count; ++i) {
      uint32_t value = 0u;
      if (!read(&value)) {
        return false;
      }
      out->immediates.push_back(value);
    }
    return true;
  }

  const uint32_t dimension = (out->token >> 20u) & 3u;
  for (uint32_t index = 0u; index < dimension; ++index) {
    const uint32_t representation = out->Representation(index);
    size_t immediate_count = 0u;
    switch (representation) {
      case INDEX_IMMEDIATE32:
      case INDEX_IMMEDIATE32_PLUS_RELATIVE:
        immediate_count = 1u;
        break;
      case INDEX_IMMEDIATE64:
      case INDEX_IMMEDIATE64_PLUS_RELATIVE:
        immediate_count = 2u;
        break;
      case INDEX_RELATIVE:
        break;
      default:
        *error = "index representation " + std::to_string(representation);
        return false;
    }
    for (size_t i = 0u; i < immediate_count; ++i) {
      uint32_t value = 0u;
      if (!read(&value)) {
        return false;
      }
      out->immediates.push_back(value);
    }
    if (representation >= INDEX_RELATIVE) {
      if (depth >= MAX_RELATIVE_DEPTH) {
        *error = "relative index nesting > 1";
        return false;
      }
      out->relative.emplace_back();
      if (!ReadOperand(program, end, depth + 1u, cursor, &out->relative.back(), error)) {
        return false;
      }
    }
  }
  return true;
}

inline void WriteOperand(const Operand& operand, std::vector<uint32_t>* out) {
  out->push_back(operand.token);
  out->insert(out->end(), operand.extended_tokens.begin(), operand.extended_tokens.end());

  const uint32_t type = operand.Type();
  if (type == OPERAND_TYPE_IMMEDIATE32 || type == OPERAND_TYPE_IMMEDIATE64) {
    out->insert(out->end(), operand.immediates.begin(), operand.immediates.end());
    return;
  }

  size_t immediate_cursor = 0u;
  size_t relative_cursor = 0u;
  const uint32_t dimension = (operand.token >> 20u) & 3u;
  for (uint32_t index = 0u; index < dimension; ++index) {
    const uint32_t representation = operand.Representation(index);
    switch (representation) {
      case INDEX_IMMEDIATE32:
      case INDEX_IMMEDIATE32_PLUS_RELATIVE:
        out->push_back(operand.immediates[immediate_cursor++]);
        break;
      case INDEX_IMMEDIATE64:
      case INDEX_IMMEDIATE64_PLUS_RELATIVE:
        out->push_back(operand.immediates[immediate_cursor++]);
        out->push_back(operand.immediates[immediate_cursor++]);
        break;
      default:
        break;
    }
    if (representation >= INDEX_RELATIVE && representation <= INDEX_IMMEDIATE64_PLUS_RELATIVE) {
      WriteOperand(operand.relative[relative_cursor++], out);
    }
  }
}

}  // namespace internal

[[nodiscard]] inline Program Decode(const internal::Span& program) {
  Program decoded;
  if (program.size() % 4u != 0u || program.size() < 8u) {
    decoded.error = "program chunk size " + std::to_string(program.size()) + " is not a token stream";
    return decoded;
  }
  const size_t count = program.size() / 4u;
  uint32_t version = 0u;
  uint32_t length = 0u;
  (void)program.Read32(0u, &version);
  (void)program.Read32(4u, &length);
  decoded.version_token = version;
  if (length != count) {
    decoded.error = "length token " + std::to_string(length) + " != chunk tokens " + std::to_string(count);
    return decoded;
  }

  size_t cursor = 2u;
  while (cursor < count) {
    uint32_t opcode_token = 0u;
    (void)program.Read32(cursor * 4u, &opcode_token);
    const size_t instruction_offset = cursor;
    const uint32_t opcode = opcode_token & 0x7FFu;
    char opcode_text[11] = {};
    std::snprintf(opcode_text, sizeof(opcode_text), "0x%X", opcode);
    const std::string prefix =
        "instruction at token " + std::to_string(instruction_offset) + " opcode " + opcode_text;
    uint32_t instruction_length = (opcode_token >> 24u) & 0x7Fu;
    if (opcode == kOpcodeCustomData) {
      uint32_t custom_length = 0u;
      if (cursor + 1u < count) {
        (void)program.Read32((cursor + 1u) * 4u, &custom_length);
      }
      instruction_length = custom_length;
    }
    const uint32_t minimum_length = opcode == kOpcodeCustomData ? 2u : 1u;
    if (instruction_length < minimum_length || cursor + instruction_length > count) {
      decoded.error = prefix + " length " + std::to_string(instruction_length) + " exceeds program";
      return decoded;
    }
    const size_t end = cursor + instruction_length;

    decoded.instructions.emplace_back();
    Instruction& instruction = decoded.instructions.back();
    instruction.token_offset = instruction_offset;
    instruction.opcode_token = opcode_token;
    ++cursor;

    const bool declaration =
        (opcode >= OPCODE_DCL_RESOURCE && opcode <= OPCODE_DCL_GLOBAL_FLAGS)
        || (opcode >= OPCODE_DCL_STREAM && opcode <= OPCODE_DCL_RESOURCE_STRUCTURED)
        || opcode == OPCODE_DCL_GS_INSTANCE_COUNT || opcode == kOpcodeCustomData;
    instruction.declaration = declaration;
    if (declaration) {
      while (cursor < end) {
        uint32_t token = 0u;
        (void)program.Read32(cursor * 4u, &token);
        instruction.declaration_tokens.push_back(token);
        ++cursor;
      }
      continue;
    }

    while ((instruction.extended_opcode_tokens.empty() ? opcode_token : instruction.extended_opcode_tokens.back())
           & EXTENDED_TOKEN_BIT) {
      if (cursor >= end) {
        decoded.error = prefix + ": extended opcode chain runs past instruction end";
        return decoded;
      }
      uint32_t token = 0u;
      (void)program.Read32(cursor * 4u, &token);
      instruction.extended_opcode_tokens.push_back(token);
      ++cursor;
    }

    uint32_t operand_index = 0u;
    while (cursor < end) {
      instruction.operands.emplace_back();
      if (!internal::ReadOperand(program, end, 0u, &cursor, &instruction.operands.back(), &decoded.error)) {
        decoded.error = prefix + " operand " + std::to_string(operand_index) + ": " + decoded.error;
        return decoded;
      }
      ++operand_index;
    }
  }

  decoded.valid = true;
  return decoded;
}

[[nodiscard]] inline std::vector<uint32_t> Encode(const Program& program) {
  std::vector<uint32_t> tokens = {program.version_token, 0u};
  for (const Instruction& instruction : program.instructions) {
    tokens.push_back(instruction.opcode_token);
    tokens.insert(tokens.end(), instruction.extended_opcode_tokens.begin(), instruction.extended_opcode_tokens.end());
    tokens.insert(tokens.end(), instruction.declaration_tokens.begin(), instruction.declaration_tokens.end());
    for (const Operand& operand : instruction.operands) {
      internal::WriteOperand(operand, &tokens);
    }
  }
  tokens[1] = static_cast<uint32_t>(tokens.size());
  return tokens;
}

[[nodiscard]] inline size_t FirstTokenMismatch(const internal::Span& program, const std::vector<uint32_t>& tokens) {
  const size_t count = program.size() / 4u;
  const size_t shared = std::min(count, tokens.size());
  for (size_t i = 0u; i < shared; ++i) {
    uint32_t value = 0u;
    (void)program.Read32(i * 4u, &value);
    if (value != tokens[i]) {
      return i;
    }
  }
  if (count != tokens.size()) {
    return shared;
  }
  return TOKENS_IDENTICAL;
}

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
  size_t sites = 0u;  // patched t17 sample_l sites
};

[[nodiscard]] inline PatchedShader Patch(const uint8_t* data, size_t size, PatchLevel level) {
  if (level > PatchLevel::FRR_EXPORT) {
    return {.error = "unsupported patch level " + std::to_string(static_cast<int>(level))};
  }
  std::array<uint8_t, CHECKSUM_SIZE> checksum = {};
  if (!ComputeHash(data, size, &checksum)) {
    return {.error = "DXBC container rejected (null, size < 32, magic, or stored total size != size), size=" +
                     std::to_string(size)};
  }
  internal::Span program;
  Program decoded;
  if (level >= PatchLevel::REHASH) {
    if (!internal::ProgramChunk(data, size, &program)) {
      return {.error = "no SHEX/SHDR chunk"};
    }
    decoded = Decode(program);
    if (!decoded.valid) {
      return {.error = "decode: " + decoded.error};
    }
    const size_t mismatch = FirstTokenMismatch(program, Encode(decoded));
    if (mismatch != TOKENS_IDENTICAL) {
      return {.error = "re-encode differs at token " + std::to_string(mismatch)};
    }
  }
  if (level < PatchLevel::DECL) {
    PatchedShader patched = {.valid = true, .code = std::vector<uint8_t>(data, data + size)};
    if (level == PatchLevel::REHASH) {
      std::memcpy(patched.code.data() + CHECKSUM_OFFSET, checksum.data(), CHECKSUM_SIZE);
    }
    return patched;
  }

  if (decoded.version_token != PS_5_0_VERSION_TOKEN) {
    return {.error = "program version token " + std::to_string(decoded.version_token) + " is not ps_5_0"};
  }
  size_t declarations_end = 0u;
  size_t resource_end = 0u;
  size_t temps_index = SIZE_MAX;
  size_t position_index = SIZE_MAX;
  while (declarations_end < decoded.instructions.size() && decoded.instructions[declarations_end].declaration) {
    const Instruction& instruction = decoded.instructions[declarations_end];
    const uint32_t opcode = instruction.Opcode();
    const bool shader_resource = opcode == OPCODE_DCL_RESOURCE || opcode == OPCODE_DCL_RESOURCE_RAW
                                 || opcode == OPCODE_DCL_RESOURCE_STRUCTURED;
    if (shader_resource && instruction.declaration_tokens.size() >= 2u
        && instruction.declaration_tokens[1] == contract::kForwardEnvFrrSlot) {
      return {.error = "t49 already declared"};
    }
    if (level == PatchLevel::FRR_EXPORT && shader_resource && instruction.declaration_tokens.size() >= 2u
        && instruction.declaration_tokens[1] == contract::kForwardEnvDepthSlot) {
      return {.error = "t50 already declared"};
    }
    const bool uav = opcode == OPCODE_DCL_UAV_TYPED || opcode == OPCODE_DCL_UAV_RAW
                     || opcode == OPCODE_DCL_UAV_STRUCTURED;
    if (level == PatchLevel::FRR_EXPORT && uav && instruction.declaration_tokens.size() >= 2u
        && instruction.declaration_tokens[1] == contract::kForwardEnvLodSlot) {
      return {.error = "u7 already declared"};
    }
    if (shader_resource || uav || opcode == OPCODE_DCL_GLOBAL_FLAGS || opcode == kOpcodeCustomData
        || opcode == OPCODE_DCL_CONSTANT_BUFFER || opcode == OPCODE_DCL_SAMPLER) {
      resource_end = declarations_end + 1u;
    }
    if (opcode == OPCODE_DCL_TEMPS) {
      if (instruction.declaration_tokens.size() != 1u) {
        return {.error = "dcl_temps has " + std::to_string(instruction.declaration_tokens.size()) + " payload tokens"};
      }
      temps_index = declarations_end;
    }
    if (opcode == OPCODE_DCL_INPUT_PS_SIV && instruction.declaration_tokens.size() == 3u
        && instruction.declaration_tokens[2] == kSystemValuePosition) {
      position_index = declarations_end;
    }
    ++declarations_end;
  }
  const uint32_t frr_temp = (temps_index != SIZE_MAX ? decoded.instructions[temps_index].declaration_tokens[0] : 0u);
  if (frr_temp >= MAX_TEMPS) {
    return {.error = "dcl_temps " + std::to_string(frr_temp) + " + 1 exceeds " + std::to_string(MAX_TEMPS)};
  }
  if (level == PatchLevel::FRR_EXPORT && frr_temp + 2u > MAX_TEMPS) {
    return {.error = "dcl_temps " + std::to_string(frr_temp) + " + 2 exceeds " + std::to_string(MAX_TEMPS)};
  }

  std::vector<size_t> sites;
  uint32_t position_register = 0u;
  if (level >= PatchLevel::ONE_SITE) {
    for (size_t index = declarations_end; index < decoded.instructions.size(); ++index) {
      const Instruction& instruction = decoded.instructions[index];
      bool env_reference = false;
      for (const Operand& operand : instruction.operands) {
        env_reference = env_reference
                        || (operand.Type() == OPERAND_TYPE_RESOURCE && operand.Representation(0) == INDEX_IMMEDIATE32
                            && !operand.immediates.empty()
                            && operand.immediates[0] == contract::kForwardEnvTextureSlot);
      }
      if (!env_reference || instruction.Opcode() == OPCODE_RESINFO) continue;
      const std::string site = "site at instruction " + std::to_string(index);
      if (instruction.Opcode() != OPCODE_SAMPLE_L || instruction.operands.size() != 5u) {
        return {.error = "t17 read by opcode " + std::to_string(instruction.Opcode()) + " at instruction "
                         + std::to_string(index) + " (only sample_l and resinfo are allowed)"};
      }
      const Operand& destination = instruction.operands[0];
      const Operand& resource = instruction.operands[2];
      const Operand& sampler = instruction.operands[3];
      if (sampler.Type() != OPERAND_TYPE_SAMPLER || sampler.immediates.empty()
          || sampler.immediates[0] != contract::kForwardEnvSamplerSlot) {
        return {.error = site + ": sampler is not s14"};
      }
      if (destination.Type() != OPERAND_TYPE_TEMP || ((destination.token >> 2u) & 3u) != 0u
          || destination.immediates.size() != 1u || !destination.extended_tokens.empty()
          || !destination.relative.empty()) {
        return {.error = site + ": destination is not a plain temp"};
      }
      if (((resource.token >> 2u) & 3u) != 1u) {
        return {.error = site + ": t17 operand is not swizzled"};
      }
      const uint32_t mask = (destination.token >> 4u) & 0xFu;
      for (uint32_t component = 0u; component < 4u; ++component) {
        if (((mask >> component) & 1u) != 0u && ((resource.token >> (4u + 2u * component)) & 3u) == 3u) {
          return {.error = site + ": t17 swizzle reads .w, which holds the FRR validity flag"};
        }
      }
      const Operand& lod = instruction.operands[4];
      if (lod.Type() == OPERAND_TYPE_TEMP) {
        if (((lod.token >> 2u) & 3u) != 2u || lod.immediates.size() != 1u) {
          return {.error = site + ": LOD is not a single temp component"};
        }
        const uint32_t lod_component = (lod.token >> 4u) & 3u;
        if (lod.immediates[0] == destination.immediates[0] && ((mask >> lod_component) & 1u) != 0u) {
          return {.error = site + ": LodClobbered (LOD r" + std::to_string(lod.immediates[0]) + " component "
                           + std::to_string(lod_component) + " is in the destination mask)"};
        }
      }
      if (level == PatchLevel::FRR_EXPORT) {
        const bool immediate_lod = lod.token == 0x00004001u && lod.immediates.size() == 1u;
        const bool scalar_lod = lod.Type() != OPERAND_TYPE_IMMEDIATE32 && lod.Type() != OPERAND_TYPE_IMMEDIATE64
                                && ((lod.token >> 2u) & 3u) == 2u && lod.relative.empty();
        if (!immediate_lod && !scalar_lod) {
          return {.error = site + ": LOD operand is not a scalar select or a 1-component immediate"};
        }
      }
      sites.push_back(index);
    }
    if (sites.empty()) {
      return {.error = "no t17 sample_l site"};
    }
    if (position_index == SIZE_MAX) {
      return {.error = "SV_Position is not declared (dcl_input_ps_siv)"};
    }
    const std::vector<uint32_t>& position = decoded.instructions[position_index].declaration_tokens;
    if (((position[0] >> 12u) & 0xFFu) != OPERAND_TYPE_INPUT || ((position[0] >> 2u) & 3u) != 0u
        || ((position[0] >> 4u) & 3u) != 3u) {
      return {.error = "SV_Position is not declared with .xy"};
    }
    position_register = position[1];
    if (level == PatchLevel::FRR_EXPORT) {
      decoded.instructions[position_index].declaration_tokens[0] |= 0x40u;  // .xy -> .xyz: the export packs SV_Position.z
    }
  }
  const size_t patched_sites = (level == PatchLevel::ONE_SITE ? 1u : sites.size());
  for (size_t k = patched_sites; k-- > 0u;) {
    const size_t site = sites[k];
    // Copies: the insert below reallocates the instruction vector.
    const Operand destination = decoded.instructions[site].operands[0];
    const uint32_t resource_swizzle = decoded.instructions[site].operands[2].token & 0xFF0u;
    if (level == PatchLevel::FRR_EXPORT) {
      const Operand lod = decoded.instructions[site].operands[4];
      std::vector<uint32_t> lod_tokens;
      internal::WriteOperand(lod, &lod_tokens);
      const uint32_t lod_temp = frr_temp + 1u;
      const uint32_t mad_token = 0x32u | (static_cast<uint32_t>(7u + lod_tokens.size()) << 24u);
      decoded.instructions.insert(
          decoded.instructions.begin() + static_cast<ptrdiff_t>(site + 1u),
          {
              // ftou rT.xy, vPos.xyxx: the fragment's pixel coordinate
              Instruction{.opcode_token = 0x0500001Cu,
                          .operands = {Operand{.token = 0x00100032u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00101046u, .immediates = {position_register}}}},
              // mov rT.zw, l(0,0,0,0): the export address z is unused and w selects mip 0
              Instruction{.opcode_token = 0x08000036u,
                          .operands = {Operand{.token = 0x001000C2u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00004002u, .immediates = {0u, 0u, 0u, 0u}}}},
              // mul rU.x, vPos.z, l(16777215.0): depth24 = the 24 most significant bits of the packed export
              Instruction{.opcode_token = 0x07000038u,
                          .operands = {Operand{.token = 0x00100012u, .immediates = {lod_temp}},
                                       Operand{.token = 0x0010102Au, .immediates = {position_register}},
                                       Operand{.token = 0x00004001u, .immediates = {0x4B7FFFFFu}}}},
              // ftou rU.x, rU.x
              Instruction{.opcode_token = 0x0500001Cu,
                          .operands = {Operand{.token = 0x00100012u, .immediates = {lod_temp}},
                                       Operand{.token = 0x0010000Au, .immediates = {lod_temp}}}},
              // mad rU.y, L, l(16.0), l(0.5): LOD * 16 + 0.5, rounding it into the low byte
              Instruction{.opcode_token = mad_token,
                          .operands = {Operand{.token = 0x00100022u, .immediates = {lod_temp}},
                                       lod,
                                       Operand{.token = 0x00004001u, .immediates = {0x41800000u}},
                                       Operand{.token = 0x00004001u, .immediates = {0x3F000000u}}}},
              // min rU.y, rU.y, l(255.0): clamp the rounded LOD to the low byte
              Instruction{.opcode_token = 0x07000033u,
                          .operands = {Operand{.token = 0x00100022u, .immediates = {lod_temp}},
                                       Operand{.token = 0x0010001Au, .immediates = {lod_temp}},
                                       Operand{.token = 0x00004001u, .immediates = {0x437F0000u}}}},
              // ftou rU.y, rU.y
              Instruction{.opcode_token = 0x0500001Cu,
                          .operands = {Operand{.token = 0x00100022u, .immediates = {lod_temp}},
                                       Operand{.token = 0x0010001Au, .immediates = {lod_temp}}}},
              // bfi rU.x, l(24), l(8), rU.x, rU.y: packed = (depth24 << 8) | lod8
              Instruction{.opcode_token = 0x0B00008Cu,
                          .operands = {Operand{.token = 0x00100012u, .immediates = {lod_temp}},
                                       Operand{.token = 0x00004001u, .immediates = {24u}},
                                       Operand{.token = 0x00004001u, .immediates = {8u}},
                                       Operand{.token = 0x0010000Au, .immediates = {lod_temp}},
                                       Operand{.token = 0x0010001Au, .immediates = {lod_temp}}}},
              // atomic_umax u7, rT.xyxx, rU.x: reversed-Z, so the nearest fragment keeps its export
              Instruction{.opcode_token = 0x070000B0u,
                          .operands = {Operand{.token = 0x0011E000u, .immediates = {contract::kForwardEnvLodSlot}},
                                       Operand{.token = 0x00100046u, .immediates = {frr_temp}},
                                       Operand{.token = 0x0010000Au, .immediates = {lod_temp}}}},
              // ld_indexable(texture2d)(uint,uint,uint,uint) rU.y, rT.xyzw, t50.xxxx
              Instruction{.opcode_token = 0x8900002Du,
                          .extended_opcode_tokens = {0x800000C2u, 0x00111103u},
                          .operands = {Operand{.token = 0x00100022u, .immediates = {lod_temp}},
                                       Operand{.token = 0x00100E46u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00107006u,
                                               .immediates = {contract::kForwardEnvDepthSlot}}}},
              // ushr rU.y, rU.y, l(8): the depth24 the exporting draw wrote here
              Instruction{.opcode_token = 0x07000055u,
                          .operands = {Operand{.token = 0x00100022u, .immediates = {lod_temp}},
                                       Operand{.token = 0x0010001Au, .immediates = {lod_temp}},
                                       Operand{.token = 0x00004001u, .immediates = {8u}}}},
              // ushr rU.x, rU.x, l(8): this fragment's depth24
              Instruction{.opcode_token = 0x07000055u,
                          .operands = {Operand{.token = 0x00100012u, .immediates = {lod_temp}},
                                       Operand{.token = 0x0010000Au, .immediates = {lod_temp}},
                                       Operand{.token = 0x00004001u, .immediates = {8u}}}},
              // ieq rU.x, rU.x, rU.y: draw the export only at the exporting draw's depth
              Instruction{.opcode_token = 0x07000020u,
                          .operands = {Operand{.token = 0x00100012u, .immediates = {lod_temp}},
                                       Operand{.token = 0x0010000Au, .immediates = {lod_temp}},
                                       Operand{.token = 0x0010001Au, .immediates = {lod_temp}}}},
              // ld_indexable(texture2d)(float,float,float,float) rT.xyzw, rT.xyzw, t49.xyzw
              Instruction{.opcode_token = 0x8900002Du,
                          .extended_opcode_tokens = {0x800000C2u, 0x00155543u},
                          .operands = {Operand{.token = 0x001000F2u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00100E46u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00107E46u,
                                               .immediates = {contract::kForwardEnvFrrSlot}}}},
              // lt rT.w, l(0.0), rT.w: FRR.a is the validity flag; an unbound t49 reads 0, so the cube value is kept.
              Instruction{.opcode_token = 0x07000031u,
                          .operands = {Operand{.token = 0x00100082u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00004001u, .immediates = {0u}},
                                       Operand{.token = 0x0010003Au, .immediates = {frr_temp}}}},
              // and rT.w, rT.w, rU.x: valid export and matching depth
              Instruction{.opcode_token = 0x07000001u,
                          .operands = {Operand{.token = 0x00100082u, .immediates = {frr_temp}},
                                       Operand{.token = 0x0010003Au, .immediates = {frr_temp}},
                                       Operand{.token = 0x0010000Au, .immediates = {lod_temp}}}},
              // movc dst.mask, rT.wwww, rT.<t17 swizzle>, dst.xyzw: the identity swizzle keeps raw bits when invalid.
              Instruction{.opcode_token = 0x09000037u,
                          .operands = {destination,
                                       Operand{.token = 0x00100FF6u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00100006u | resource_swizzle, .immediates = {frr_temp}},
                                       Operand{.token = 0x00100E46u, .immediates = {destination.immediates[0]}}}},
          });
    } else {
      decoded.instructions.insert(
          decoded.instructions.begin() + static_cast<ptrdiff_t>(site + 1u),
          {
              // ftou rT.xy, vPos.xyxx
              Instruction{.opcode_token = 0x0500001Cu,
                          .operands = {Operand{.token = 0x00100032u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00101046u, .immediates = {position_register}}}},
              // mov rT.zw, l(0,0,0,0): ld address z (unused) and w (mip 0)
              Instruction{.opcode_token = 0x08000036u,
                          .operands = {Operand{.token = 0x001000C2u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00004002u, .immediates = {0u, 0u, 0u, 0u}}}},
              // ld_indexable(texture2d)(float,float,float,float) rT.xyzw, rT.xyzw, t49.xyzw
              Instruction{.opcode_token = 0x8900002Du,
                          .extended_opcode_tokens = {0x800000C2u, 0x00155543u},
                          .operands = {Operand{.token = 0x001000F2u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00100E46u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00107E46u,
                                               .immediates = {contract::kForwardEnvFrrSlot}}}},
              // lt rT.w, l(0.0), rT.w: FRR.a is the validity flag; an unbound t49 reads 0, so the cube value is kept.
              Instruction{.opcode_token = 0x07000031u,
                          .operands = {Operand{.token = 0x00100082u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00004001u, .immediates = {0u}},
                                       Operand{.token = 0x0010003Au, .immediates = {frr_temp}}}},
              // movc dst.mask, rT.wwww, rT.<t17 swizzle>, dst.xyzw: the identity swizzle keeps raw bits when invalid.
              Instruction{.opcode_token = 0x09000037u,
                          .operands = {destination,
                                       Operand{.token = 0x00100FF6u, .immediates = {frr_temp}},
                                       Operand{.token = 0x00100006u | resource_swizzle, .immediates = {frr_temp}},
                                       Operand{.token = 0x00100E46u, .immediates = {destination.immediates[0]}}}},
          });
    }
  }

  if (temps_index != SIZE_MAX) {
    decoded.instructions[temps_index].declaration_tokens[0] = frr_temp + (level == PatchLevel::FRR_EXPORT ? 2u : 1u);
  } else {
    // dcl_temps 1
    decoded.instructions.insert(decoded.instructions.begin() + static_cast<ptrdiff_t>(declarations_end),
                                Instruction{.opcode_token = 0x02000068u,
                                            .declaration_tokens = {(level == PatchLevel::FRR_EXPORT ? 2u : 1u)},
                                            .declaration = true});
  }
  std::vector<Instruction> declarations = {
      // dcl_resource_texture2d (float,float,float,float) t49
      Instruction{.opcode_token = 0x04001858u,
                  .declaration_tokens = {0x00107000u, contract::kForwardEnvFrrSlot, 0x00005555u},
                  .declaration = true},
  };
  if (level == PatchLevel::FRR_EXPORT) {
    declarations.push_back(
        // dcl_resource_texture2d (uint,uint,uint,uint) t50: the exporting draw's depth24 << 8 | lod8
        Instruction{.opcode_token = 0x04001858u,
                    .declaration_tokens = {0x00107000u, contract::kForwardEnvDepthSlot, 0x00004444u},
                    .declaration = true});
    declarations.push_back(
        // dcl_uav_typed_texture2d (uint,uint,uint,uint) u7: this draw's LOD export
        Instruction{.opcode_token = 0x0400189Cu,
                    .declaration_tokens = {0x0011E000u, contract::kForwardEnvLodSlot, 0x00004444u},
                    .declaration = true});
  }
  decoded.instructions.insert(decoded.instructions.begin() + static_cast<ptrdiff_t>(resource_end),
                              declarations.begin(), declarations.end());

  const std::vector<uint32_t> tokens = Encode(decoded);
  const size_t program_offset = static_cast<size_t>(program.data() - data);
  const size_t program_size = tokens.size() * 4u;
  const auto* token_bytes = reinterpret_cast<const uint8_t*>(tokens.data());
  PatchedShader patched = {.valid = true,
                           .code = std::vector<uint8_t>(data, data + program_offset),
                           .sites = patched_sites};
  patched.code.insert(patched.code.end(), token_bytes, token_bytes + program_size);
  patched.code.insert(patched.code.end(), data + program_offset + program.size(), data + size);
  const auto write32 = [&patched](size_t offset, uint32_t value) {
    std::memcpy(patched.code.data() + offset, &value, 4u);
  };
  const internal::Span container(data, size);
  uint32_t chunk_count = 0u;
  (void)container.Read32(28u, &chunk_count);
  for (uint32_t chunk = 0u; chunk < chunk_count; ++chunk) {
    uint32_t chunk_offset = 0u;
    if (!container.Read32(32u + 4u * chunk, &chunk_offset)) {
      return {.error = "chunk table entry " + std::to_string(chunk) + " out of range"};
    }
    if (chunk_offset > program_offset) {
      write32(32u + 4u * chunk, chunk_offset + static_cast<uint32_t>(program_size - program.size()));
    }
  }
  write32(program_offset - 4u, static_cast<uint32_t>(program_size));
  write32(24u, static_cast<uint32_t>(patched.code.size()));
  if (level == PatchLevel::FRR_EXPORT) {
    internal::Span signature;
    if (!internal::ChunkData(patched.code.data(), patched.code.size(), internal::FourCC('I', 'S', 'G', 'N'),
                             &signature)) {
      return {.error = "no ISGN chunk"};
    }
    uint32_t element_count = 0u;
    (void)signature.Read32(0u, &element_count);
    bool position_found = false;
    for (uint32_t element = 0u; element < element_count && !position_found; ++element) {
      uint32_t system_value = 0u;
      if (!signature.Read32(8u + 24u * element + 8u, &system_value)) break;
      if (system_value != kSystemValuePosition) continue;
      patched.code[static_cast<size_t>(signature.data() - patched.code.data()) + 8u + 24u * element + 21u] |= 0x4u;
      position_found = true;
    }
    if (!position_found) return {.error = "ISGN has no SV_Position element"};
  }
  if (!ComputeHash(patched.code.data(), patched.code.size(), &checksum)) {
    return {.error = "patched container rejected by ComputeHash"};
  }
  std::memcpy(patched.code.data() + CHECKSUM_OFFSET, checksum.data(), CHECKSUM_SIZE);
  return patched;
}

// A74 F1: the G-buffer flag word (MRT0 .w = o1.w) when exactly one instruction writes o1.w and it is mov from a
// 32-bit immediate; -1 otherwise (no SHEX, decode failure, several writers, or a computed value).
[[nodiscard]] inline int32_t GBufferFlagLiteral(const uint8_t* data, size_t size) {
  internal::Span program;
  if (!internal::ProgramChunk(data, size, &program)) return -1;
  const Program decoded = Decode(program);
  if (!decoded.valid) return -1;
  const Instruction* writer = nullptr;
  size_t writers = 0u;
  for (const Instruction& instruction : decoded.instructions) {
    if (instruction.declaration || instruction.operands.empty()) continue;
    const Operand& destination = instruction.operands[0];
    if (destination.Type() != OPERAND_TYPE_OUTPUT || destination.immediates.empty()
        || destination.immediates[0] != 1u || ((destination.token >> 2u) & 3u) != 0u
        || ((destination.token >> 4u) & 8u) == 0u) {
      continue;
    }
    ++writers;
    writer = &instruction;
  }
  if (writers != 1u || writer->Opcode() != OPCODE_MOV || writer->operands.size() < 2u) return -1;
  const Operand& source = writer->operands[1];
  if (source.Type() != OPERAND_TYPE_IMMEDIATE32) return -1;
  uint32_t value = 0u;
  if (source.immediates.size() == 1u) {
    value = source.immediates[0];
  } else if (source.immediates.size() == 4u) {
    value = source.immediates[3];  // the replicated .w lane of a vector immediate
  } else {
    return -1;
  }
  if (value > 0xFFFFu) return -1;
  return static_cast<int32_t>(value);
}

}  // namespace falcom_world::dxbc
