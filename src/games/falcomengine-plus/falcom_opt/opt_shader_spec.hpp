#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/hash.hpp"
#include "../../../utils/pipeline.hpp"
#include "../world/contract/dxbc_patch.hpp"
#include "./opt_d3d11_vtable_filter.hpp"
#include "./opt_report.hpp"

namespace falcom_opt::shader_spec {

inline constexpr uint32_t MAX_WATCHED_KEYS = 16u;
inline constexpr uint32_t MAX_VARIANTS_PER_SHADER = 8u;
inline constexpr uint32_t STABILITY_FRAMES = 8u;
inline constexpr uint32_t MIN_BRANCH_SPAN = 8u;
inline constexpr uint32_t MIN_PRUNED_INSTS = 8u;
inline constexpr uint32_t MAX_WATCHED_CB_SLOTS = 14u;

// Direct3D 10/11 SM5 opcode numbers (d3d11TokenizedProgramFormat.hpp).
inline constexpr uint32_t OPCODE_AND = 0x01u;
inline constexpr uint32_t OPCODE_BREAK = 0x02u;
inline constexpr uint32_t OPCODE_BREAKC = 0x03u;
inline constexpr uint32_t OPCODE_CALL = 0x04u;
inline constexpr uint32_t OPCODE_CALLC = 0x05u;
inline constexpr uint32_t OPCODE_CASE = 0x06u;
inline constexpr uint32_t OPCODE_CONTINUE = 0x07u;
inline constexpr uint32_t OPCODE_CONTINUEC = 0x08u;
inline constexpr uint32_t OPCODE_DEFAULT = 0x0Au;
inline constexpr uint32_t OPCODE_ELSE = 0x12u;
inline constexpr uint32_t OPCODE_ENDIF = 0x15u;
inline constexpr uint32_t OPCODE_ENDLOOP = 0x16u;
inline constexpr uint32_t OPCODE_ENDSWITCH = 0x17u;
inline constexpr uint32_t OPCODE_EQ = 0x18u;
inline constexpr uint32_t OPCODE_GE = 0x1Du;
inline constexpr uint32_t OPCODE_IF = 0x1Fu;
inline constexpr uint32_t OPCODE_IEQ = 0x20u;
inline constexpr uint32_t OPCODE_IGE = 0x21u;
inline constexpr uint32_t OPCODE_ILT = 0x22u;
inline constexpr uint32_t OPCODE_INE = 0x27u;
inline constexpr uint32_t OPCODE_LABEL = 0x2Cu;
inline constexpr uint32_t OPCODE_LOOP = 0x30u;
inline constexpr uint32_t OPCODE_LT = 0x31u;
inline constexpr uint32_t OPCODE_MOV = 0x36u;
inline constexpr uint32_t OPCODE_NE = 0x39u;
inline constexpr uint32_t OPCODE_RET = 0x3Eu;
inline constexpr uint32_t OPCODE_RETC = 0x3Fu;
inline constexpr uint32_t OPCODE_SINCOS = 0x4Du;
inline constexpr uint32_t OPCODE_SWITCH = 0x4Cu;
inline constexpr uint32_t OPCODE_ULT = 0x4Fu;
inline constexpr uint32_t OPCODE_UGE = 0x50u;
inline constexpr uint32_t OPCODE_UADDC = 0x7Fu;
inline constexpr uint32_t OPCODE_USUBB = 0x80u;
inline constexpr uint32_t OPCODE_SWAPC = 0x89u;
inline constexpr uint32_t OPERAND_TYPE_CONSTANT_BUFFER = 8u;

inline float g_enabled_setting = 1.f;
inline std::atomic<bool> g_enabled{true};
inline std::atomic<bool> g_restore_requested{false};
inline std::atomic<uint64_t> g_frame_index{0u};
inline std::atomic<uint64_t> g_frame_hits{0u};
inline std::atomic<uint64_t> g_frame_misses{0u};
inline std::atomic<uint64_t> g_frame_miss_no_cb{0u};
inline std::atomic<uint64_t> g_frame_miss_uncached{0u};
inline std::atomic<uint64_t> g_frame_miss_unstable{0u};
inline std::atomic<uint64_t> g_total_hits{0u};
inline std::atomic<bool> g_has_templates{false};
inline std::atomic<uint64_t> g_device_generation{0u};

inline void SyncEnabled() {
  const bool enabled = g_enabled_setting >= 0.5f;
  const bool previous = g_enabled.exchange(enabled, std::memory_order_acq_rel);
  if (previous && !enabled) {
    g_restore_requested.store(true, std::memory_order_release);
  }
}

struct CbKey {
  uint32_t cb_slot = 0u;
  uint32_t vec4_idx = 0u;
  uint32_t comp = 0u;

  [[nodiscard]] bool operator==(const CbKey& other) const {
    return cb_slot == other.cb_slot && vec4_idx == other.vec4_idx && comp == other.comp;
  }
};

enum class CondOp : uint8_t {
  NONE = 0u,
  MOV = 1u,
  EQ = 2u,
  NE = 3u,
  LT = 4u,
  GE = 5u,
  IEQ = 6u,
  INE = 7u,
  ILT = 8u,
  IGE = 9u,
  ULT = 10u,
  UGE = 11u,
  AND = 12u,
};

struct IfCondition {
  bool valid = false;
  bool test_nz = false;
  CondOp op = CondOp::NONE;
  CbKey key{};
  uint32_t immediate = 0u;
  bool cb_left = true;
};

struct CbSignature {
  uint64_t hash = 0u;
  uint32_t known_mask = 0u;
  std::array<uint32_t, MAX_WATCHED_KEYS> words{};

  [[nodiscard]] bool operator==(const CbSignature& other) const {
    return hash == other.hash && known_mask == other.known_mask && words == other.words;
  }
};

struct CbSignatureHash {
  [[nodiscard]] size_t operator()(const CbSignature& signature) const {
    return static_cast<size_t>(signature.hash);
  }
};

enum class VariantState : uint8_t {
  NONE = 0u,
  COMPILING = 1u,
  READY = 2u,
  FAILED = 3u,
  SKIPPED = 4u,
};

struct VariantSlot {
  VariantState state = VariantState::NONE;
  IUnknown* shader = nullptr;
  uint32_t temps_saved = 0u;
  uint32_t insts_pruned = 0u;
  std::string error;
};

struct ShaderTemplate {
  bool is_compute = false;
  uint32_t crc32 = 0u;
  uint32_t orig_dcl_temps = 0u;
  uint32_t orig_inst_count = 0u;
  uint32_t watched_count = 0u;
  std::array<CbKey, MAX_WATCHED_KEYS> watched_keys{};
  std::array<uint32_t, MAX_WATCHED_KEYS> unique_cb_slots{};
  uint32_t unique_cb_slot_count = 0u;
  std::vector<uint8_t> orig_bytes;
  IUnknown* orig_shader = nullptr;
  std::unordered_map<CbSignature, VariantSlot, CbSignatureHash> variants;
  CbSignature last_signature{};
  bool has_last_signature = false;
  uint32_t stable_frames = 0u;
  uint64_t last_stable_frame = 0u;
};

struct TemplateState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, ShaderTemplate> templates;
};

inline TemplateState g_templates;

struct ActiveShaders {
  uint64_t ps_pipeline = 0u;
  uint64_t cs_pipeline = 0u;
  bool ps_swapped = false;
  bool cs_swapped = false;
};

struct ActiveState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, ActiveShaders> by_cmd_list;
};

inline ActiveState g_active;

struct SpecializeJob {
  uint64_t pipeline_handle = 0u;
  uint32_t crc32 = 0u;
  bool is_compute = false;
  uint64_t device_generation = 0u;
  ID3D11Device* device = nullptr;
  std::array<CbKey, MAX_WATCHED_KEYS> watched_keys{};
  uint32_t watched_count = 0u;
  std::array<uint32_t, MAX_WATCHED_KEYS> values{};
  uint32_t known_mask = 0u;
  uint64_t signature_hash = 0u;
  std::vector<uint8_t> orig_bytes;
};

struct WorkerState {
  std::mutex mutex;
  std::condition_variable signal;
  std::deque<SpecializeJob> queue;
  std::thread worker;
  bool stop = false;
};

inline WorkerState g_worker;
inline thread_local bool g_worker_creating_shader = false;

inline bool ParseTempIndex(const falcom_world::dxbc::Operand& operand, uint32_t* out_index) {
  if (out_index == nullptr || operand.Type() != falcom_world::dxbc::OPERAND_TYPE_TEMP) return false;
  if (((operand.token >> 20u) & 3u) != 1u) return false;
  if (operand.Representation(0) != falcom_world::dxbc::INDEX_IMMEDIATE32) return false;
  if (operand.immediates.empty()) return false;
  *out_index = operand.immediates[0];
  return true;
}

inline IfCondition ParseIfCondition(const falcom_world::dxbc::Program& program, size_t if_index) {
  namespace dxbc = falcom_world::dxbc;
  IfCondition result;
  if (if_index >= program.instructions.size()) return result;
  const dxbc::Instruction& if_instruction = program.instructions[if_index];
  if (if_instruction.declaration || if_instruction.Opcode() != OPCODE_IF) return result;
  if (!if_instruction.extended_opcode_tokens.empty() || if_instruction.operands.size() != 1u) return result;
  result.test_nz = ((if_instruction.opcode_token >> 18u) & 1u) != 0u;
  const dxbc::Operand& condition_operand = if_instruction.operands[0];
  if (!condition_operand.extended_tokens.empty() || !condition_operand.relative.empty()) return result;

  const auto source_component = [](const dxbc::Operand& operand, uint32_t dest_comp, uint32_t* out_comp) {
    const uint32_t mode = (operand.token >> 2u) & 3u;
    if (mode == 2u) {
      *out_comp = (operand.token >> 4u) & 3u;
      return true;
    }
    if (mode == 1u) {
      *out_comp = (operand.token >> (4u + 2u * dest_comp)) & 3u;
      return true;
    }
    return false;
  };
  const auto parse_cb = [&source_component](const dxbc::Operand& operand, uint32_t dest_comp, CbKey* out_key) {
    if (operand.Type() != OPERAND_TYPE_CONSTANT_BUFFER) return false;
    if (!operand.extended_tokens.empty() || !operand.relative.empty()) return false;
    if (((operand.token >> 20u) & 3u) != 2u) return false;
    if (operand.Representation(0) != dxbc::INDEX_IMMEDIATE32
        || operand.Representation(1) != dxbc::INDEX_IMMEDIATE32) {
      return false;
    }
    if (operand.immediates.size() < 2u) return false;
    const uint32_t cb_slot = operand.immediates[0];
    if (cb_slot >= MAX_WATCHED_CB_SLOTS) return false;
    uint32_t comp = 0u;
    if (!source_component(operand, dest_comp, &comp)) return false;
    out_key->cb_slot = cb_slot;
    out_key->vec4_idx = operand.immediates[1];
    out_key->comp = comp;
    return true;
  };
  const auto parse_immediate = [](const dxbc::Operand& operand, uint32_t dest_comp, uint32_t* out_value) {
    if (operand.Type() != dxbc::OPERAND_TYPE_IMMEDIATE32) return false;
    if (!operand.extended_tokens.empty() || !operand.relative.empty()) return false;
    if (operand.immediates.size() == 1u) {
      *out_value = operand.immediates[0];
      return true;
    }
    if (operand.immediates.size() == 4u) {
      *out_value = operand.immediates[dest_comp];
      return true;
    }
    return false;
  };

  CbKey direct_key{};
  if (parse_cb(condition_operand, 0u, &direct_key)) {
    result.valid = true;
    result.op = CondOp::MOV;
    result.key = direct_key;
    return result;
  }

  uint32_t temp_index = 0u;
  uint32_t temp_comp = 0u;
  if (!ParseTempIndex(condition_operand, &temp_index)) return result;
  if (!source_component(condition_operand, 0u, &temp_comp)) return result;

  const auto is_control_flow = [](uint32_t opcode) {
    switch (opcode) {
      case OPCODE_BREAK:
      case OPCODE_BREAKC:
      case OPCODE_CALL:
      case OPCODE_CALLC:
      case OPCODE_CASE:
      case OPCODE_CONTINUE:
      case OPCODE_CONTINUEC:
      case OPCODE_DEFAULT:
      case OPCODE_ELSE:
      case OPCODE_ENDIF:
      case OPCODE_ENDLOOP:
      case OPCODE_ENDSWITCH:
      case OPCODE_IF:
      case OPCODE_LABEL:
      case OPCODE_LOOP:
      case OPCODE_RET:
      case OPCODE_RETC:
      case OPCODE_SWITCH:
        return true;
      default:
        return false;
    }
  };
  const auto destination_writes_component = [](const dxbc::Instruction& instruction, uint32_t index,
                                               uint32_t component, uint32_t operand_position) {
    if (instruction.operands.size() <= operand_position) return false;
    const dxbc::Operand& dest = instruction.operands[operand_position];
    uint32_t dest_index = 0u;
    if (!ParseTempIndex(dest, &dest_index) || dest_index != index) return false;
    const uint32_t mode = (dest.token >> 2u) & 3u;
    if (mode == 0u) return (((dest.token >> 4u) & 0xFu) & (1u << component)) != 0u;
    if (mode == 2u) return ((dest.token >> 4u) & 3u) == component;
    return true;
  };

  size_t def_index = SIZE_MAX;
  for (size_t step = 1u; step <= 6u && if_index >= step; ++step) {
    const size_t candidate_index = if_index - step;
    const dxbc::Instruction& candidate = program.instructions[candidate_index];
    if (candidate.declaration) break;
    const uint32_t opcode = candidate.Opcode();
    if (is_control_flow(opcode)) return result;
    bool writes = destination_writes_component(candidate, temp_index, temp_comp, 0u);
    if (!writes && (opcode == OPCODE_SINCOS || opcode == OPCODE_UADDC || opcode == OPCODE_USUBB
                    || opcode == OPCODE_SWAPC)) {
      writes = destination_writes_component(candidate, temp_index, temp_comp, 1u);
    }
    if (writes) {
      def_index = candidate_index;
      break;
    }
  }
  if (def_index == SIZE_MAX) return result;

  const dxbc::Instruction& definition = program.instructions[def_index];
  if (!definition.extended_opcode_tokens.empty() || definition.operands.size() < 2u) return result;
  const dxbc::Operand& destination = definition.operands[0];
  if (!destination.extended_tokens.empty() || !destination.relative.empty()) return result;
  if (((destination.token >> 2u) & 3u) != 0u) return result;
  uint32_t destination_index = 0u;
  if (!ParseTempIndex(destination, &destination_index) || destination_index != temp_index) return result;
  if ((((destination.token >> 4u) & 0xFu) & (1u << temp_comp)) == 0u) return result;

  CondOp op = CondOp::NONE;
  switch (definition.Opcode()) {
    case OPCODE_MOV:
      op = CondOp::MOV;
      break;
    case OPCODE_EQ:
      op = CondOp::EQ;
      break;
    case OPCODE_NE:
      op = CondOp::NE;
      break;
    case OPCODE_LT:
      op = CondOp::LT;
      break;
    case OPCODE_GE:
      op = CondOp::GE;
      break;
    case OPCODE_IEQ:
      op = CondOp::IEQ;
      break;
    case OPCODE_INE:
      op = CondOp::INE;
      break;
    case OPCODE_ILT:
      op = CondOp::ILT;
      break;
    case OPCODE_IGE:
      op = CondOp::IGE;
      break;
    case OPCODE_ULT:
      op = CondOp::ULT;
      break;
    case OPCODE_UGE:
      op = CondOp::UGE;
      break;
    case OPCODE_AND:
      op = CondOp::AND;
      break;
    default:
      return result;
  }

  if (op == CondOp::MOV) {
    if (definition.operands.size() != 2u) return result;
    const dxbc::Operand& source = definition.operands[1];
    if (!source.extended_tokens.empty() || !source.relative.empty()) return result;
    CbKey source_key{};
    if (!parse_cb(source, temp_comp, &source_key)) return result;
    result.valid = true;
    result.op = op;
    result.key = source_key;
    return result;
  }

  if (definition.operands.size() != 3u) return result;
  const dxbc::Operand& source_a = definition.operands[1];
  const dxbc::Operand& source_b = definition.operands[2];
  if (!source_a.extended_tokens.empty() || !source_a.relative.empty() || !source_b.extended_tokens.empty()
      || !source_b.relative.empty()) {
    return result;
  }
  CbKey key{};
  uint32_t immediate = 0u;
  bool cb_left = true;
  if (parse_cb(source_a, temp_comp, &key)) {
    if (!parse_immediate(source_b, temp_comp, &immediate)) return result;
    cb_left = true;
  } else if (parse_cb(source_b, temp_comp, &key)) {
    if (!parse_immediate(source_a, temp_comp, &immediate)) return result;
    cb_left = false;
  } else {
    return result;
  }
  result.valid = true;
  result.op = op;
  result.key = key;
  result.immediate = immediate;
  result.cb_left = cb_left;
  return result;
}

inline bool BuildIfMatches(const falcom_world::dxbc::Program& program, std::vector<size_t>* else_of,
                           std::vector<size_t>* endif_of) {
  if (else_of == nullptr || endif_of == nullptr) return false;
  const size_t count = program.instructions.size();
  else_of->assign(count, SIZE_MAX);
  endif_of->assign(count, SIZE_MAX);
  std::vector<size_t> stack;
  for (size_t index = 0u; index < count; ++index) {
    const falcom_world::dxbc::Instruction& instruction = program.instructions[index];
    if (instruction.declaration) continue;
    const uint32_t opcode = instruction.Opcode();
    if (opcode == OPCODE_IF) {
      stack.push_back(index);
    } else if (opcode == OPCODE_ELSE) {
      if (stack.empty()) return false;
      const size_t top = stack.back();
      if ((*else_of)[top] != SIZE_MAX || (*endif_of)[top] != SIZE_MAX) return false;
      (*else_of)[top] = index;
    } else if (opcode == OPCODE_ENDIF) {
      if (stack.empty()) return false;
      const size_t top = stack.back();
      stack.pop_back();
      if ((*endif_of)[top] != SIZE_MAX) return false;
      (*endif_of)[top] = index;
    }
  }
  return stack.empty();
}

inline void WorkerMain() {
  namespace dxbc = falcom_world::dxbc;
  for (;;) {
    SpecializeJob job;
    {
      std::unique_lock lock(g_worker.mutex);
      g_worker.signal.wait(lock, []() { return !g_worker.queue.empty() || g_worker.stop; });
      if (g_worker.queue.empty()) break;
      job = std::move(g_worker.queue.front());
      g_worker.queue.pop_front();
    }

    VariantState result_state = VariantState::FAILED;
    IUnknown* result_shader = nullptr;
    uint32_t result_temps_saved = 0u;
    uint32_t result_insts_pruned = 0u;
    std::string result_error;

    bool stale = false;
    {
      const std::shared_lock lock(g_templates.mutex);
      const auto it = g_templates.templates.find(job.pipeline_handle);
      if (it == g_templates.templates.end() || it->second.crc32 != job.crc32
          || job.device_generation != g_device_generation.load(std::memory_order_acquire)) {
        stale = true;
      }
    }

    if (!stale && job.device != nullptr) {
      dxbc::internal::Span original_span;
      if (!dxbc::internal::ProgramChunk(job.orig_bytes.data(), job.orig_bytes.size(), &original_span)) {
        result_error = "no SHEX/SHDR chunk";
      } else {
        dxbc::Program decoded = dxbc::Decode(original_span);
        if (!decoded.valid) {
          result_error = "decode: " + decoded.error;
        } else {
          std::vector<size_t> else_of;
          std::vector<size_t> endif_of;
          if (!BuildIfMatches(decoded, &else_of, &endif_of)) {
            result_error = "malformed control flow";
          } else {
            const auto lookup_word = [&job](const CbKey& key, uint32_t* out_word) {
              for (uint32_t index = 0u; index < job.watched_count; ++index) {
                if ((job.known_mask & (1u << index)) != 0u && job.watched_keys[index] == key) {
                  *out_word = job.values[index];
                  return true;
                }
              }
              return false;
            };
            const auto evaluate_condition = [&lookup_word](const IfCondition& condition, bool* out_taken) {
              uint32_t word = 0u;
              if (!lookup_word(condition.key, &word)) return false;
              const uint32_t immediate = condition.immediate;
              uint32_t raw = 0u;
              switch (condition.op) {
                case CondOp::MOV:
                  raw = word;
                  break;
                case CondOp::AND:
                  raw = word & immediate;
                  break;
                case CondOp::EQ:
                case CondOp::NE: {
                  const uint32_t a_bits = (condition.cb_left ? word : immediate);
                  const uint32_t b_bits = (condition.cb_left ? immediate : word);
                  const bool nan_a = (a_bits & 0x7FFFFFFFu) > 0x7F800000u;
                  const bool nan_b = (b_bits & 0x7FFFFFFFu) > 0x7F800000u;
                  const bool equal = !nan_a && !nan_b
                                     && (a_bits == b_bits
                                         || ((a_bits & 0x7FFFFFFFu) == 0u && (b_bits & 0x7FFFFFFFu) == 0u));
                  const bool value = (condition.op == CondOp::EQ) ? equal : !equal;
                  raw = (value ? 0xFFFFFFFFu : 0u);
                  break;
                }
                case CondOp::LT:
                case CondOp::GE: {
                  const uint32_t a_bits = (condition.cb_left ? word : immediate);
                  const uint32_t b_bits = (condition.cb_left ? immediate : word);
                  const bool nan_a = (a_bits & 0x7FFFFFFFu) > 0x7F800000u;
                  const bool nan_b = (b_bits & 0x7FFFFFFFu) > 0x7F800000u;
                  bool less = false;
                  bool greater_equal = false;
                  if (!nan_a && !nan_b) {
                    const bool sign_a = (a_bits >> 31u) != 0u;
                    const bool sign_b = (b_bits >> 31u) != 0u;
                    const uint32_t mag_a = a_bits & 0x7FFFFFFFu;
                    const uint32_t mag_b = b_bits & 0x7FFFFFFFu;
                    if (mag_a == 0u && mag_b == 0u) {
                      less = false;
                      greater_equal = true;
                    } else if (sign_a != sign_b) {
                      less = sign_a;
                      greater_equal = !sign_a;
                    } else if (!sign_a) {
                      less = mag_a < mag_b;
                      greater_equal = mag_a >= mag_b;
                    } else {
                      less = mag_a > mag_b;
                      greater_equal = mag_a <= mag_b;
                    }
                  }
                  const bool value = (condition.op == CondOp::LT) ? less : greater_equal;
                  raw = (value ? 0xFFFFFFFFu : 0u);
                  break;
                }
                case CondOp::IEQ:
                case CondOp::INE:
                case CondOp::ILT:
                case CondOp::IGE: {
                  const int32_t a = std::bit_cast<int32_t>((condition.cb_left ? word : immediate));
                  const int32_t b = std::bit_cast<int32_t>((condition.cb_left ? immediate : word));
                  bool value = false;
                  switch (condition.op) {
                    case CondOp::IEQ:
                      value = a == b;
                      break;
                    case CondOp::INE:
                      value = a != b;
                      break;
                    case CondOp::ILT:
                      value = a < b;
                      break;
                    default:
                      value = a >= b;
                      break;
                  }
                  raw = (value ? 0xFFFFFFFFu : 0u);
                  break;
                }
                case CondOp::ULT:
                case CondOp::UGE: {
                  const uint32_t a = (condition.cb_left ? word : immediate);
                  const uint32_t b = (condition.cb_left ? immediate : word);
                  const bool value = ((condition.op == CondOp::ULT) ? (a < b) : (a >= b));
                  raw = (value ? 0xFFFFFFFFu : 0u);
                  break;
                }
                default:
                  return false;
              }
              *out_taken = (condition.test_nz ? (raw != 0u) : (raw == 0u));
              return true;
            };

            std::vector<uint8_t> resolution(decoded.instructions.size(), 0u);
            for (size_t index = 0u; index < decoded.instructions.size(); ++index) {
              const dxbc::Instruction& instruction = decoded.instructions[index];
              if (instruction.declaration || instruction.Opcode() != OPCODE_IF) continue;
              const IfCondition condition = ParseIfCondition(decoded, index);
              if (!condition.valid) continue;
              bool taken = false;
              if (!evaluate_condition(condition, &taken)) continue;
              resolution[index] = (taken ? 1u : 2u);
            }

            const size_t original_count = decoded.instructions.size();
            std::vector<dxbc::Instruction> kept;
            kept.reserve(original_count);
            const auto emit = [&](auto&& self, size_t begin, size_t end) -> void {
              for (size_t index = begin; index < end; ++index) {
                const dxbc::Instruction& instruction = decoded.instructions[index];
                if (instruction.declaration || instruction.Opcode() != OPCODE_IF) {
                  kept.push_back(instruction);
                  continue;
                }
                const size_t else_index = else_of[index];
                const size_t endif_index = endif_of[index];
                if (endif_index == SIZE_MAX) continue;
                const uint8_t resolved = resolution[index];
                if (resolved == 1u) {
                  self(self, index + 1u, (else_index != SIZE_MAX ? else_index : endif_index));
                  index = endif_index;
                } else if (resolved == 2u) {
                  if (else_index != SIZE_MAX) {
                    self(self, else_index + 1u, endif_index);
                  }
                  index = endif_index;
                } else {
                  kept.push_back(instruction);
                  self(self, index + 1u, (else_index != SIZE_MAX ? else_index : endif_index));
                  if (else_index != SIZE_MAX) {
                    kept.push_back(decoded.instructions[else_index]);
                    self(self, else_index + 1u, endif_index);
                  }
                  kept.push_back(decoded.instructions[endif_index]);
                  index = endif_index;
                }
              }
            };
            emit(emit, 0u, original_count);

            const size_t branch_pruned = original_count - kept.size();
            if (branch_pruned < MIN_PRUNED_INSTS) {
              result_state = VariantState::SKIPPED;
              result_error = "pruned below threshold";
            } else {
              std::vector<dxbc::Instruction> branch_pruned_instructions = std::move(kept);
              size_t temps_decl_index = SIZE_MAX;
              uint32_t orig_dcl_temps = 0u;
              bool temps_decl_valid = true;
              for (size_t index = 0u; index < branch_pruned_instructions.size(); ++index) {
                const dxbc::Instruction& instruction = branch_pruned_instructions[index];
                if (!instruction.declaration || instruction.Opcode() != dxbc::OPCODE_DCL_TEMPS) continue;
                if (instruction.declaration_tokens.size() != 1u) {
                  temps_decl_valid = false;
                  break;
                }
                temps_decl_index = index;
                orig_dcl_temps = instruction.declaration_tokens[0];
                break;
              }
              bool compaction_ok = temps_decl_valid && temps_decl_index != SIZE_MAX
                                   && orig_dcl_temps <= dxbc::MAX_TEMPS;
              std::vector<uint32_t> referenced_temps;
              if (compaction_ok) {
                bool scan_ok = true;
                const auto scan_operand = [&scan_ok, &referenced_temps](auto&& self, const dxbc::Operand& operand) {
                  if (!scan_ok) return;
                  if (operand.Type() == dxbc::OPERAND_TYPE_TEMP) {
                    uint32_t index = 0u;
                    if (!ParseTempIndex(operand, &index)) {
                      scan_ok = false;
                      return;
                    }
                    referenced_temps.push_back(index);
                  }
                  for (const dxbc::Operand& relative : operand.relative) {
                    self(self, relative);
                  }
                };
                for (const dxbc::Instruction& instruction : branch_pruned_instructions) {
                  if (instruction.declaration) continue;
                  for (const dxbc::Operand& operand : instruction.operands) {
                    scan_operand(scan_operand, operand);
                  }
                  if (!scan_ok) break;
                }
                if (!scan_ok) {
                  compaction_ok = false;
                }
              }
              if (compaction_ok) {
                std::sort(referenced_temps.begin(), referenced_temps.end());
                referenced_temps.erase(std::unique(referenced_temps.begin(), referenced_temps.end()),
                                       referenced_temps.end());
                for (const uint32_t index : referenced_temps) {
                  if (index >= orig_dcl_temps) {
                    compaction_ok = false;
                    break;
                  }
                }
              }
              if (compaction_ok && referenced_temps.size() < orig_dcl_temps) {
                const uint32_t live_temps = static_cast<uint32_t>(referenced_temps.size());
                std::vector<uint32_t> remap(orig_dcl_temps, 0u);
                for (uint32_t new_index = 0u; new_index < live_temps; ++new_index) {
                  remap[referenced_temps[new_index]] = new_index;
                }
                std::vector<dxbc::Instruction> compacted = branch_pruned_instructions;
                bool rewrite_ok = true;
                const auto rewrite_operand = [&remap, &rewrite_ok](auto&& self, dxbc::Operand& operand) {
                  if (!rewrite_ok) return;
                  if (operand.Type() == dxbc::OPERAND_TYPE_TEMP) {
                    uint32_t index = 0u;
                    if (!ParseTempIndex(operand, &index) || index >= remap.size()) {
                      rewrite_ok = false;
                      return;
                    }
                    operand.immediates[0] = remap[index];
                  }
                  for (dxbc::Operand& relative : operand.relative) {
                    self(self, relative);
                    if (!rewrite_ok) return;
                  }
                };
                for (dxbc::Instruction& instruction : compacted) {
                  if (instruction.declaration) continue;
                  for (dxbc::Operand& operand : instruction.operands) {
                    rewrite_operand(rewrite_operand, operand);
                  }
                  if (!rewrite_ok) break;
                }
                if (rewrite_ok) {
                  if (live_temps == 0u) {
                    compacted.erase(compacted.begin() + static_cast<ptrdiff_t>(temps_decl_index));
                  } else {
                    compacted[temps_decl_index].declaration_tokens[0] = live_temps;
                  }
                  branch_pruned_instructions = std::move(compacted);
                  result_temps_saved = orig_dcl_temps - live_temps;
                }
              }

              decoded.instructions = std::move(branch_pruned_instructions);
              result_insts_pruned = static_cast<uint32_t>(original_count - decoded.instructions.size());

              const std::vector<uint32_t> tokens = dxbc::Encode(decoded);
              const size_t program_offset = static_cast<size_t>(original_span.data() - job.orig_bytes.data());
              const size_t program_size = tokens.size() * 4u;
              const auto* token_bytes = reinterpret_cast<const uint8_t*>(tokens.data());
              std::vector<uint8_t> code;
              code.reserve(job.orig_bytes.size() - original_span.size() + program_size);
              code.insert(code.end(), job.orig_bytes.begin(),
                          job.orig_bytes.begin() + static_cast<ptrdiff_t>(program_offset));
              code.insert(code.end(), token_bytes, token_bytes + program_size);
              code.insert(code.end(),
                          job.orig_bytes.begin() + static_cast<ptrdiff_t>(program_offset + original_span.size()),
                          job.orig_bytes.end());
              const auto write32 = [&code](size_t offset, uint32_t value) {
                std::memcpy(code.data() + offset, &value, 4u);
              };
              const dxbc::internal::Span container(job.orig_bytes.data(), job.orig_bytes.size());
              uint32_t chunk_count = 0u;
              bool rebuild_ok = container.Read32(28u, &chunk_count) && chunk_count <= 64u;
              for (uint32_t chunk = 0u; rebuild_ok && chunk < chunk_count; ++chunk) {
                uint32_t chunk_offset = 0u;
                if (!container.Read32(32u + 4u * chunk, &chunk_offset)) {
                  rebuild_ok = false;
                  break;
                }
                if (chunk_offset > program_offset) {
                  write32(32u + 4u * chunk,
                          chunk_offset + static_cast<uint32_t>(program_size - original_span.size()));
                }
              }
              if (rebuild_ok) {
                write32(program_offset - 4u, static_cast<uint32_t>(program_size));
                write32(24u, static_cast<uint32_t>(code.size()));
                std::array<uint8_t, dxbc::CHECKSUM_SIZE> checksum = {};
                if (dxbc::ComputeHash(code.data(), code.size(), &checksum)) {
                  std::memcpy(code.data() + dxbc::CHECKSUM_OFFSET, checksum.data(), dxbc::CHECKSUM_SIZE);
                } else {
                  rebuild_ok = false;
                  result_error = "patched container rejected by ComputeHash";
                }
              } else if (result_error.empty()) {
                result_error = "DXBC container chunk table invalid";
              }

              if (rebuild_ok) {
                g_worker_creating_shader = true;
                if (job.is_compute) {
                  ID3D11ComputeShader* created = nullptr;
                  const HRESULT hr = job.device->CreateComputeShader(code.data(), code.size(), nullptr, &created);
                  if (SUCCEEDED(hr) && created != nullptr) {
                    result_shader = static_cast<IUnknown*>(created);
                    result_state = VariantState::READY;
                  } else {
                    if (created != nullptr) {
                      created->Release();
                    }
                    result_error = std::format("CreateComputeShader failed: 0x{:08X}",
                                               static_cast<uint32_t>(hr));
                  }
                } else {
                  ID3D11PixelShader* created = nullptr;
                  const HRESULT hr = job.device->CreatePixelShader(code.data(), code.size(), nullptr, &created);
                  if (SUCCEEDED(hr) && created != nullptr) {
                    result_shader = static_cast<IUnknown*>(created);
                    result_state = VariantState::READY;
                  } else {
                    if (created != nullptr) {
                      created->Release();
                    }
                    result_error = std::format("CreatePixelShader failed: 0x{:08X}", static_cast<uint32_t>(hr));
                  }
                }
                g_worker_creating_shader = false;
              }
            }
          }
        }
      }
    }

    {
      const std::unique_lock lock(g_templates.mutex);
      const auto template_it = g_templates.templates.find(job.pipeline_handle);
      if (template_it != g_templates.templates.end() && template_it->second.crc32 == job.crc32) {
        CbSignature signature{};
        signature.hash = job.signature_hash;
        signature.known_mask = job.known_mask;
        signature.words = job.values;
        const auto variant_it = template_it->second.variants.find(signature);
        if (variant_it != template_it->second.variants.end()
            && variant_it->second.state == VariantState::COMPILING) {
          variant_it->second.state = result_state;
          variant_it->second.error = result_error;
          if (result_state == VariantState::READY && result_shader != nullptr) {
            variant_it->second.shader = result_shader;
            variant_it->second.temps_saved = result_temps_saved;
            variant_it->second.insts_pruned = result_insts_pruned;
            result_shader = nullptr;
          }
        }
      }
    }
    if (result_shader != nullptr) {
      result_shader->Release();
    }
    if (job.device != nullptr) {
      job.device->Release();
    }
  }
}

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  namespace dxbc = falcom_world::dxbc;
  if (g_worker_creating_shader) return;
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  if ((info->pipeline.handle & 1u) != 0u) return;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const reshade::api::pipeline_subobject& subobject = subobjects[index];
    if (subobject.count == 0u || subobject.data == nullptr) continue;
    const bool is_pixel = subobject.type == reshade::api::pipeline_subobject_type::pixel_shader;
    const bool is_compute = subobject.type == reshade::api::pipeline_subobject_type::compute_shader;
    if (!is_pixel && !is_compute) continue;
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) return;

    dxbc::internal::Span program_span;
    if (!dxbc::internal::ProgramChunk(static_cast<const uint8_t*>(desc->code), desc->code_size, &program_span)) {
      return;
    }
    const dxbc::Program program = dxbc::Decode(program_span);
    if (!program.valid) return;
    uint32_t dcl_temps = 0u;
    uint32_t non_decl_count = 0u;
    for (const dxbc::Instruction& instruction : program.instructions) {
      if (instruction.declaration) {
        if (instruction.Opcode() == dxbc::OPCODE_DCL_TEMPS && !instruction.declaration_tokens.empty()) {
          dcl_temps = instruction.declaration_tokens[0];
        }
      } else {
        ++non_decl_count;
      }
    }
    if (dcl_temps < 16u && non_decl_count < 100u) return;

    std::vector<size_t> else_of;
    std::vector<size_t> endif_of;
    if (!BuildIfMatches(program, &else_of, &endif_of)) return;

    ShaderTemplate tmpl{};
    tmpl.is_compute = is_compute;
    tmpl.crc32 = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(desc->code),
                                                   static_cast<size_t>(desc->code_size));
    tmpl.orig_dcl_temps = dcl_temps;
    tmpl.orig_inst_count = static_cast<uint32_t>(program.instructions.size());
    for (size_t instruction_index = 0u; instruction_index < program.instructions.size(); ++instruction_index) {
      const dxbc::Instruction& instruction = program.instructions[instruction_index];
      if (instruction.declaration || instruction.Opcode() != OPCODE_IF) continue;
      const size_t endif_index = endif_of[instruction_index];
      if (endif_index == SIZE_MAX || endif_index <= instruction_index + 1u) continue;
      if (endif_index - instruction_index - 1u < MIN_BRANCH_SPAN) continue;
      const IfCondition condition = ParseIfCondition(program, instruction_index);
      if (!condition.valid) continue;
      bool known_key = false;
      for (uint32_t key_index = 0u; key_index < tmpl.watched_count; ++key_index) {
        if (tmpl.watched_keys[key_index] == condition.key) {
          known_key = true;
          break;
        }
      }
      if (!known_key) {
        if (tmpl.watched_count >= MAX_WATCHED_KEYS) break;
        tmpl.watched_keys[tmpl.watched_count] = condition.key;
        ++tmpl.watched_count;
      }
      bool known_slot = false;
      for (uint32_t slot_index = 0u; slot_index < tmpl.unique_cb_slot_count; ++slot_index) {
        if (tmpl.unique_cb_slots[slot_index] == condition.key.cb_slot) {
          known_slot = true;
          break;
        }
      }
      if (!known_slot && tmpl.unique_cb_slot_count < MAX_WATCHED_KEYS) {
        tmpl.unique_cb_slots[tmpl.unique_cb_slot_count] = condition.key.cb_slot;
        ++tmpl.unique_cb_slot_count;
      }
    }
    if (tmpl.watched_count == 0u) return;
    tmpl.orig_bytes.assign(static_cast<const uint8_t*>(desc->code),
                           static_cast<const uint8_t*>(desc->code) + desc->code_size);
    tmpl.orig_shader = reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(info->pipeline.handle));
    {
      const std::unique_lock lock(g_templates.mutex);
      if (g_templates.templates.find(info->pipeline.handle) != g_templates.templates.end()) return;
      g_templates.templates.emplace(info->pipeline.handle, std::move(tmpl));
    }
    g_has_templates.store(true, std::memory_order_release);
    return;
  }
}

inline void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if (!g_has_templates.load(std::memory_order_acquire) || cmd_list == nullptr) return;
  const bool bind_ps = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) != 0u;
  const bool bind_cs = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::compute_shader) != 0u;
  if (!bind_ps && !bind_cs) return;
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_active.mutex);
  ActiveShaders& active = g_active.by_cmd_list[native_key];
  if (bind_ps) {
    active.ps_pipeline = pipeline.handle;
    active.ps_swapped = false;
  }
  if (bind_cs) {
    active.cs_pipeline = pipeline.handle;
    active.cs_swapped = false;
  }
}

inline bool ObserveDrawOrDispatch(reshade::api::command_list* cmd_list, bool is_compute) {
  if (!g_enabled.load(std::memory_order_relaxed)) {
    if (g_restore_requested.load(std::memory_order_acquire)
        && g_restore_requested.exchange(false, std::memory_order_acq_rel)) {
      std::vector<std::pair<uint64_t, uint64_t>> ps_restores;
      std::vector<std::pair<uint64_t, uint64_t>> cs_restores;
      {
        const std::unique_lock lock(g_active.mutex);
        for (auto& [native_context, active] : g_active.by_cmd_list) {
          if (active.ps_swapped && active.ps_pipeline != 0u) {
            ps_restores.emplace_back(native_context, active.ps_pipeline);
            active.ps_swapped = false;
          }
          if (active.cs_swapped && active.cs_pipeline != 0u) {
            cs_restores.emplace_back(native_context, active.cs_pipeline);
            active.cs_swapped = false;
          }
        }
      }
      for (const auto& [native_context, original_pipeline] : ps_restores) {
        auto* native_ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(native_context));
        native_ctx->PSSetShader(reinterpret_cast<ID3D11PixelShader*>(static_cast<uintptr_t>(original_pipeline)),
                                nullptr, 0u);
      }
      for (const auto& [native_context, original_pipeline] : cs_restores) {
        auto* native_ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(native_context));
        native_ctx->CSSetShader(reinterpret_cast<ID3D11ComputeShader*>(static_cast<uintptr_t>(original_pipeline)),
                                nullptr, 0u);
      }
    }
    return false;
  }
  if (!g_has_templates.load(std::memory_order_acquire) || cmd_list == nullptr) return false;

  const uint64_t native_key = cmd_list->get_native();
  uint64_t pipeline_handle = 0u;
  bool was_swapped = false;
  {
    const std::shared_lock lock(g_active.mutex);
    const auto it = g_active.by_cmd_list.find(native_key);
    if (it == g_active.by_cmd_list.end()) return false;
    pipeline_handle = (is_compute ? it->second.cs_pipeline : it->second.ps_pipeline);
    was_swapped = (is_compute ? it->second.cs_swapped : it->second.ps_swapped);
  }
  if (pipeline_handle == 0u) return false;

  std::array<CbKey, MAX_WATCHED_KEYS> watched_keys{};
  uint32_t watched_count = 0u;
  {
    const std::shared_lock lock(g_templates.mutex);
    const auto it = g_templates.templates.find(pipeline_handle);
    if (it == g_templates.templates.end() || it->second.is_compute != is_compute) return false;
    watched_count = it->second.watched_count;
    watched_keys = it->second.watched_keys;
  }
  auto* reshade_device = cmd_list->get_device();
  if (reshade_device == nullptr || reshade_device->get_api() != reshade::api::device_api::d3d11) return false;
  auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(reshade_device->get_native()));
  if (native_device == nullptr) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(native_key));
  if (ctx == nullptr || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;

  const auto restore_original = [&]() {
    if (!was_swapped) return;
    if (is_compute) {
      ctx->CSSetShader(reinterpret_cast<ID3D11ComputeShader*>(static_cast<uintptr_t>(pipeline_handle)), nullptr, 0u);
    } else {
      ctx->PSSetShader(reinterpret_cast<ID3D11PixelShader*>(static_cast<uintptr_t>(pipeline_handle)), nullptr, 0u);
    }
    const std::unique_lock lock(g_active.mutex);
    const auto it = g_active.by_cmd_list.find(native_key);
    if (it != g_active.by_cmd_list.end()) {
      if (is_compute) {
        it->second.cs_swapped = false;
      } else {
        it->second.ps_swapped = false;
      }
    }
  };

  if (!falcom_opt::vtable_filter::g_enabled.load(std::memory_order_acquire)) {
    restore_original();
    return false;
  }

  CbSignature signature{};
  uint64_t signature_hash = 14695981039346656037ull;
  uint32_t missing_bound = 0u;
  uint32_t missing_cached = 0u;
  for (uint32_t index = 0u; index < watched_count; ++index) {
    const CbKey& key = watched_keys[index];
    ID3D11Buffer* buffer = vtable_filter::GetBoundCb(is_compute, key.cb_slot);
    if (buffer == nullptr) {
      ++missing_bound;
      continue;
    }
    uint32_t word = 0u;
    if (!vtable_filter::TryReadCachedCbWord(buffer, key.vec4_idx * 16u + key.comp * 4u, &word)) {
      vtable_filter::WatchDynamicCb(buffer);
      ++missing_cached;
      continue;
    }
    signature.known_mask |= (1u << index);
    signature.words[index] = word;
    signature_hash ^= static_cast<uint64_t>(index);
    signature_hash *= 1099511628211ull;
    signature_hash ^= static_cast<uint64_t>(word);
    signature_hash *= 1099511628211ull;
  }
  signature_hash ^= static_cast<uint64_t>(signature.known_mask);
  signature_hash *= 1099511628211ull;
  signature.hash = signature_hash;

  if (signature.known_mask == 0u) {
    restore_original();
    if (missing_bound > 0u && missing_cached == 0u) {
      g_frame_miss_no_cb.fetch_add(1u, std::memory_order_relaxed);
    } else {
      g_frame_miss_uncached.fetch_add(1u, std::memory_order_relaxed);
    }
    g_frame_misses.fetch_add(1u, std::memory_order_relaxed);
    return false;
  }

  IUnknown* shader_to_bind = nullptr;
  bool need_stability = false;
  {
    const std::shared_lock lock(g_templates.mutex);
    const auto template_it = g_templates.templates.find(pipeline_handle);
    if (template_it == g_templates.templates.end()) return false;
    const auto variant_it = template_it->second.variants.find(signature);
    if (variant_it != template_it->second.variants.end()) {
      if (variant_it->second.state == VariantState::READY && variant_it->second.shader != nullptr) {
        shader_to_bind = variant_it->second.shader;
      }
    } else if (template_it->second.variants.size() < MAX_VARIANTS_PER_SHADER) {
      need_stability = true;
    }
  }

  bool enqueue_job = false;
  SpecializeJob job;
  if (need_stability) {
    const std::unique_lock lock(g_templates.mutex);
    const auto template_it = g_templates.templates.find(pipeline_handle);
    if (template_it != g_templates.templates.end()) {
      ShaderTemplate& tmpl = template_it->second;
      const auto variant_it = tmpl.variants.find(signature);
      if (variant_it != tmpl.variants.end()) {
        if (variant_it->second.state == VariantState::READY && variant_it->second.shader != nullptr) {
          shader_to_bind = variant_it->second.shader;
        }
      } else if (tmpl.variants.size() < MAX_VARIANTS_PER_SHADER) {
        const uint64_t frame = g_frame_index.load(std::memory_order_relaxed);
        if (!tmpl.has_last_signature || !(tmpl.last_signature == signature)) {
          tmpl.last_signature = signature;
          tmpl.has_last_signature = true;
          tmpl.stable_frames = 1u;
          tmpl.last_stable_frame = frame;
        } else if (tmpl.last_stable_frame != frame) {
          tmpl.last_stable_frame = frame;
          if (tmpl.stable_frames < STABILITY_FRAMES) {
            tmpl.stable_frames += 1u;
          }
        }
        if (tmpl.stable_frames >= STABILITY_FRAMES) {
          const auto [inserted_it, inserted] =
              tmpl.variants.emplace(signature, VariantSlot{.state = VariantState::COMPILING});
          (void)inserted_it;
          if (inserted) {
            job.pipeline_handle = pipeline_handle;
            job.crc32 = tmpl.crc32;
            job.is_compute = is_compute;
            job.device_generation = g_device_generation.load(std::memory_order_acquire);
            job.device = native_device;
            job.watched_keys = tmpl.watched_keys;
            job.watched_count = tmpl.watched_count;
            job.values = signature.words;
            job.known_mask = signature.known_mask;
            job.signature_hash = signature.hash;
            job.orig_bytes = tmpl.orig_bytes;
            enqueue_job = true;
            tmpl.has_last_signature = false;
            tmpl.stable_frames = 0u;
          }
        }
      }
    }
  }

  if (need_stability && !enqueue_job && shader_to_bind == nullptr) {
    g_frame_miss_unstable.fetch_add(1u, std::memory_order_relaxed);
  }

  if (shader_to_bind != nullptr) {
    if (is_compute) {
      ctx->CSSetShader(reinterpret_cast<ID3D11ComputeShader*>(shader_to_bind), nullptr, 0u);
    } else {
      ctx->PSSetShader(reinterpret_cast<ID3D11PixelShader*>(shader_to_bind), nullptr, 0u);
    }
    {
      const std::unique_lock lock(g_active.mutex);
      const auto it = g_active.by_cmd_list.find(native_key);
      if (it != g_active.by_cmd_list.end()) {
        if (is_compute) {
          it->second.cs_swapped = true;
        } else {
          it->second.ps_swapped = true;
        }
      }
    }
    g_frame_hits.fetch_add(1u, std::memory_order_relaxed);
    return false;
  }

  if (enqueue_job) {
    native_device->AddRef();
    {
      const std::unique_lock lock(g_worker.mutex);
      if (!g_worker.worker.joinable()) g_worker.worker = std::thread(WorkerMain);
      g_worker.queue.push_back(std::move(job));
    }
    g_worker.signal.notify_one();
  }

  restore_original();
  g_frame_misses.fetch_add(1u, std::memory_order_relaxed);
  return false;
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t /*vertex_count*/, uint32_t /*instance_count*/,
                   uint32_t /*first_vertex*/, uint32_t /*first_instance*/) {
  return ObserveDrawOrDispatch(cmd_list, false);
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t /*index_count*/,
                          uint32_t /*instance_count*/, uint32_t /*first_index*/, int32_t /*vertex_offset*/,
                          uint32_t /*first_instance*/) {
  return ObserveDrawOrDispatch(cmd_list, false);
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource /*buffer*/, uint64_t /*offset*/,
                                     uint32_t /*draw_count*/, uint32_t /*stride*/) {
  if (type == reshade::api::indirect_command::draw || type == reshade::api::indirect_command::draw_indexed) {
    return ObserveDrawOrDispatch(cmd_list, false);
  }
  if (type == reshade::api::indirect_command::dispatch) {
    return ObserveDrawOrDispatch(cmd_list, true);
  }
  return false;
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t /*group_count_x*/, uint32_t /*group_count_y*/,
                       uint32_t /*group_count_z*/) {
  return ObserveDrawOrDispatch(cmd_list, true);
}

inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0u) return;
  std::vector<IUnknown*> shaders;
  bool templates_left = false;
  {
    const std::unique_lock lock(g_templates.mutex);
    const auto it = g_templates.templates.find(pipeline.handle);
    if (it != g_templates.templates.end()) {
      for (auto& [signature, variant] : it->second.variants) {
        (void)signature;
        if (variant.shader != nullptr) {
          shaders.push_back(variant.shader);
          variant.shader = nullptr;
        }
      }
      g_templates.templates.erase(it);
    }
    templates_left = !g_templates.templates.empty();
  }
  if (!templates_left) {
    g_has_templates.store(false, std::memory_order_release);
  }
  for (IUnknown* shader : shaders) {
    shader->Release();
  }
  {
    const std::unique_lock lock(g_active.mutex);
    for (auto& [native_context, active] : g_active.by_cmd_list) {
      (void)native_context;
      if (active.ps_pipeline == pipeline.handle) {
        active.ps_pipeline = 0u;
        active.ps_swapped = false;
      }
      if (active.cs_pipeline == pipeline.handle) {
        active.cs_pipeline = 0u;
        active.cs_swapped = false;
      }
    }
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  g_device_generation.fetch_add(1u, std::memory_order_acq_rel);
  std::vector<IUnknown*> shaders;
  {
    const std::unique_lock lock(g_templates.mutex);
    for (auto& [pipeline_handle, tmpl] : g_templates.templates) {
      (void)pipeline_handle;
      for (auto& [signature, variant] : tmpl.variants) {
        (void)signature;
        if (variant.shader != nullptr) {
          shaders.push_back(variant.shader);
          variant.shader = nullptr;
        }
      }
    }
    g_templates.templates.clear();
  }
  {
    const std::unique_lock lock(g_active.mutex);
    g_active.by_cmd_list.clear();
  }
  g_has_templates.store(false, std::memory_order_release);
  g_restore_requested.store(false, std::memory_order_relaxed);
  for (IUnknown* shader : shaders) {
    shader->Release();
  }
  g_frame_hits.store(0u, std::memory_order_relaxed);
  g_frame_misses.store(0u, std::memory_order_relaxed);
  g_frame_miss_no_cb.store(0u, std::memory_order_relaxed);
  g_frame_miss_uncached.store(0u, std::memory_order_relaxed);
  g_frame_miss_unstable.store(0u, std::memory_order_relaxed);
  g_total_hits.store(0u, std::memory_order_relaxed);
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  SyncEnabled();
  g_frame_index.fetch_add(1u, std::memory_order_relaxed);
  const uint64_t last_hits = g_frame_hits.exchange(0u, std::memory_order_relaxed);
  const uint64_t last_misses = g_frame_misses.exchange(0u, std::memory_order_relaxed);
  const uint64_t miss_no_cb = g_frame_miss_no_cb.exchange(0u, std::memory_order_relaxed);
  const uint64_t miss_uncached = g_frame_miss_uncached.exchange(0u, std::memory_order_relaxed);
  const uint64_t miss_unstable = g_frame_miss_unstable.exchange(0u, std::memory_order_relaxed);
  const uint64_t total_hits = g_total_hits.fetch_add(last_hits, std::memory_order_relaxed) + last_hits;
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;

  uint32_t template_count = 0u;
  uint32_t template_ps = 0u;
  uint32_t template_cs = 0u;
  uint32_t ready = 0u;
  uint32_t compiling = 0u;
  uint32_t failed = 0u;
  uint32_t skipped = 0u;
  uint64_t temps_saved = 0u;
  uint64_t insts_pruned = 0u;
  {
    const std::shared_lock lock(g_templates.mutex);
    template_count = static_cast<uint32_t>(g_templates.templates.size());
    for (const auto& [pipeline_handle, tmpl] : g_templates.templates) {
      (void)pipeline_handle;
      if (tmpl.is_compute) {
        ++template_cs;
      } else {
        ++template_ps;
      }
      for (const auto& [signature, variant] : tmpl.variants) {
        (void)signature;
        switch (variant.state) {
          case VariantState::READY:
            ++ready;
            temps_saved += variant.temps_saved;
            insts_pruned += variant.insts_pruned;
            break;
          case VariantState::COMPILING:
            ++compiling;
            break;
          case VariantState::SKIPPED:
            ++skipped;
            break;
          case VariantState::FAILED:
          case VariantState::NONE:
            ++failed;
            break;
        }
      }
    }
  }
  const std::string section = std::format(
      "[shader_spec]\n"
      "shader_spec: {} | templates={} (ps={} cs={}) | ready={} compiling={} failed={} | skipped={} | "
      "miss(no_cb={} uncached={} unstable={}) | temps_saved={} insts_pruned={} | last_frame: hits={} misses={} | "
      "total_hits={}",
      (g_enabled.load(std::memory_order_relaxed) ? "on" : "off"), template_count, template_ps, template_cs, ready,
      compiling, failed, skipped, miss_no_cb, miss_uncached, miss_unstable, temps_saved, insts_pruned, last_hits,
      last_misses, total_hits);
  {
    const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
    falcom_opt::g_opt_snapshot.shader_spec_section = section;
  }
}

inline void OnDetach() {
  {
    const std::unique_lock lock(g_worker.mutex);
    g_worker.stop = true;
  }
  g_worker.signal.notify_one();
  // Loader lock is held during DLL_PROCESS_DETACH, so never join a thread here.
  if (g_worker.worker.joinable()) g_worker.worker.detach();
}

}  // namespace falcom_opt::shader_spec
