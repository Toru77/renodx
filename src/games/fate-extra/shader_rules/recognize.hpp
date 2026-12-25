#pragma once

// Recognizes the six fate-extra shaders by what they compute and where their data sits.
// The interface hash without signature registers is for hook rules (stage, inputs, outputs, resources);
// the one with signature registers is for replace rules (including register bindings).

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "references.h"

namespace fate_extra::shader_rules {

enum class Rule : uint8_t {
  UPSCALING,
  FRAME_GENERATION,
  DEPTH,
  PORTRAIT_NORMAL,
  PORTRAIT_EFFECT,
  ARENA_FADE,
  MASK_FADE,
  RADIAL_FADE,
};

inline constexpr std::size_t RULE_COUNT = 8u;

enum class CheckResult : uint8_t {
  MATCH,
  DIFFERENT,
  DATA_MOVED,
  CALCULATION_CHANGED,
};

namespace internal {

inline constexpr uint64_t MIX_START = 0xcbf29ce484222325ULL;
inline constexpr uint64_t MIX_MULT = 0x9E3779B97F4A7C15ULL;
inline constexpr uint64_t MIX_FINAL = 0xBF58476D1CE4E5B9ULL;
inline constexpr uint32_t SATURATE_BIT = 1u << 13;
inline constexpr uint32_t NONZERO_BIT = 1u << 18;
inline constexpr uint32_t DOMAIN_NO_REGISTERS = 0x52464143u;
inline constexpr uint32_t DOMAIN_WITH_REGISTERS = 0x52465230u;

inline uint64_t MixFinal(uint64_t h) {
  h *= MIX_FINAL;
  return h ^ (h >> 32);
}

inline uint64_t MixStep(uint64_t h, uint64_t value) {
  h = (h ^ value) * MIX_MULT;
  return h ^ (h >> 29);
}

inline uint64_t MixValues(uint64_t seed, const uint64_t* values, std::size_t count) {
  uint64_t h = MixStep(MIX_START ^ seed, count);
  for (std::size_t i = 0; i < count; ++i) {
    h = MixStep(h, values[i]);
  }
  return MixFinal(h);
}

inline uint64_t MixValues(uint64_t seed, std::initializer_list<uint64_t> values) {
  return MixValues(seed, values.begin(), values.size());
}

inline bool ReadU32(std::span<const uint8_t> code, std::size_t offset, uint32_t* value) {
  if (offset > code.size() || code.size() - offset < 4u) {
    return false;
  }
  std::memcpy(value, code.data() + offset, 4u);
  return true;
}

inline uint32_t ReadWord(std::span<const uint8_t> code, std::size_t offset) {
  uint32_t value = 0u;
  std::memcpy(&value, code.data() + offset, 4u);
  return value;
}

inline uint64_t HashName(std::string_view name) {
  uint64_t h = MixStep(MIX_START ^ 0x6E616D65732D7631ULL, name.size());
  for (unsigned char c : name) {
    h = MixStep(h, c);
  }
  return MixFinal(h);
}

inline uint64_t HashSignatureName(const uint8_t* data, std::size_t length) {
  uint64_t h = MixStep(MIX_START ^ 0x6E616D65732D7631ULL, length);
  for (std::size_t i = 0; i < length; ++i) {
    uint8_t c = data[i];
    if (c >= 'a' && c <= 'z') {
      c = static_cast<uint8_t>(c - 'a' + 'A');
    }
    h = MixStep(h, c);
  }
  return MixFinal(h);
}

struct ChunkRef {
  uint32_t offset = 0u, size = 0u;
  bool present = false;
};

// DXBC container shared by the interface scanner and the full shader parser.
struct ContainerInfo {
  ChunkRef isgn, osgn, code;
  std::size_t word_count = 0u;
  uint32_t stage = 0u;
};

inline bool ReadContainer(std::span<const uint8_t> code, ContainerInfo* out) {
  *out = ContainerInfo{};
  if (code.size() < 32u || std::memcmp(code.data(), "DXBC", 4u) != 0) {
    return false;
  }
  uint32_t chunk_count = 0u;
  if (!ReadU32(code, 28u, &chunk_count)) {
    return false;
  }
  if (static_cast<uint64_t>(chunk_count) * 4ull > code.size() - 32u) {
    return false;
  }
  ChunkRef shex, shdr;
  for (uint32_t index = 0u; index < chunk_count; ++index) {
    uint32_t entry = 0u;
    if (!ReadU32(code, 32u + 4ull * index, &entry) || static_cast<uint64_t>(entry) + 8u > code.size()) {
      return false;
    }
    const uint8_t* fourcc = code.data() + entry;
    const ChunkRef chunk{entry + 8u, ReadWord(code, static_cast<std::size_t>(entry) + 4u), true};
    if (std::memcmp(fourcc, "ISGN", 4u) == 0) {
      out->isgn = chunk;
    } else if (std::memcmp(fourcc, "OSGN", 4u) == 0) {
      out->osgn = chunk;
    } else if (std::memcmp(fourcc, "SHEX", 4u) == 0) {
      shex = chunk;
    } else if (std::memcmp(fourcc, "SHDR", 4u) == 0) {
      shdr = chunk;
    }
  }
  out->code = shex.present ? shex : shdr;
  if (!out->code.present) {
    return false;
  }
  out->word_count = out->code.size / 4u;
  if (out->word_count == 0u || static_cast<uint64_t>(out->code.offset) + out->word_count * 4ull > code.size()) {
    return false;
  }
  out->stage = ReadWord(code, out->code.offset) >> 16u;
  return true;
}

struct SignatureEntry {
  const uint8_t* name = nullptr;
  std::size_t name_length = 0u;
  uint32_t semantic_index = 0u, register_index = 0u, mask = 0u;
};

struct SignatureReader {
  std::span<const uint8_t> code;
  bool present = false;
  uint32_t data_offset = 0u, count = 0u;

  bool Init(std::span<const uint8_t> input, const ChunkRef& chunk) {
    code = input;
    present = chunk.present;
    data_offset = chunk.offset;
    count = 0u;
    return !present ||
           (ReadU32(code, data_offset, &count) &&
            static_cast<uint64_t>(data_offset) + 8u + 24ull * count <= code.size());
  }

  bool Read(uint32_t index, SignatureEntry* out) const {
    const std::size_t entry = static_cast<std::size_t>(data_offset) + 8u + 24ull * index;
    uint32_t name_offset = 0u, mask = 0u;
    ReadU32(code, entry, &name_offset);
    ReadU32(code, entry + 4u, &out->semantic_index);
    ReadU32(code, entry + 16u, &out->register_index);
    ReadU32(code, entry + 20u, &mask);
    const std::size_t start = static_cast<std::size_t>(data_offset) + name_offset;
    if (start >= code.size()) {
      return false;
    }
    std::size_t end = start;
    while (end < code.size() && code[end] != 0u) {
      if (code[end] >= 0x80u) {
        return false;
      }
      ++end;
    }
    if (end >= code.size()) {
      return false;
    }
    out->name = code.data() + start;
    out->name_length = end - start;
    out->mask = mask & 15u;
    return true;
  }
};

struct InterfaceHashes {
  uint64_t no_registers = 0u, with_registers = 0u;
};

struct StreamHash {
  uint64_t state;

  explicit StreamHash(uint64_t domain) : state(MIX_START ^ domain) {}

  void Feed(uint64_t value) { state = MixStep(state, value); }

  uint64_t Finish() const { return MixFinal(state); }
};

struct OrderedAccumulator {
  uint64_t sum = 0u, xor_sum = 0u;
  uint32_t count = 0u;

  void Add(uint64_t value) {
    sum += value;
    xor_sum ^= value;
    ++count;
  }

  void Feed(StreamHash& hash) const {
    hash.Feed(count);
    hash.Feed(sum);
    hash.Feed(xor_sum);
  }
};

inline bool IsDclOpcode(uint32_t opcode) {
  return (opcode >= 88u && opcode <= 106u) || (opcode >= 113u && opcode <= 116u) ||
         (opcode >= 143u && opcode <= 162u) || opcode == 206u;
}

inline uint32_t MinimumDclLength(uint32_t opcode) {
  if (opcode == 88u || opcode == 89u || opcode == 155u || opcode == 158u || opcode == 162u) {
    return 4u;
  }
  if (opcode == 90u || opcode == 156u || opcode == 157u || opcode == 161u) {
    return 3u;
  }
  return 1u;
}

inline uint64_t DeclEntryHash(uint64_t tag, std::initializer_list<uint64_t> values) {
  uint64_t h = MixStep(MIX_START ^ tag, values.size());
  for (uint64_t value : values) {
    h = MixStep(h, value);
  }
  return MixFinal(h);
}

struct RuleSpec {
  bool is_hook = false;
  double min_id = 0.0;
  uint32_t stage = 0u;
};

inline const RuleSpec& GetRuleSpec(Rule rule) {
  static constexpr RuleSpec SPECS[RULE_COUNT] = {
      {true, 0.85, 5u},
      {true, 0.60, 0u},
      {false, 0.85, 0u},
      {false, 0.85, 0u},
      {false, 0.85, 0u},
      {false, 0.85, 0u},
      {false, 0.85, 0u},
      {false, 0.85, 0u},
  };
  return SPECS[static_cast<std::size_t>(rule)];
}

inline bool ComputeInterfaceHashes(std::span<const uint8_t> code, InterfaceHashes* out) {
  ContainerInfo container;
  if (!ReadContainer(code, &container)) {
    return false;
  }
  bool need_no_registers = false, need_with_registers = false;
  for (std::size_t rule_index = 0u; rule_index < RULE_COUNT; ++rule_index) {
    const RuleSpec& spec = GetRuleSpec(static_cast<Rule>(rule_index));
    if (spec.stage != container.stage) {
      continue;
    }
    if (spec.is_hook) {
      need_no_registers = true;
    } else {
      need_with_registers = true;
    }
  }
  if (!need_no_registers && !need_with_registers) {
    return false;
  }
  StreamHash no_registers(DOMAIN_NO_REGISTERS), with_registers(DOMAIN_WITH_REGISTERS);
  if (need_no_registers) {
    no_registers.Feed(container.stage);
  }
  if (need_with_registers) {
    with_registers.Feed(container.stage);
  }
  const auto hash_signature = [&](const ChunkRef& chunk, uint64_t marker) -> bool {
    SignatureReader reader;
    if (!reader.Init(code, chunk)) {
      return false;
    }
    if (need_no_registers) {
      no_registers.Feed(marker);
      no_registers.Feed(reader.count);
    }
    if (need_with_registers) {
      with_registers.Feed(marker);
      with_registers.Feed(reader.count);
    }
    for (uint32_t index = 0u; index < reader.count; ++index) {
      SignatureEntry entry;
      if (!reader.Read(index, &entry)) {
        return false;
      }
      const uint64_t name_hash = HashSignatureName(entry.name, entry.name_length);
      if (need_no_registers) {
        no_registers.Feed(name_hash);
        no_registers.Feed(entry.semantic_index);
        no_registers.Feed(entry.mask);
      }
      if (need_with_registers) {
        with_registers.Feed(name_hash);
        with_registers.Feed(entry.semantic_index);
        with_registers.Feed(entry.mask);
        with_registers.Feed(entry.register_index);
      }
    }
    return true;
  };
  if (!hash_signature(container.isgn, 0x4953474Eu) || !hash_signature(container.osgn, 0x4F53474Eu)) {
    return false;
  }
  OrderedAccumulator tex, uav, sampler, cbuffers;
  bool has_group = false;
  uint32_t group[3] = {0u, 0u, 0u};
  const auto word_at = [&](std::size_t index) {
    return ReadWord(code, static_cast<std::size_t>(container.code.offset) + 4ull * index);
  };
  std::size_t cursor = 2u;
  while (cursor < container.word_count) {
    const uint32_t token = word_at(cursor);
    const uint32_t opcode = token & 0x7FFu;
    if (opcode == 53u) {
      if (cursor + 1u >= container.word_count) {
        return false;
      }
      const uint32_t length = word_at(cursor + 1u);
      if (length == 0u || cursor + length > container.word_count) {
        return false;
      }
      cursor += length;
      continue;
    }
    const uint32_t length = (token >> 24u) & 127u;
    if (!IsDclOpcode(opcode)) {
      break;
    }
    if (length == 0u || cursor + length > container.word_count || length < MinimumDclLength(opcode)) {
      return false;
    }
    const auto token_at = [&](std::size_t offset) { return word_at(cursor + offset); };
    switch (opcode) {
      case 88u:
        tex.Add(DeclEntryHash(0x54455844ULL, {token_at(2u), (token >> 11u) & 31u, token_at(3u) & 15u}));
        break;
      case 89u:
        cbuffers.Add(DeclEntryHash(0x43425546ULL, {token_at(2u)}));
        break;
      case 90u:
        sampler.Add(DeclEntryHash(0x53414D50ULL, {token_at(2u)}));
        break;
      case 155u:
        group[0] = token_at(1u);
        group[1] = token_at(2u);
        group[2] = token_at(3u);
        has_group = true;
        break;
      case 156u:
        uav.Add(DeclEntryHash(0x55415644ULL, {token_at(2u), (token >> 11u) & 31u}));
        break;
      case 158u:
        uav.Add(DeclEntryHash(0x55415653ULL, {token_at(2u), token_at(3u)}));
        break;
      case 157u:
        uav.Add(DeclEntryHash(0x55415652ULL, {token_at(2u)}));
        break;
      case 161u:
        tex.Add(DeclEntryHash(0x54455852ULL, {token_at(2u)}));
        break;
      case 162u:
        tex.Add(DeclEntryHash(0x54455853ULL, {token_at(2u), token_at(3u)}));
        break;
      default:   break;
    }
    cursor += length;
  }
  if (need_no_registers) {
    tex.Feed(no_registers);
    uav.Feed(no_registers);
    sampler.Feed(no_registers);
    cbuffers.Feed(no_registers);
    no_registers.Feed(has_group ? 3u : 0u);
    if (has_group) {
      for (uint32_t value : group) {
        no_registers.Feed(value);
      }
    }
    out->no_registers = no_registers.Finish();
  } else {
    out->no_registers = 0u;
  }
  if (need_with_registers) {
    tex.Feed(with_registers);
    uav.Feed(with_registers);
    sampler.Feed(with_registers);
    cbuffers.Feed(with_registers);
    with_registers.Feed(has_group ? 3u : 0u);
    if (has_group) {
      for (uint32_t value : group) {
        with_registers.Feed(value);
      }
    }
    out->with_registers = with_registers.Finish();
  } else {
    out->with_registers = 0u;
  }
  return true;
}

// Values after UMUL keep their original ordinals because they feed the hashes.
enum class NodeKind : uint16_t {
  L = 0,
  NEG,
  SUM,
  PROD,
  UNDEF,
  INPUT_VALUE,
  CB,
  CBX,
  XT,
  ICB,
  SYS,
  ABS,
  SAT,
  DIV,
  SEL,
  IADD,
  IMAD,
  IMUL,
  IMULH,
  UMULH,
  UDIV,
  UMOD,
  NOT,
  WHEN,
  OUTPUT_VALUE,
  GET,
  SAMPLE,
  SAMPLEC,
  SAMPLECZ,
  SAMPLEL,
  SAMPLED,
  SAMPLEB,
  LOD,
  GATHER,
  GATHERC,
  LD,
  LDM,
  STORE,
  DISCARD,
  BRK,
  INFO,
  SIN,
  COS,
  ADD,
  AND,
  DDX,
  DDY,
  DP2,
  DP3,
  DP4,
  EQ,
  EXP,
  FRC,
  FTOI,
  FTOU,
  GE,
  IEQ,
  IGE,
  ILT,
  IMAX,
  IMIN,
  INE,
  INEG,
  ISHL,
  ISHR,
  ITOF,
  LOG,
  LT,
  MAD,
  MAX,
  MIN,
  MOV,
  MOVC,
  MUL,
  NE,
  OR,
  RNE,
  FLOOR,
  CEIL,
  TRUNC,
  RSQ,
  SQRT,
  ULT,
  UGE,
  UMAX,
  UMIN,
  USHR = 87,
  UTOF,
  XOR,
  RCP,
  F16,
  F32,
  BITS,
  FBH,
  FBL,
  FBS,
  UBFE,
  IBFE,
  BFI,
  REV,
  OP,
};

inline bool IsLeaf(NodeKind kind) {
  return kind == NodeKind::L || kind == NodeKind::CB || kind == NodeKind::INPUT_VALUE ||
         kind == NodeKind::SYS || kind == NodeKind::UNDEF || kind == NodeKind::XT;
}

inline uint32_t HeadCount(NodeKind kind) {
  if (kind == NodeKind::GET || kind == NodeKind::ICB) {
    return 1u;
  }
  if (kind == NodeKind::LD || kind == NodeKind::LDM) {
    return 2u;
  }
  if (kind == NodeKind::INFO) {
    return 99u;
  }
  if ((kind >= NodeKind::SAMPLE && kind <= NodeKind::GATHERC) || kind == NodeKind::STORE ||
      kind == NodeKind::OUTPUT_VALUE || kind == NodeKind::CBX) {
    return 3u;
  }
  return 0u;
}

inline bool IsCommutative(NodeKind kind) {
  switch (kind) {
    case NodeKind::SUM:
    case NodeKind::PROD:
    case NodeKind::EQ:
    case NodeKind::NE:
    case NodeKind::IEQ:
    case NodeKind::INE:
    case NodeKind::MAX:
    case NodeKind::MIN:
    case NodeKind::IMAX:
    case NodeKind::IMIN:
    case NodeKind::UMAX:
    case NodeKind::UMIN:
    case NodeKind::OR:
    case NodeKind::AND:
    case NodeKind::XOR:
    case NodeKind::IADD:
    case NodeKind::IMUL: return true;
    default:             return false;
  }
}

inline uint64_t KindTag(NodeKind kind, uint32_t opcode = 0u) {
  return kind == NodeKind::OP ? 0x4F500000ULL + opcode : static_cast<uint64_t>(kind) + 1u;
}

inline constexpr std::array<NodeKind, 142> OPCODE_KINDS = [] {
  std::array<NodeKind, 142> table{};
  for (auto& entry : table) {
    entry = NodeKind::UNDEF;
  }
  table[0] = NodeKind::ADD;
  table[1] = NodeKind::AND;
  table[11] = NodeKind::DDX;
  table[12] = NodeKind::DDY;
  table[14] = NodeKind::DIV;
  table[15] = NodeKind::DP2;
  table[16] = NodeKind::DP3;
  table[17] = NodeKind::DP4;
  table[24] = NodeKind::EQ;
  table[25] = NodeKind::EXP;
  table[26] = NodeKind::FRC;
  table[27] = NodeKind::FTOI;
  table[28] = NodeKind::FTOU;
  table[29] = NodeKind::GE;
  table[30] = NodeKind::IADD;
  table[32] = NodeKind::IEQ;
  table[33] = NodeKind::IGE;
  table[34] = NodeKind::ILT;
  table[35] = NodeKind::IMAD;
  table[36] = NodeKind::IMAX;
  table[37] = NodeKind::IMIN;
  table[39] = NodeKind::INE;
  table[40] = NodeKind::INEG;
  table[41] = NodeKind::ISHL;
  table[42] = NodeKind::ISHR;
  table[43] = NodeKind::ITOF;
  table[47] = NodeKind::LOG;
  table[49] = NodeKind::LT;
  table[50] = NodeKind::MAD;
  table[51] = NodeKind::MIN;
  table[52] = NodeKind::MAX;
  table[54] = NodeKind::MOV;
  table[55] = NodeKind::MOVC;
  table[56] = NodeKind::MUL;
  table[57] = NodeKind::NE;
  table[59] = NodeKind::NOT;
  table[60] = NodeKind::OR;
  table[64] = NodeKind::RNE;
  table[65] = NodeKind::FLOOR;
  table[66] = NodeKind::CEIL;
  table[67] = NodeKind::TRUNC;
  table[68] = NodeKind::RSQ;
  table[69] = NodeKind::SAMPLE;
  table[70] = NodeKind::SAMPLEC;
  table[71] = NodeKind::SAMPLECZ;
  table[72] = NodeKind::SAMPLEL;
  table[73] = NodeKind::SAMPLED;
  table[74] = NodeKind::SAMPLEB;
  table[75] = NodeKind::SQRT;
  table[79] = NodeKind::ULT;
  table[80] = NodeKind::UGE;
  table[82] = NodeKind::IMAD;
  table[83] = NodeKind::UMAX;
  table[84] = NodeKind::UMIN;
  table[85] = NodeKind::USHR;
  table[86] = NodeKind::UTOF;
  table[87] = NodeKind::XOR;
  table[108] = NodeKind::LOD;
  table[109] = NodeKind::GATHER;
  table[122] = NodeKind::DDX;
  table[123] = NodeKind::DDX;
  table[124] = NodeKind::DDY;
  table[125] = NodeKind::DDY;
  table[126] = NodeKind::GATHERC;
  table[129] = NodeKind::RCP;
  table[130] = NodeKind::F16;
  table[131] = NodeKind::F32;
  table[134] = NodeKind::BITS;
  table[135] = NodeKind::FBH;
  table[136] = NodeKind::FBL;
  table[137] = NodeKind::FBS;
  table[138] = NodeKind::UBFE;
  table[139] = NodeKind::IBFE;
  table[140] = NodeKind::BFI;
  table[141] = NodeKind::REV;
  return table;
}();

template <std::size_t CAPACITY>
struct SmallArgs {
  std::array<uint32_t, CAPACITY> inline_data{};
  std::vector<uint32_t> spill;
  bool spilled = false;
  uint32_t count = 0u;

  void clear() {
    spill.clear();
    spilled = false;
    count = 0u;
  }

  void push_back(uint32_t value) {
    if (!spilled && count < CAPACITY) {
      inline_data[count++] = value;
      return;
    }
    if (!spilled) {
      spill.assign(inline_data.begin(), inline_data.begin() + count);
      spilled = true;
    }
    spill.push_back(value);
    ++count;
  }

  uint32_t* data() { return spilled ? spill.data() : inline_data.data(); }

  const uint32_t* data() const { return spilled ? spill.data() : inline_data.data(); }

  uint32_t size() const { return count; }
};

enum class RegKind : uint8_t {
  TEMP,
  INDEXABLE_TEMP,
  OUTPUT,
};

struct RegKey {
  RegKind kind = RegKind::TEMP;
  uint32_t base = 0u, index = 0u, component = 0u;

  bool operator==(const RegKey& other) const {
    return kind == other.kind && base == other.base && index == other.index && component == other.component;
  }
};

struct RegKeyHash {
  std::size_t operator()(const RegKey& key) const {
    uint64_t h = MixStep(MIX_START, static_cast<uint64_t>(key.kind));
    h = MixStep(h, key.base);
    h = MixStep(h, key.index);
    h = MixStep(h, key.component);
    return static_cast<std::size_t>(MixFinal(h));
  }
};

using RegMap = std::unordered_map<RegKey, uint32_t, RegKeyHash>;

inline bool PlaceKeyLess(const references::PlaceKey& lhs, const references::PlaceKey& rhs) {
  if (lhs.kind != rhs.kind) {
    return lhs.kind < rhs.kind;
  }
  if (lhs.a != rhs.a) {
    return lhs.a < rhs.a;
  }
  return lhs.b != rhs.b ? lhs.b < rhs.b : lhs.c < rhs.c;
}

struct RoleKeyHasher {
  std::size_t operator()(const references::RoleKey& key) const {
    return static_cast<std::size_t>(MixValues(0x524F4C45ULL, {key.depth, key.hash}));
  }
};

struct Operand {
  struct Index {
    uint32_t value = 0u;
    int32_t relative = -1;
  };

  uint8_t type = 0u, index_count = 0u, modifier = 0u, component_mask = 0u;
  std::array<Index, 3> indices{};
  std::array<uint32_t, 4> immediate{};
  std::array<uint8_t, 4> swizzle{};
};

struct ComponentList {
  std::array<uint8_t, 4> values{};
  uint32_t count = 0u;
};

struct TextureInfo {
  uint8_t kind = 0u;
  uint32_t dimension = 3u;
};  // kind: 0 typed, 1 raw, 2 structured

class Shader {
 public:
  bool ok = false;
  std::vector<uint32_t> tokens;
  std::vector<std::string> names;
  std::unordered_map<std::string, uint32_t> name_ids;
  std::unordered_map<uint32_t, uint32_t> fallback_names;

  struct Node {
    NodeKind kind = NodeKind::UNDEF;
    uint32_t opcode = 0u, name_id = 0u, arg_offset = 0u, arg_count = 0u;
  };

  std::vector<Node> nodes;
  std::vector<uint32_t> arg_pool;

  struct NodeSlot {
    uint64_t hash = 0u;
    uint32_t id = 0u;
  };  // id = node index + 1; zero is empty
  std::vector<NodeSlot> node_table;
  std::size_t node_table_mask = 0u, node_table_count = 0u;
  std::vector<uint32_t> roots;
  std::unordered_map<uint32_t, TextureInfo> textures;
  RegMap reg;
  std::unordered_map<uint64_t, uint32_t> input_names;
  std::vector<Operand> nested_arena, operands;

  struct StackEntry {
    uint32_t condition = 0u;
    RegMap before;
    std::optional<RegMap> after_then;
  };

  std::vector<StackEntry> stack;

  uint32_t Arg(uint32_t node_id, uint32_t index) const { return arg_pool[nodes[node_id].arg_offset + index]; }

  uint32_t ArgCount(uint32_t node_id) const { return nodes[node_id].arg_count; }

  uint32_t Arg(const Node& node, uint32_t index) const { return arg_pool[node.arg_offset + index]; }

  uint32_t AddName(const std::string& name) {
    auto it = name_ids.find(name);
    if (it != name_ids.end()) {
      return it->second;
    }
    const uint32_t id = static_cast<uint32_t>(names.size());
    names.push_back(name);
    name_ids.emplace(name, id);
    return id;
  }

  uint32_t FallbackName(uint32_t register_index) {
    auto it = fallback_names.find(register_index);
    if (it != fallback_names.end()) {
      return it->second;
    }
    const uint32_t id = AddName("v" + std::to_string(register_index));
    fallback_names.emplace(register_index, id);
    return id;
  }

  uint32_t Intern(NodeKind kind, uint32_t opcode, uint32_t name_id, const uint32_t* args, uint32_t count) {
    if (node_table.empty()) {
      node_table.assign(256u, NodeSlot{});
      node_table_mask = 255u;
    } else if ((node_table_count + 1u) * 2u > node_table.size()) {
      const std::size_t capacity = node_table.size() * 2u, mask = capacity - 1u;
      std::vector<NodeSlot> next(capacity);
      for (const NodeSlot& slot : node_table) {
        if (slot.id == 0u) {
          continue;
        }
        std::size_t pos = static_cast<std::size_t>(slot.hash) & mask;
        while (next[pos].id != 0u) {
          pos = (pos + 1u) & mask;
        }
        next[pos] = slot;
      }
      node_table.swap(next);
      node_table_mask = mask;
    }
    uint64_t key = MixStep(MixStep(MIX_START ^ KindTag(kind, opcode), name_id), count);
    for (uint32_t index = 0u; index < count; ++index) {
      key = MixStep(key, args[index]);
    }
    key = MixFinal(key);
    std::size_t pos = static_cast<std::size_t>(key) & node_table_mask;
    while (node_table[pos].id != 0u) {
      if (node_table[pos].hash == key) {
        const uint32_t existing = node_table[pos].id - 1u;
        const Node& node = nodes[existing];
        bool equal = node.kind == kind && node.opcode == opcode && node.name_id == name_id && node.arg_count == count;
        for (uint32_t index = 0u; equal && index < count; ++index) {
          equal = arg_pool[node.arg_offset + index] == args[index];
        }
        if (equal) {
          return existing;
        }
      }
      pos = (pos + 1u) & node_table_mask;
    }
    const uint32_t id = static_cast<uint32_t>(nodes.size()), offset = static_cast<uint32_t>(arg_pool.size());
    if (count != 0u) {
      arg_pool.insert(arg_pool.end(), args, args + count);
    }
    nodes.push_back(Node{kind, opcode, name_id, offset, count});
    node_table[pos] = NodeSlot{key, id + 1u};
    ++node_table_count;
    return id;
  }

  uint32_t Mk(NodeKind kind, std::initializer_list<uint32_t> args = {}) {
    return Intern(kind, 0u, 0u, args.size() ? args.begin() : nullptr, static_cast<uint32_t>(args.size()));
  }

  uint32_t MkOp(uint32_t opcode, const uint32_t* args, uint32_t count) {
    return Intern(NodeKind::OP, opcode, 0u, args, count);
  }

  uint32_t MkIn(uint32_t name_id, uint32_t component) {
    return Intern(NodeKind::INPUT_VALUE, 0u, name_id, &component, 1u);
  }

  uint32_t Lit(uint32_t value) { return Intern(NodeKind::L, 0u, 0u, &value, 1u); }

  uint32_t Neg(uint32_t node_id) {
    const Node node = nodes[node_id];
    if (node.kind == NodeKind::NEG) {
      return Arg(node_id, 0u);
    }
    if (node.kind == NodeKind::L) {
      return Lit(Arg(node_id, 0u) ^ 0x80000000u);
    }
    return Mk(NodeKind::NEG, {node_id});
  }

  uint32_t Summ(const uint32_t* args, std::size_t count) {
    SmallArgs<64> terms;
    for (std::size_t index = 0; index < count; ++index) {
      const uint32_t term = args[index];
      const Node node = nodes[term];
      if (node.kind == NodeKind::SUM && node.arg_count < 13u) {
        for (uint32_t i = 0u; i < node.arg_count; ++i) {
          terms.push_back(Arg(term, i));
        }
      } else if (node.kind == NodeKind::NEG) {
        const uint32_t inner = Arg(term, 0u);
        const Node inner_node = nodes[inner];
        if (inner_node.kind == NodeKind::SUM && inner_node.arg_count < 13u) {
          for (uint32_t i = 0u; i < inner_node.arg_count; ++i) {
            terms.push_back(Neg(Arg(inner, i)));
          }
        } else {
          terms.push_back(term);
        }
      } else if (!(node.kind == NodeKind::L && (Arg(term, 0u) & 0x7fffffffu) == 0u)) {
        terms.push_back(term);
      }
    }
    if (terms.size() == 0u) {
      return Lit(0u);
    }
    if (terms.size() == 1u) {
      return terms.data()[0u];
    }
    std::sort(terms.data(), terms.data() + terms.size());
    return Intern(NodeKind::SUM, 0u, 0u, terms.data(), terms.size());
  }

  uint32_t Summ(std::initializer_list<uint32_t> args) { return Summ(args.begin(), args.size()); }

  uint32_t Prod(const uint32_t* args, std::size_t count) {
    SmallArgs<64> factors;
    uint32_t sign = 0u;
    for (std::size_t index = 0; index < count; ++index) {
      uint32_t factor = args[index];
      if (nodes[factor].kind == NodeKind::NEG) {
        sign ^= 1u;
        factor = Arg(factor, 0u);
      }
      const Node node = nodes[factor];
      if (node.kind == NodeKind::PROD && node.arg_count < 13u) {
        for (uint32_t i = 0u; i < node.arg_count; ++i) {
          factors.push_back(Arg(factor, i));
        }
      } else if (node.kind == NodeKind::L && (Arg(factor, 0u) & 0x7fffffffu) == 0x3f800000u) {
        sign ^= (Arg(factor, 0u) >> 31u) & 1u;
      } else if (node.kind == NodeKind::L && (Arg(factor, 0u) >> 31u) != 0u) {
        sign ^= 1u;
        factors.push_back(Lit(Arg(factor, 0u) & 0x7fffffffu));
      } else {
        factors.push_back(factor);
      }
    }
    uint32_t result = 0u;
    if (factors.size() == 0u) {
      result = Lit(0x3f800000u);
    } else if (factors.size() == 1u) {
      result = factors.data()[0u];
    } else {
      std::sort(factors.data(), factors.data() + factors.size());
      result = Intern(NodeKind::PROD, 0u, 0u, factors.data(), factors.size());
    }
    return sign ? Neg(result) : result;
  }

  uint32_t Prod(std::initializer_list<uint32_t> args) { return Prod(args.begin(), args.size()); }

  // Parses one DXBC operand: token, optional modifiers, index dimensions and swizzle.
  // Types follow DXBC: 0 temp, 1 input, 3 indexable temp, 4 immediate32, 8 constant buffer,
  // 9 immediate constant buffer, 13 null; other types are outputs or system values.
  bool ParseOperand(std::size_t* cursor, std::size_t limit, Operand* out, int depth) {
    std::size_t pos = *cursor;
    if (depth > 32 || pos >= tokens.size() || pos >= limit) {
      return false;
    }
    const uint32_t token = tokens[pos++];
    uint32_t modifier = 0u, extended = token >> 31u;
    while (extended != 0u) {
      if (pos >= limit) {
        return false;
      }
      const uint32_t extension = tokens[pos++];
      extended = extension >> 31u;
      if ((extension & 63u) == 1u) {
        modifier = (extension >> 6u) & 255u;
      }
    }
    const uint32_t component_bits = token & 3u;
    const uint32_t component_count =
        component_bits == 0u ? 0u : (component_bits == 1u ? 1u : (component_bits == 2u ? 4u : 0u));
    const uint32_t selection_mode = (token >> 2u) & 3u, packed = (token >> 4u) & 255u;
    const uint32_t type = (token >> 12u) & 255u, dimension = (token >> 20u) & 3u;
    *out = Operand{};
    out->type = static_cast<uint8_t>(type);
    out->modifier = static_cast<uint8_t>(modifier);
    if (type == 4u) {  // Immediate32: a scalar repeats across all four lanes.
      const uint32_t count = component_count == 4u ? 4u : 1u;
      if (pos + count > limit) {
        return false;
      }
      const uint32_t value = tokens[pos];
      for (uint32_t i = 0u; i < 4u; ++i) {
        out->immediate[i] = component_count == 4u ? tokens[pos + i] : value;
      }
      out->swizzle = {{0u, 1u, 2u, 3u}};
      out->component_mask = 15u;
      *cursor = pos + count;
      return true;
    }
    out->index_count = static_cast<uint8_t>(dimension);
    for (uint32_t d = 0u; d < dimension; ++d) {
      const uint32_t representation = (token >> (22u + 3u * d)) & 7u;
      uint32_t value = 0u;
      int32_t relative = -1;
      if (representation == 0u || representation == 3u) {
        if (pos >= limit) {
          return false;
        }
        value = tokens[pos++];
      } else if (representation == 1u || representation == 4u) {
        if (pos + 1u >= limit) {
          return false;
        }
        value = tokens[pos + 1u];
        pos += 2u;
      }
      if (representation == 2u || representation == 3u || representation == 4u) {
        Operand nested;
        if (!ParseOperand(&pos, limit, &nested, depth + 1) || nested_arena.size() >= 0x7FFFFFFFu) {
          return false;
        }
        relative = static_cast<int32_t>(nested_arena.size());
        nested_arena.push_back(nested);
      }
      out->indices[d] = Operand::Index{value, relative};
    }
    // Four-component operands carry a mask or swizzle; scalars use component 0.
    if (component_count == 4u) {
      if (selection_mode == 0u) {
        out->swizzle = {{0u, 1u, 2u, 3u}};
        out->component_mask = static_cast<uint8_t>(packed & 15u);
      } else if (selection_mode == 1u) {
        for (uint32_t i = 0u; i < 4u; ++i) {
          out->swizzle[i] = static_cast<uint8_t>((packed >> (2u * i)) & 3u);
        }
        out->component_mask = 15u;
      } else {
        const uint8_t component = static_cast<uint8_t>(packed & 3u);
        out->swizzle = {{component, component, component, component}};
        out->component_mask = 1u;
      }
    } else {
      out->swizzle = {{0u, 0u, 0u, 0u}};
      out->component_mask = 1u;
    }
    *cursor = pos;
    return true;
  }

  ComponentList Comps(const Operand& operand) const {
    ComponentList result;
    for (uint32_t component = 0u; component < 4u; ++component) {
      if (((operand.component_mask >> component) & 1u) != 0u) {
        result.values[result.count++] = static_cast<uint8_t>(component);
      }
    }
    return result;
  }

  uint32_t Read(const Operand& operand, uint32_t component) {
    const uint32_t swizzled = operand.swizzle[component];
    uint32_t result = 0u;
    if (operand.type == 4u) {  // Immediate32.
      result = Lit(operand.immediate[swizzled]);
    } else if (operand.type == 0u) {  // Temp register.
      if (operand.index_count < 1u) {
        ok = false;
        return 0u;
      }
      auto it = reg.find(RegKey{RegKind::TEMP, operand.indices[0].value, 0u, swizzled});
      result = it == reg.end() ? Mk(NodeKind::UNDEF) : it->second;
    } else if (operand.type == 1u) {  // Input register, matched to its signature semantic.
      if (operand.index_count < 1u) {
        ok = false;
        return 0u;
      }
      const uint32_t register_index = operand.indices[operand.index_count - 1u].value;
      auto it = input_names.find((static_cast<uint64_t>(register_index) << 2u) | swizzled);
      result = MkIn(it == input_names.end() ? FallbackName(register_index) : it->second, swizzled);
    } else if (operand.type == 8u) {  // Constant buffer.
      if (operand.index_count < 1u) {
        ok = false;
        return 0u;
      }
      const uint32_t buffer = operand.indices[0].value;
      const uint32_t row = operand.indices[operand.index_count - 1u].value;
      const int32_t relative = operand.indices[operand.index_count - 1u].relative;
      if (relative < 0) {
        result = Mk(NodeKind::CB, {buffer, row, swizzled});
      } else {
        const uint32_t rel_node = Read(nested_arena[static_cast<std::size_t>(relative)], 0u);
        if (!ok) {
          return 0u;
        }
        result = Mk(NodeKind::CBX, {buffer, row, swizzled, rel_node});
      }
    } else if (operand.type == 3u) {  // Indexable temp array.
      if (operand.index_count < 2u) {
        ok = false;
        return 0u;
      }
      const bool direct = operand.indices[1].relative < 0;
      auto it = reg.end();
      if (direct) {
        it = reg.find(RegKey{RegKind::INDEXABLE_TEMP, operand.indices[0].value, operand.indices[1].value, swizzled});
      }
      result = it == reg.end() ? Mk(NodeKind::XT, {operand.indices[0].value, swizzled}) : it->second;
    } else if (operand.type == 9u) {  // Immediate constant buffer.
      if (operand.index_count < 1u) {
        ok = false;
        return 0u;
      }
      const Operand::Index index = operand.indices[0];
      if (index.relative < 0) {
        result = Mk(NodeKind::ICB, {swizzled, Lit(index.value)});
      } else {
        const uint32_t child = Read(nested_arena[static_cast<std::size_t>(index.relative)], 0u);
        if (!ok) {
          return 0u;
        }
        result = Mk(NodeKind::ICB, {swizzled, child});
      }
    } else if (operand.type == 2u || operand.type == 12u || operand.type == 38u ||
               operand.type == 39u || operand.type == 15u) {
      // Output registers (including depth and coverage).
      const uint32_t undef = Mk(NodeKind::UNDEF);
      auto it = reg.find(RegKey{RegKind::OUTPUT, operand.type,
                                operand.index_count ? operand.indices[0].value : 0u, swizzled});
      result = it == reg.end() ? undef : it->second;
    } else {  // System-value or other operand type.
      result = Mk(NodeKind::SYS, {operand.type, swizzled});
    }
    if (!ok) {
      return 0u;
    }
    if ((operand.modifier & 2u) != 0u) {
      result = Mk(NodeKind::ABS, {nodes[result].kind == NodeKind::NEG ? Arg(result, 0u) : result});
    }
    if ((operand.modifier & 1u) != 0u) {
      result = Neg(result);
    }
    return result;
  }

  void Write(const Operand& operand, uint32_t component, uint32_t value, bool saturate = false) {
    if (operand.type == 13u) {  // Null destination: discard.
      return;
    }
    if (saturate) {
      value = Mk(NodeKind::SAT, {value});
    }
    if (operand.type == 0u) {
      if (operand.index_count < 1u) {
        ok = false;
        return;
      }
      reg[RegKey{RegKind::TEMP, operand.indices[0].value, 0u, component}] = value;
    } else if (operand.type == 3u) {
      if (operand.index_count < 2u) {
        ok = false;
        return;
      }
      const uint32_t stored = operand.indices[1].relative >= 0
                                  ? Mk(NodeKind::XT, {operand.indices[0].value, component})
                                  : value;
      reg[RegKey{RegKind::INDEXABLE_TEMP, operand.indices[0].value, operand.indices[1].value, component}] = stored;
    } else {
      reg[RegKey{RegKind::OUTPUT, operand.type,
                 operand.index_count ? operand.indices[0].value : 0u, component}] = value;
    }
  }

  void WriteSwizzled(const Operand& dest, const std::array<uint8_t, 4>& swizzle, uint32_t source,
                     bool saturate = false) {
    const ComponentList comps = Comps(dest);
    std::array<uint32_t, 4> values{};
    for (uint32_t index = 0u; index < comps.count; ++index) {
      values[index] = Mk(NodeKind::GET, {swizzle[comps.values[index]], source});
    }
    for (uint32_t index = 0u; index < comps.count; ++index) {
      Write(dest, comps.values[index], values[index], saturate);
    }
  }

  uint32_t Cond(const Operand& operand, bool nonzero) {
    const uint32_t condition = Read(operand, 0u);
    if (!ok) {
      return 0u;
    }
    return nonzero ? condition : Mk(NodeKind::NOT, {condition});
  }

  uint32_t Imul(uint32_t lhs, uint32_t rhs) {
    const uint32_t pairs[2][2] = {{lhs, rhs}, {rhs, lhs}};
    for (const auto& pair : pairs) {
      const uint32_t first = pair[0], second = pair[1];
      if (nodes[first].kind != NodeKind::L) {
        continue;
      }
      uint32_t value = Arg(first, 0u), other = second;
      const Node other_node = nodes[other];
      if (other_node.kind == NodeKind::IMUL && nodes[Arg(other, 0u)].kind == NodeKind::L) {
        value *= Arg(Arg(other, 0u), 0u);
        other = Arg(other, 1u);
      } else if (other_node.kind == NodeKind::IMUL && nodes[Arg(other, 1u)].kind == NodeKind::L) {
        value *= Arg(Arg(other, 1u), 0u);
        other = Arg(other, 0u);
      }
      if (value == 1u) {
        return other;
      }
      const uint32_t literal = Lit(value);
      return Mk(NodeKind::IMUL, {std::min(literal, other), std::max(literal, other)});
    }
    return Mk(NodeKind::IMUL, {std::min(lhs, rhs), std::max(lhs, rhs)});
  }

  uint32_t Alu(NodeKind operation, const uint32_t* args, std::size_t count) {
    if (operation == NodeKind::MOV) {
      if (count == 0u) {
        ok = false;
        return 0u;
      }
      return args[0];
    }
    if (operation == NodeKind::ADD) {
      return Summ(args, count);
    }
    if (operation == NodeKind::MUL) {
      return Prod(args, count);
    }
    if (operation == NodeKind::MAD || operation == NodeKind::IMAD) {
      if (count < 3u) {
        ok = false;
        return 0u;
      }
      if (operation == NodeKind::MAD) {
        return Summ({Prod({args[0], args[1]}), args[2]});
      }
      const uint32_t product = Imul(args[0], args[1]);
      return Mk(NodeKind::IADD, {std::min(product, args[2]), std::max(product, args[2])});
    }
    if (operation == NodeKind::RCP) {
      if (count == 0u) {
        ok = false;
        return 0u;
      }
      return Mk(NodeKind::DIV, {Lit(0x3f800000u), args[0]});
    }
    if (operation == NodeKind::MOVC) {
      return Intern(NodeKind::SEL, 0u, 0u, args, static_cast<uint32_t>(count));
    }
    if (operation == NodeKind::AND) {
      if (count < 2u) {
        ok = false;
        return 0u;
      }
      const uint32_t pairs[2][2] = {{0u, 1u}, {1u, 0u}};
      for (const auto& pair : pairs) {
        const NodeKind other_kind = nodes[args[pair[1]]].kind;
        const bool comparison_result =
            other_kind == NodeKind::LT || other_kind == NodeKind::GE || other_kind == NodeKind::EQ ||
            other_kind == NodeKind::NE || other_kind == NodeKind::IEQ || other_kind == NodeKind::INE ||
            other_kind == NodeKind::ILT || other_kind == NodeKind::IGE || other_kind == NodeKind::ULT ||
            other_kind == NodeKind::UGE;
        if (nodes[args[pair[0]]].kind == NodeKind::L && comparison_result) {
          return Mk(NodeKind::SEL, {args[pair[1]], args[pair[0]], Lit(0u)});
        }
      }
    }
    if (IsCommutative(operation)) {
      SmallArgs<32> sorted;
      for (std::size_t index = 0u; index < count; ++index) {
        sorted.push_back(args[index]);
      }
      std::sort(sorted.data(), sorted.data() + sorted.size());
      return Intern(operation, 0u, 0u, sorted.data(), sorted.size());
    }
    return Intern(operation, 0u, 0u, args, static_cast<uint32_t>(count));
  }

  uint32_t SampleDim(uint32_t slot) const {
    auto it = textures.find(slot);
    if (it == textures.end() || it->second.kind != 0u) {
      return 2u;
    }
    static constexpr uint32_t COMPONENTS[13] = {2u, 1u, 1u, 2u, 2u, 3u, 3u, 2u, 3u, 3u, 4u, 1u, 1u};
    return it->second.dimension < 13u ? COMPONENTS[it->second.dimension] : 2u;
  }

  void AddRoot(uint32_t node_id) {
    for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
      const uint32_t condition = it->after_then.has_value() ? Mk(NodeKind::NOT, {it->condition}) : it->condition;
      node_id = Mk(NodeKind::WHEN, {condition, node_id});
    }
    roots.push_back(node_id);
  }

  struct PendingWrite {
    Operand dest;
    uint32_t component = 0u, value = 0u;
  };

  bool Run() {
    const std::size_t token_count = tokens.size();
    std::size_t cursor = 2u;
    stack.clear();
    while (cursor < token_count) {
      const uint32_t token = tokens[cursor], opcode = token & 0x7FFu;
      // Custom data chunk (immediate constant buffer contents): not an instruction, so skipped.
      if (opcode == 53u) {
        if (cursor + 1u >= token_count) {
          return false;
        }
        const uint32_t length = tokens[cursor + 1u];
        if (length == 0u || cursor + length > token_count) {
          return false;
        }
        cursor += length;
        continue;
      }
      const uint32_t length = (token >> 24u) & 127u;
      // Declarations: only texture dimensions and raw/structured kinds matter later.
      if (IsDclOpcode(opcode)) {
        if (length == 0u || cursor + length > token_count || length < MinimumDclLength(opcode)) {
          return false;
        }
        if (opcode == 88u) {
          textures[tokens[cursor + 2u]] = TextureInfo{0u, (token >> 11u) & 31u};
        } else if (opcode == 161u) {
          textures[tokens[cursor + 2u]] = TextureInfo{1u, 0u};
        } else if (opcode == 162u) {
          textures[tokens[cursor + 2u]] = TextureInfo{2u, 0u};
        }
        cursor += length;
        continue;
      }
      if (length == 0u || cursor + length > token_count) {
        return false;
      }
      const bool known_opcode =
          opcode <= 106u || (opcode >= 108u && opcode <= 111u) || (opcode >= 113u && opcode <= 116u) ||
          (opcode >= 121u && opcode <= 190u) || opcode == 206u;
      if (!known_opcode) {
        return false;
      }
      if (opcode == 4u || opcode == 5u || opcode == 48u || opcode == 76u) {
        return false;
      }
      std::size_t operand_cursor = cursor + 1u;
      uint32_t extended = token >> 31u, offset = 0u;
      while (extended != 0u) {
        if (operand_cursor >= cursor + length) {
          return false;
        }
        const uint32_t extension = tokens[operand_cursor++];
        extended = extension >> 31u;
        if ((extension & 63u) == 1u) {
          offset = (extension >> 9u) & 0xfffu;
        }
      }
      operands.clear();
      while (operand_cursor < cursor + length) {
        Operand operand;
        if (!ParseOperand(&operand_cursor, cursor + length, &operand, 0)) {
          return false;
        }
        operands.push_back(operand);
      }
      if (operand_cursor != cursor + length) {
        return false;
      }
      const bool saturate = (token & SATURATE_BIT) != 0u, nonzero = (token & NONZERO_BIT) != 0u;
      cursor += length;
      const NodeKind operation = opcode < OPCODE_KINDS.size() ? OPCODE_KINDS[opcode] : NodeKind::UNDEF;
      if (operation != NodeKind::UNDEF) {
        // Sample, gather and lod: coordinates plus optional extra operands.
        if (operation >= NodeKind::SAMPLE && operation <= NodeKind::GATHERC) {
          if (operands.size() < 4u || operands[2].index_count < 1u || operands[3].index_count < 1u) {
            return false;
          }
          const uint32_t texture_slot = operands[2].indices[0].value, dimension = SampleDim(texture_slot);
          SmallArgs<32> node_args;
          node_args.push_back(texture_slot);
          node_args.push_back(operands[3].indices[0].value);
          node_args.push_back(offset);
          for (uint32_t component = 0u; component < dimension; ++component) {
            node_args.push_back(Read(operands[1], component));
            if (!ok) {
              return false;
            }
          }
          for (std::size_t operand_index = 4u; operand_index < operands.size(); ++operand_index) {
            const uint32_t count = operation == NodeKind::SAMPLED ? dimension : 1u;
            for (uint32_t component = 0u; component < count; ++component) {
              node_args.push_back(Read(operands[operand_index], component));
              if (!ok) {
                return false;
              }
            }
          }
          const uint32_t result = Intern(operation, 0u, 0u, node_args.data(), node_args.size());
          WriteSwizzled(operands[0], operands[2].swizzle, result, saturate);
        } else {
          if (operands.empty()) {
            return false;
          }
          // dp2 / dp3 / dp4: dot products.
          if (operation == NodeKind::DP2 || operation == NodeKind::DP3 || operation == NodeKind::DP4) {
            if (operands.size() < 3u) {
              return false;
            }
            const uint32_t dimension = operation == NodeKind::DP2 ? 2u : (operation == NodeKind::DP3 ? 3u : 4u);
            SmallArgs<8> products;
            for (uint32_t component = 0u; component < dimension; ++component) {
              const uint32_t first = Read(operands[1], component), second = Read(operands[2], component);
              if (!ok) {
                return false;
              }
              products.push_back(Prod({first, second}));
            }
            const uint32_t result = Summ(products.data(), products.size());
            const ComponentList comps = Comps(operands[0]);
            for (uint32_t index = 0u; index < comps.count; ++index) {
              Write(operands[0], comps.values[index], result, saturate);
            }
          } else {
            // Other ALU operations compute each destination component.
            const ComponentList comps = Comps(operands[0]);
            std::array<uint32_t, 4> values{};
            for (uint32_t index = 0u; index < comps.count; ++index) {
              const uint32_t component = comps.values[index];
              SmallArgs<16> args;
              for (std::size_t operand_index = 1u; operand_index < operands.size(); ++operand_index) {
                args.push_back(Read(operands[operand_index], component));
                if (!ok) {
                  return false;
                }
              }
              values[index] = Alu(operation, args.data(), args.size());
              if (!ok) {
                return false;
              }
            }
            for (uint32_t index = 0u; index < comps.count; ++index) {
              Write(operands[0], comps.values[index], values[index], saturate);
            }
          }
        }
      } else if (opcode == 45u || opcode == 46u) {  // ld / ld_ms: texture loads.
        if (operands.size() < 3u || operands[2].index_count < 1u) {
          return false;
        }
        const uint32_t texture_slot = operands[2].indices[0].value, dimension = SampleDim(texture_slot);
        SmallArgs<32> node_args;
        node_args.push_back(texture_slot);
        node_args.push_back(offset);
        for (uint32_t component = 0u; component < dimension; ++component) {
          node_args.push_back(Read(operands[1], component));
          if (!ok) {
            return false;
          }
        }
        for (std::size_t operand_index = 3u; operand_index < operands.size(); ++operand_index) {
          node_args.push_back(Read(operands[operand_index], 0u));
          if (!ok) {
            return false;
          }
        }
        const uint32_t result = Intern(NodeKind::LD, 0u, 0u, node_args.data(), node_args.size());
        WriteSwizzled(operands[0], operands[2].swizzle, result);
      } else if (opcode == 163u || opcode == 165u || opcode == 167u) {
        // ld_uav_typed / ld_raw / ld_structured: indexed loads.
        if (operands.empty() || operands.back().index_count < 1u) {
          return false;
        }
        const Operand& source = operands.back();
        SmallArgs<32> node_args;
        node_args.push_back(source.type);
        node_args.push_back(source.indices[0].value);
        for (std::size_t operand_index = 1u; operand_index + 1u < operands.size(); ++operand_index) {
          const uint32_t count = opcode == 163u ? 3u : 1u;
          for (uint32_t component = 0u; component < count; ++component) {
            node_args.push_back(Read(operands[operand_index], component));
            if (!ok) {
              return false;
            }
          }
        }
        WriteSwizzled(operands[0], source.swizzle, Intern(NodeKind::LDM, 0u, 0u, node_args.data(), node_args.size()));
      } else if (opcode == 164u || opcode == 166u || opcode == 168u) {
        // store_uav_typed / store_raw / store_structured: indexed stores.
        if (operands.empty() || operands[0].index_count < 1u) {
          return false;
        }
        SmallArgs<16> coords;
        for (std::size_t operand_index = 1u; operand_index + 1u < operands.size(); ++operand_index) {
          const uint32_t count = opcode == 164u ? 2u : 1u;
          for (uint32_t component = 0u; component < count; ++component) {
            coords.push_back(Read(operands[operand_index], component));
            if (!ok) {
              return false;
            }
          }
        }
        const ComponentList comps = Comps(operands[0]);
        for (uint32_t index = 0u; index < comps.count; ++index) {
          const uint32_t component = comps.values[index], value = Read(operands.back(), component);
          if (!ok) {
            return false;
          }
          SmallArgs<32> node_args;
          node_args.push_back(operands[0].type);
          node_args.push_back(operands[0].indices[0].value);
          node_args.push_back(component);
          for (uint32_t coord = 0u; coord < coords.size(); ++coord) {
            node_args.push_back(coords.data()[coord]);
          }
          node_args.push_back(value);
          AddRoot(Intern(NodeKind::STORE, 0u, 0u, node_args.data(), node_args.size()));
        }
      } else if (opcode == 77u) {  // sincos: two results, sine and cosine.
        if (operands.size() < 3u) {
          return false;
        }
        std::array<PendingWrite, 8> pending{};
        std::size_t pending_count = 0u;
        const NodeKind kinds[2] = {NodeKind::SIN, NodeKind::COS};
        for (uint32_t dest_index = 0u; dest_index < 2u; ++dest_index) {
          const Operand& dest = operands[dest_index];
          if (dest.type == 13u) {
            continue;
          }
          const ComponentList comps = Comps(dest);
          for (uint32_t index = 0u; index < comps.count; ++index) {
            const uint32_t component = comps.values[index], source = Read(operands[2], component);
            if (!ok) {
              return false;
            }
            if (pending_count >= pending.size()) {
              return false;
            }
            pending[pending_count++] = PendingWrite{dest, component, Mk(kinds[dest_index], {source})};
          }
        }
        for (std::size_t index = 0u; index < pending_count; ++index) {
          Write(pending[index].dest, pending[index].component, pending[index].value, saturate);
        }
      } else if (opcode == 38u || opcode == 81u || opcode == 78u) {
        // imul / umul / udiv: two-result integer operations.
        if (operands.size() < 4u) {
          return false;
        }
        const NodeKind kinds[2] = {opcode == 38u ? NodeKind::IMULH : (opcode == 81u ? NodeKind::UMULH : NodeKind::UDIV),
                                   opcode == 38u ? NodeKind::IMUL : (opcode == 81u ? NodeKind::IMUL : NodeKind::UMOD)};
        std::array<PendingWrite, 8> writes{};
        std::size_t write_count = 0u;
        for (uint32_t dest_index = 0u; dest_index < 2u; ++dest_index) {
          const Operand& dest = operands[dest_index];
          if (dest.type == 13u) {
            continue;
          }
          const ComponentList comps = Comps(dest);
          for (uint32_t index = 0u; index < comps.count; ++index) {
            const uint32_t component = comps.values[index];
            const uint32_t first = Read(operands[2], component), second = Read(operands[3], component);
            if (!ok) {
              return false;
            }
            uint32_t value = 0u;
            if (kinds[dest_index] == NodeKind::IMUL) {
              value = Imul(first, second);
            } else if (opcode == 78u) {
              value = Mk(kinds[dest_index], {first, second});
            } else {
              value = Mk(kinds[dest_index], {std::min(first, second), std::max(first, second)});
            }
            if (write_count >= writes.size()) {
              return false;
            }
            writes[write_count++] = PendingWrite{dest, component, value};
          }
        }
        for (std::size_t index = 0u; index < write_count; ++index) {
          Write(writes[index].dest, writes[index].component, writes[index].value);
        }
      } else if (opcode == 31u) {  // if
        if (operands.empty()) {
          return false;
        }
        const uint32_t condition = Cond(operands[0], nonzero);
        if (!ok) {
          return false;
        }
        stack.push_back(StackEntry{condition, reg, std::nullopt});
      } else if (opcode == 18u) {  // else
        if (stack.empty()) {
          return false;
        }
        StackEntry entry = std::move(stack.back());
        stack.pop_back();
        RegMap after_then = std::move(reg), restored = entry.before;
        stack.push_back(StackEntry{entry.condition, std::move(entry.before), std::move(after_then)});
        reg = std::move(restored);
      } else if (opcode == 21u) {  // endif
        if (stack.empty()) {
          return false;
        }
        StackEntry entry = std::move(stack.back());
        stack.pop_back();
        const uint32_t condition = entry.condition;
        RegMap then_state, else_state;
        if (entry.after_then.has_value()) {
          then_state = std::move(*entry.after_then);
          else_state = std::move(reg);
        } else {
          then_state = std::move(reg);
          else_state = std::move(entry.before);
        }
        RegMap merged;
        merged.reserve(then_state.size() + else_state.size());
        for (const auto& [key, then_node] : then_state) {
          auto it = else_state.find(key);
          if (it == else_state.end()) {
            merged.emplace(key, then_node);
          } else if (it->second == then_node) {
            merged.emplace(key, then_node);
          } else {
            merged.emplace(key, Mk(NodeKind::SEL, {condition, then_node, it->second}));
          }
        }
        for (const auto& [key, else_node] : else_state) {
          if (then_state.find(key) == then_state.end()) {
            merged.emplace(key, else_node);
          }
        }
        reg = std::move(merged);
      } else if (opcode == 13u) {  // discard
        if (operands.empty()) {
          return false;
        }
        const uint32_t condition = Cond(operands[0], nonzero);
        if (!ok) {
          return false;
        }
        AddRoot(Mk(NodeKind::DISCARD, {condition}));
      } else if (opcode == 3u || opcode == 8u || opcode == 63u) {
        // breakc / continuec / retc: conditional control-flow markers.
        if (operands.empty()) {
          return false;
        }
        const uint32_t condition = Cond(operands[0], nonzero);
        if (!ok) {
          return false;
        }
        AddRoot(Mk(NodeKind::BRK, {condition}));
      } else if (opcode == 61u || opcode == 111u || opcode == 110u || opcode == 121u) {
        // resinfo / sample_info / sample_pos: resource metadata.
        if (operands.empty()) {
          return false;
        }
        SmallArgs<16> info_args;
        info_args.push_back(opcode);
        for (std::size_t operand_index = 1u; operand_index < operands.size(); ++operand_index) {
          const Operand& operand = operands[operand_index];
          if (operand.type == 7u || operand.type == 30u) {
            if (operand.index_count < 1u) {
              return false;
            }
            info_args.push_back(operand.indices[0].value);
          }
        }
        const uint32_t result = Intern(NodeKind::INFO, 0u, 0u, info_args.data(), info_args.size());
        const ComponentList comps = Comps(operands[0]);
        for (uint32_t index = 0u; index < comps.count; ++index) {
          const uint32_t component = comps.values[index];
          Write(operands[0], component, Mk(NodeKind::GET, {component, result}));
        }
      } else if (opcode == 2u || opcode == 6u || opcode == 7u || opcode == 10u || opcode == 22u ||
                 opcode == 23u || opcode == 58u || opcode == 62u || opcode == 190u) {
        // break / case / continue / default / endloop / endswitch / nop / ret / sync: no value, ignored.
      } else if (!operands.empty() && (operands[0].type == 0u || operands[0].type == 2u || operands[0].type == 3u)) {
        // Other ALU instructions with a plain destination: keep the sources as an opcode node.
        SmallArgs<16> args;
        for (std::size_t operand_index = 1u; operand_index < operands.size(); ++operand_index) {
          const uint8_t type = operands[operand_index].type;
          if (type == 0u || type == 1u || type == 4u || type == 8u) {
            args.push_back(Read(operands[operand_index], 0u));
            if (!ok) {
              return false;
            }
          }
        }
        const ComponentList comps = Comps(operands[0]);
        const uint32_t result = MkOp(opcode, args.data(), args.size());
        for (uint32_t index = 0u; index < comps.count; ++index) {
          Write(operands[0], comps.values[index], result);
        }
      } else {
        // Unknown instruction without a destination: record it as a root.
        roots.push_back(MkOp(opcode, nullptr, 0u));
      }
      if (!ok) {
        return false;
      }
    }
    for (const auto& [key, value] : reg) {
      if (key.kind == RegKind::OUTPUT) {
        roots.push_back(Mk(NodeKind::OUTPUT_VALUE, {key.base, key.index, key.component, value}));
      }
    }
    return ok;
  }

  bool Parse(std::span<const uint8_t> code) {
    ok = true;
    ContainerInfo container;
    if (!ReadContainer(code, &container)) {
      ok = false;
      return false;
    }
    tokens.resize(container.word_count);
    for (std::size_t index = 0u; index < container.word_count; ++index) {
      tokens[index] = ReadWord(code, static_cast<std::size_t>(container.code.offset) + 4ull * index);
    }
    const auto parse_signature = [&](const ChunkRef& chunk, bool fill_names) -> bool {
      SignatureReader reader;
      if (!reader.Init(code, chunk)) {
        return false;
      }
      for (uint32_t index = 0u; index < reader.count; ++index) {
        SignatureEntry entry;
        if (!reader.Read(index, &entry)) {
          return false;
        }
        if (!fill_names) {
          continue;
        }
        std::string name(reinterpret_cast<const char*>(entry.name), entry.name_length);
        for (char& c : name) {
          if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
          }
        }
        name += std::to_string(entry.semantic_index);
        const uint32_t name_id = AddName(name);
        for (uint32_t component = 0u; component < 4u; ++component) {
          if (((entry.mask >> component) & 1u) != 0u) {
            input_names[(static_cast<uint64_t>(entry.register_index) << 2u) | component] = name_id;
          }
        }
      }
      return true;
    };
    if (!parse_signature(container.isgn, true) || !parse_signature(container.osgn, false)) {
      ok = false;
      return false;
    }
    nodes.reserve(tokens.size() / 2u + 16u);
    arg_pool.reserve(tokens.size() * 2u + 16u);
    reg.reserve(32u);
    operands.reserve(8u);
    nested_arena.reserve(4u);
    if (!Run()) {
      ok = false;
      return false;
    }
    return ok;
  }

  std::vector<uint32_t> Live() const {
    std::vector<uint8_t> seen(nodes.size(), 0u);
    std::vector<uint32_t> pending;
    pending.reserve(roots.size() + 16u);
    for (uint32_t root : roots) {
      pending.push_back(root);
    }
    while (!pending.empty()) {
      const uint32_t node_id = pending.back();
      pending.pop_back();
      if (seen[node_id]) {
        continue;
      }
      seen[node_id] = 1u;
      const Node& node = nodes[node_id];
      if (!IsLeaf(node.kind)) {
        const uint32_t start = std::min(HeadCount(node.kind), node.arg_count);
        for (uint32_t index = start; index < node.arg_count; ++index) {
          pending.push_back(Arg(node, index));
        }
      }
    }
    std::vector<uint32_t> live;
    live.reserve(nodes.size());
    for (uint32_t node_id = 0u; node_id < nodes.size(); ++node_id) {
      if (seen[node_id]) {
        live.push_back(node_id);
      }
    }
    return live;
  }

  uint64_t MixFixedArgs(const Node& node, uint32_t count) const {
    uint64_t h = MixStep(MIX_START ^ KindTag(node.kind, node.opcode), count);
    for (uint32_t index = 0u; index < count; ++index) {
      h = MixStep(h, Arg(node, index));
    }
    return MixFinal(h);
  }

  template <class ValueAt>
  uint64_t MixChildren(uint64_t head, NodeKind kind, uint32_t count, ValueAt value_at) const {
    uint64_t h = MixStep(MIX_START ^ head, count);
    if (!IsCommutative(kind)) {
      for (uint32_t index = 0u; index < count; ++index) {
        h = MixStep(h, value_at(index));
      }
      return MixFinal(h);
    }
    std::array<uint64_t, 64> inline_values{};
    std::vector<uint64_t> spill;
    uint64_t* sorted = inline_values.data();
    if (count > inline_values.size()) {
      spill.resize(count);
      sorted = spill.data();
    }
    for (uint32_t index = 0u; index < count; ++index) {
      sorted[index] = value_at(index);
    }
    std::sort(sorted, sorted + count);
    for (uint32_t index = 0u; index < count; ++index) {
      h = MixStep(h, sorted[index]);
    }
    return MixFinal(h);
  }

  uint64_t MixNodeChildren(uint64_t head, const Node& node, uint32_t start, const std::vector<uint64_t>& values) const {
    return MixChildren(head, node.kind, node.arg_count - start,
                       [&](uint32_t index) { return values[Arg(node, start + index)]; });
  }

  uint64_t LeafHash(const Node& node, bool exact, bool numbers) const {
    const uint64_t tag = KindTag(node.kind, node.opcode);
    if (node.kind == NodeKind::L) {
      return numbers ? MixValues(tag, {Arg(node, 0u)}) : MixValues(tag, {});
    }
    if (node.kind == NodeKind::CB) {
      return exact ? MixValues(tag, {Arg(node, 0u), Arg(node, 1u), Arg(node, 2u)}) : MixValues(tag, {});
    }
    if (node.kind == NodeKind::INPUT_VALUE) {
      return MixValues(tag, {HashName(names[node.name_id]), Arg(node, 0u)});
    }
    if (node.kind == NodeKind::SYS || node.kind == NodeKind::XT) {
      return MixValues(tag, {Arg(node, 0u), Arg(node, 1u)});
    }
    return MixValues(tag, {});
  }

  uint64_t FactHeadHash(const Node& node, bool exact) const {
    const uint32_t head = std::min(HeadCount(node.kind), node.arg_count);
    if (node.kind == NodeKind::GET || node.kind == NodeKind::OUTPUT_VALUE || node.kind == NodeKind::INFO) {
      return MixFixedArgs(node, head);
    }
    const bool sample_family =
        node.kind >= NodeKind::SAMPLE && node.kind <= NodeKind::GATHERC && node.kind != NodeKind::LOD;
    if (sample_family || node.kind == NodeKind::LD) {
      if (exact) {
        return MixFixedArgs(node, head);
      }
      return MixValues(KindTag(node.kind, node.opcode), {head > 0u ? Arg(node, head - 1u) : 0u});
    }
    return exact ? MixFixedArgs(node, head) : MixValues(KindTag(node.kind, node.opcode), {});
  }

  std::vector<uint64_t> Facts(int depth, bool exact, bool numbers) const {
    const std::vector<uint32_t> live = Live();
    std::vector<uint64_t> base(nodes.size(), 0u), cur(nodes.size(), 0u), next(nodes.size(), 0u);
    for (uint32_t node_id : live) {
      const Node& node = nodes[node_id];
      base[node_id] = IsLeaf(node.kind) ? LeafHash(node, exact, numbers) : FactHeadHash(node, exact);
    }
    cur = base;
    for (int step = 0; step < depth; ++step) {
      for (uint32_t node_id : live) {
        const Node& node = nodes[node_id];
        if (IsLeaf(node.kind)) {
          next[node_id] = base[node_id];
          continue;
        }
        const uint32_t start = std::min(HeadCount(node.kind), node.arg_count);
        next[node_id] = MixNodeChildren(base[node_id], node, start, cur);
      }
      cur.swap(next);
    }
    return cur;
  }

  std::vector<uint64_t> UniqueFacts(int depth, bool exact, bool numbers) const {
    const std::vector<uint32_t> live = Live();
    const std::vector<uint64_t> values = Facts(depth, exact, numbers);
    std::vector<uint64_t> out;
    out.reserve(live.size());
    for (uint32_t node_id : live) {
      out.push_back(values[node_id]);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
  }

  using RoleMap = std::unordered_map<references::RoleKey, std::vector<references::PlaceKey>, RoleKeyHasher>;

  uint64_t RolesGo(uint32_t node_id, uint32_t depth, uint32_t cb_node, uint64_t* memo, uint32_t* stamps,
                   uint32_t stamp) const {
    if (node_id == cb_node) {
      return 1u;
    }
    const Node& node = nodes[node_id];
    if (node.kind == NodeKind::L) {
      return 2u;
    }
    if (IsLeaf(node.kind)) {
      return LeafHash(node, true, true);
    }
    const uint32_t start = std::min(HeadCount(node.kind), node.arg_count);
    const uint64_t head = MixFixedArgs(node, start);
    if (depth == 0u) {
      return head;
    }
    const uint64_t key = static_cast<uint64_t>(node_id) * 16ull + depth;
    if (stamps[key] == stamp) {
      return memo[key];
    }
    const uint64_t value = MixChildren(head, node.kind, node.arg_count - start, [&](uint32_t index) {
      return RolesGo(Arg(node, start + index), depth - 1u, cb_node, memo, stamps, stamp);
    });
    stamps[key] = stamp;
    memo[key] = value;
    return value;
  }

  RoleMap Roles() const {
    const std::vector<uint32_t> live = Live();
    RoleMap roles;
    if (live.empty()) {
      return roles;
    }
    std::vector<uint32_t> child_counts(nodes.size(), 0u);
    for (uint32_t node_id : live) {
      const Node& node = nodes[node_id];
      if (IsLeaf(node.kind)) {
        continue;
      }
      const uint32_t start = std::min(HeadCount(node.kind), node.arg_count);
      for (uint32_t index = start; index < node.arg_count; ++index) {
        ++child_counts[Arg(node, index)];
      }
    }
    std::vector<uint32_t> offsets(nodes.size() + 1u, 0u);
    for (uint32_t index = 0u; index < nodes.size(); ++index) {
      offsets[index + 1u] = offsets[index] + child_counts[index];
    }
    std::vector<uint32_t> parents(offsets.back(), 0u), cursor = offsets;
    for (uint32_t node_id : live) {
      const Node& node = nodes[node_id];
      if (IsLeaf(node.kind)) {
        continue;
      }
      const uint32_t start = std::min(HeadCount(node.kind), node.arg_count);
      for (uint32_t index = start; index < node.arg_count; ++index) {
        const uint32_t child = Arg(node, index);
        parents[cursor[child]++] = node_id;
      }
    }
    std::vector<uint64_t> memo(nodes.size() * 16u, 0u);
    std::vector<uint32_t> stamps(nodes.size() * 16u, 0u), seen_mark(nodes.size(), 0u);
    uint32_t stamp = 0u;
    std::vector<uint32_t> ring, next_ring, seen;
    static constexpr uint32_t DEPTHS[] = {8u, 7u, 6u, 5u, 4u, 3u};
    for (uint32_t node_id : live) {
      const Node& node = nodes[node_id];
      if (node.kind != NodeKind::CB) {
        continue;
      }
      const references::PlaceKey place{0u, Arg(node, 0u), Arg(node, 1u), Arg(node, 2u)};
      if (++stamp == 0u) {
        std::fill(stamps.begin(), stamps.end(), 0u);
        std::fill(seen_mark.begin(), seen_mark.end(), 0u);
        stamp = 1u;
      }
      seen.clear();
      ring.clear();
      seen_mark[node_id] = stamp;
      ring.push_back(node_id);
      for (int step = 0; step < 2 && !ring.empty(); ++step) {
        next_ring.clear();
        for (uint32_t child : ring) {
          for (uint32_t index = offsets[child]; index < offsets[child + 1u]; ++index) {
            const uint32_t parent = parents[index];
            if (seen_mark[parent] == stamp) {
              continue;
            }
            seen_mark[parent] = stamp;
            next_ring.push_back(parent);
          }
        }
        for (uint32_t parent : next_ring) {
          seen.push_back(parent);
        }
        ring.swap(next_ring);
      }
      for (uint32_t consumer : seen) {
        for (uint32_t depth : DEPTHS) {
          const uint64_t role_hash = RolesGo(consumer, depth, node_id, memo.data(), stamps.data(), stamp);
          roles[references::RoleKey{depth, role_hash}].push_back(place);
        }
      }
    }
    for (auto& [role, places] : roles) {
      std::sort(places.begin(), places.end(), PlaceKeyLess);
      places.erase(std::unique(places.begin(), places.end()), places.end());
    }
    return roles;
  }

  std::vector<uint64_t> Whole() const {
    std::vector<uint64_t> hashes(nodes.size(), 0u);
    std::vector<uint8_t> computed(nodes.size(), 0u);
    std::vector<uint32_t> work;
    const auto go = [&](uint32_t root) -> uint64_t {
      work.clear();
      work.push_back(root);
      while (!work.empty()) {
        const uint32_t node_id = work.back();
        if (computed[node_id]) {
          work.pop_back();
          continue;
        }
        const Node& node = nodes[node_id];
        const uint32_t start = IsLeaf(node.kind) ? node.arg_count : std::min(HeadCount(node.kind), node.arg_count);
        uint32_t missing = 0u;
        for (uint32_t index = start; index < node.arg_count; ++index) {
          missing += !computed[Arg(node, index)];
        }
        if (missing != 0u) {
          for (uint32_t index = start; index < node.arg_count; ++index) {
            const uint32_t child = Arg(node, index);
            if (!computed[child]) {
              work.push_back(child);
            }
          }
          continue;
        }
        const uint64_t base = IsLeaf(node.kind) ? LeafHash(node, true, true) : MixFixedArgs(node, start);
        hashes[node_id] = MixNodeChildren(base, node, start, hashes);
        computed[node_id] = 1u;
        work.pop_back();
      }
      return hashes[root];
    };
    std::vector<uint64_t> out;
    for (uint32_t root : roots) {
      const Node& node = nodes[root];
      if (node.kind == NodeKind::OUTPUT_VALUE && node.arg_count > 0u &&
          nodes[Arg(node, node.arg_count - 1u)].kind == NodeKind::UNDEF) {
        continue;
      }
      out.push_back(go(root));
    }
    std::sort(out.begin(), out.end());
    return out;
  }
};

inline std::size_t IntersectionCount(const std::vector<uint64_t>& values, const uint64_t* other,
                                     std::size_t other_count) {
  std::size_t left = 0u, right = 0u, common = 0u;
  while (left < values.size() && right < other_count) {
    if (values[left] < other[right]) {
      ++left;
    } else if (values[left] > other[right]) {
      ++right;
    } else {
      ++common;
      ++left;
      ++right;
    }
  }
  return common;
}

inline double Similarity(const std::vector<uint64_t>& values, const uint64_t* other, std::size_t other_count,
                         bool* defined) {
  const std::size_t common = IntersectionCount(values, other, other_count);
  const std::size_t total = values.size() + other_count - common;
  *defined = total != 0u;
  return total == 0u ? 0.0 : static_cast<double>(common) / static_cast<double>(total);
}

}  // namespace internal

inline std::optional<Rule> FindCandidate(std::span<const uint8_t> code) {
  internal::InterfaceHashes hashes;
  if (!internal::ComputeInterfaceHashes(code, &hashes)) {
    return std::nullopt;
  }
  for (std::size_t index = 0u; index < references::REFERENCE_COUNT; ++index) {
    const auto& ref = references::REFERENCES[index];
    const bool replace = !internal::GetRuleSpec(static_cast<Rule>(ref.rule)).is_hook;
    if ((replace ? hashes.with_registers : hashes.no_registers) == ref.interface_hash) {
      return static_cast<Rule>(ref.rule);
    }
  }
  return std::nullopt;
}

inline CheckResult Check(Rule rule, std::span<const uint8_t> code) {
  const std::size_t rule_index = static_cast<std::size_t>(rule);
  if (rule_index >= RULE_COUNT) {
    return CheckResult::DIFFERENT;
  }
  const internal::RuleSpec& spec = internal::GetRuleSpec(rule);
  const bool replace = !spec.is_hook;
  internal::InterfaceHashes hashes;
  if (!internal::ComputeInterfaceHashes(code, &hashes)) {
    return CheckResult::DIFFERENT;
  }
  const uint64_t interface_hash = replace ? hashes.with_registers : hashes.no_registers;
  if (rule == Rule::RADIAL_FADE) {
    if (interface_hash != 0x52cc50bacd5e546bULL) {
      return CheckResult::DIFFERENT;
    }
    internal::ContainerInfo info;
    if (!internal::ReadContainer(code, &info) || info.stage != 0u || !info.code.present || info.word_count < 2u) {
      return CheckResult::DIFFERENT;
    }
    const auto tok = [&](std::size_t index) {
      return internal::ReadWord(code, static_cast<std::size_t>(info.code.offset) + 4ull * index);
    };
    static constexpr std::array<float, 11> RADIAL_OFFSETS = {
        -0.08f, -0.05f, -0.03f, -0.02f, -0.01f, 0.0f, 0.01f, 0.02f, 0.03f, 0.05f, 0.08f,
    };
    bool has_icb = false;
    bool has_loop = false;
    bool has_inv11 = false;
    std::array<uint32_t, 3> cb_sizes{};
    std::size_t cursor = 2u;
    while (cursor < info.word_count) {
      const uint32_t token = tok(cursor);
      const uint32_t opcode = token & 0x7FFu;
      if (opcode == 53u) {
        if (cursor + 1u >= info.word_count) {
          return CheckResult::DIFFERENT;
        }
        const uint32_t length = tok(cursor + 1u);
        if (length == 0u || cursor + length > info.word_count) {
          return CheckResult::DIFFERENT;
        }
        if (length == 2u + 44u) {
          bool icb_match = true;
          for (std::size_t i = 0u; i < RADIAL_OFFSETS.size(); ++i) {
            if (tok(cursor + 2u + i * 4u) != std::bit_cast<uint32_t>(RADIAL_OFFSETS[i])) {
              icb_match = false;
              break;
            }
          }
          if (icb_match) {
            has_icb = true;
          }
        }
        cursor += length;
        continue;
      }
      const uint32_t length = (token >> 24u) & 127u;
      if (length == 0u || cursor + length > info.word_count) {
        return CheckResult::DIFFERENT;
      }
      if (opcode == 89u && length >= 4u) {
        const uint32_t slot = tok(cursor + 2u);
        const uint32_t size = tok(cursor + 3u);
        if (slot < cb_sizes.size()) {
          cb_sizes[slot] = size;
        }
      } else if (opcode == 48u) {
        has_loop = true;
      }
      for (uint32_t i = 0u; i < length; ++i) {
        if (tok(cursor + i) == 0x3dba2e8cu) {
          has_inv11 = true;
        }
      }
      cursor += length;
    }
    return (has_icb && has_loop && has_inv11 && cb_sizes[0] == 46u && cb_sizes[1] == 1u && cb_sizes[2] == 6u)
               ? CheckResult::MATCH
               : CheckResult::DIFFERENT;
  }
  enum class Failure {
    NONE,
    COMPUTE,
    DATA_MOVED,
    CALC_CHANGED,
  };
  Failure best = Failure::NONE;
  double best_j = 0.0;
  internal::Shader shader;
  bool parsed = false;
  std::optional<std::vector<uint64_t>> facts2, exact_facts;
  std::optional<internal::Shader::RoleMap> roles;
  for (std::size_t index = 0u; index < references::REFERENCE_COUNT; ++index) {
    const auto& ref = references::REFERENCES[index];
    if (ref.rule != rule_index || ref.interface_hash != interface_hash) {
      continue;
    }
    if (!parsed) {
      if (!shader.Parse(code)) {
        return CheckResult::DIFFERENT;
      }
      parsed = true;
    }
    if (!facts2.has_value()) {
      facts2 = shader.UniqueFacts(2, false, replace);
    }
    bool defined = false;
    const double j = internal::Similarity(*facts2, ref.ident, ref.ident_count, &defined);
    if (!defined || j < spec.min_id) {
      if (defined && (best == Failure::NONE || j >= best_j)) {
        best = Failure::COMPUTE;
        best_j = j;
      }
      continue;
    }
    if (replace) {
      const std::vector<uint64_t> whole = shader.Whole();
      bool equal = whole.size() == ref.whole_count;
      for (std::size_t i = 0u; equal && i < whole.size(); ++i) {
        equal = whole[i] == ref.whole[i];
      }
      if (equal) return CheckResult::MATCH;
      best = Failure::CALC_CHANGED;
      best_j = j;
      continue;
    }
    if (!exact_facts.has_value()) {
      exact_facts = shader.UniqueFacts(3, true, false);
    }
    const std::vector<uint64_t>& ex = *exact_facts;
    bool bad = false;
    for (uint32_t place_index = 0u; place_index < ref.place_count && !bad; ++place_index) {
      const auto& place = ref.places[place_index];
      const std::size_t inter = internal::IntersectionCount(ex, place.facts, place.fact_count);
      if (2u * inter < place.fact_count) bad = true;
    }
    if (!bad && ref.role_count > 0u) {
      if (!roles.has_value()) {
        roles = shader.Roles();
      }
      const auto& current_roles = *roles;
      for (uint32_t place_index = 0u; place_index < ref.role_count && !bad; ++place_index) {
        const auto& role_place = ref.roles[place_index];
        bool any_seen = false, all_contain = true;
        for (uint32_t role_index = 0u; role_index < role_place.role_count; ++role_index) {
          auto it = current_roles.find(role_place.roles[role_index]);
          if (it == current_roles.end()) {
            continue;
          }
          any_seen = true;
          bool contains = false;
          for (const auto& place : it->second) {
            if (place == role_place.place) {
              contains = true;
              break;
            }
          }
          if (!contains) {
            all_contain = false;
            break;
          }
        }
        if (!any_seen || !all_contain) {
          bad = true;
        }
      }
    }
    if (!bad) {
      return CheckResult::MATCH;
    }
    best = Failure::DATA_MOVED;
    best_j = j;
  }
  if (best == Failure::CALC_CHANGED) {
    return CheckResult::CALCULATION_CHANGED;
  }
  if (best == Failure::DATA_MOVED) {
    return CheckResult::DATA_MOVED;
  }
  return CheckResult::DIFFERENT;
}

}  // namespace fate_extra::shader_rules
