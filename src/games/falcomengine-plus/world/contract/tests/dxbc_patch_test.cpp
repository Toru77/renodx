// A74 offline DXBC gate, M1.2: Levels None and Rehash plus token decode/re-emit identity and the t17 site census. Fixtures are compiled from HLSL
// with D3DCompile; the real DevKit dumps in FALCOM_BYTECODE_DIR are authority.
// Every case runs in its own child process so a crash is a reported FAIL.
#include <windows.h>

#include <d3d11.h>
#include <d3dcompiler.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dxgi.lib")

#include "../shader_contract.hpp"
#include "../dxbc_patch.hpp"

namespace contract = falcom_world::contract;
namespace dxbc = falcom_world::dxbc;

namespace {

constexpr const char* kFixtureNames[] = {
    "temp LOD .xyz",
    "temp LOD .yzw",
    "temp LOD .x with .xyz",
    "immediate LOD 0",
    "SV_Depth",
    "no b5/b10 (491E80DF shape)",
};

constexpr const char* kFixtures[] = {
    R"hlsl(
struct PSInput { float4 position : SV_Position; float3 coord : TEXCOORD0; };
TextureCube texEnvMap_g : register(t17);
SamplerState SmplCube_s : register(s14);
StructuredBuffer<float4> lights_g : register(t11);
cbuffer cb_local : register(b5) { float4 localParams_g; };
cbuffer cb_tex_swizzle : register(b10) { float4 swizzleParams_g; };
float4 main(PSInput input) : SV_Target {
  float3 sampled = texEnvMap_g.SampleLevel(SmplCube_s, input.coord.xyz, localParams_g.y).xyz;
  return float4(sampled, 1.0) + lights_g[0] * swizzleParams_g;
}
)hlsl",
    R"hlsl(
struct PSInput { float4 position : SV_Position; float3 coord : TEXCOORD0; };
TextureCube texEnvMap_g : register(t17);
SamplerState SmplCube_s : register(s14);
StructuredBuffer<float4> lights_g : register(t11);
cbuffer cb_local : register(b5) { float4 localParams_g; };
cbuffer cb_tex_swizzle : register(b10) { float4 swizzleParams_g; };
float4 main(PSInput input) : SV_Target {
  float4 result = float4(input.coord, 1.0);
  result.yzw = texEnvMap_g.SampleLevel(SmplCube_s, result.yzw, localParams_g.z).xyz;
  return result + lights_g[0] * swizzleParams_g;
}
)hlsl",
    R"hlsl(
struct PSInput { float4 position : SV_Position; float3 coord : TEXCOORD0; };
TextureCube texEnvMap_g : register(t17);
SamplerState SmplCube_s : register(s14);
StructuredBuffer<float4> lights_g : register(t11);
cbuffer cb_local : register(b5) { float4 localParams_g; };
cbuffer cb_tex_swizzle : register(b10) { float4 swizzleParams_g; };
float4 main(PSInput input) : SV_Target {
  float4 lodSource = localParams_g + lights_g[0];
  float3 sampled = texEnvMap_g.SampleLevel(SmplCube_s, input.coord.xyz, lodSource.x).xyz;
  return float4(sampled, 1.0) * swizzleParams_g;
}
)hlsl",
    R"hlsl(
struct PSInput { float4 position : SV_Position; float3 coord : TEXCOORD0; };
TextureCube texEnvMap_g : register(t17);
SamplerState SmplCube_s : register(s14);
StructuredBuffer<float4> lights_g : register(t11);
cbuffer cb_local : register(b5) { float4 localParams_g; };
cbuffer cb_tex_swizzle : register(b10) { float4 swizzleParams_g; };
float4 main(PSInput input) : SV_Target {
  float3 sampled = texEnvMap_g.SampleLevel(SmplCube_s, input.coord.xyz, 0).xyz;
  return float4(sampled, 1.0) + lights_g[0] * (localParams_g + swizzleParams_g);
}
)hlsl",
    R"hlsl(
struct PSInput { float4 position : SV_Position; float3 coord : TEXCOORD0; };
struct PSOutput { float4 color : SV_Target; float depth : SV_Depth; };
TextureCube texEnvMap_g : register(t17);
SamplerState SmplCube_s : register(s14);
StructuredBuffer<float4> lights_g : register(t11);
cbuffer cb_local : register(b5) { float4 localParams_g; };
cbuffer cb_tex_swizzle : register(b10) { float4 swizzleParams_g; };
PSOutput main(PSInput input) {
  PSOutput output;
  float3 sampled = texEnvMap_g.SampleLevel(SmplCube_s, input.coord.xyz, localParams_g.y).xyz;
  output.color = float4(sampled, 1.0) + lights_g[0] * swizzleParams_g;
  output.depth = sampled.x;
  return output;
}
)hlsl",
    R"hlsl(
struct PSInput { float4 position : SV_Position; float3 coord : TEXCOORD0; };
TextureCube texEnvMap_g : register(t17);
SamplerState SmplCube_s : register(s14);
StructuredBuffer<float4> lights_g : register(t11);
cbuffer cb_scene : register(b0) { float4 sceneParams_g; };
cbuffer cb_material : register(b2) { float4 materialParams_g; };
float4 main(PSInput input) : SV_Target {
  float3 sampled = texEnvMap_g.SampleLevel(SmplCube_s, input.coord.xyz, sceneParams_g.y).xyz;
  return float4(sampled, 1.0) + lights_g[0] * materialParams_g;
}
)hlsl",
};

static_assert(std::size(kFixtureNames) == std::size(kFixtures));
constexpr size_t kFixtureCount = std::size(kFixtures);

struct DumpCase {
  const char* file;
  uint32_t hash;
  contract::ForwardEnvVerdict expected;
  bool eligible;
  size_t other_env_references;
};

// Deferred: 0x491E80DF (census verdict forward_env, cbv [0,2,4,6,7], no b5/b10)
// was not tracked on device #0 in the M1.0 session, so there is no dump. Its
// negative eligibility path is covered by fixture 5. Add
// {"0x491E80DF.ps.cso", 0x491E80DFu, ForwardEnv, false} once a session tracks it.
constexpr DumpCase kDumps[] = {
    {"0x0FD9719F.ps.cso", 0x0FD9719Fu, contract::ForwardEnvVerdict::ForwardEnv, true, 1u},
    {"0xECBAA364.ps.cso", 0xECBAA364u, contract::ForwardEnvVerdict::ForwardEnv, true, 1u},
    {"0x9B6612FF.ps.cso", 0x9B6612FFu, contract::ForwardEnvVerdict::ForwardEnv, true, 1u},
    {"0xC2468BF2.ps.cso", 0xC2468BF2u, contract::ForwardEnvVerdict::ForwardEnv, true, 1u},
    {"0x2162672F.ps.cso", 0x2162672Fu, contract::ForwardEnvVerdict::ForwardEnv, true, 0u},
    {"0xCA3D8596.ps.cso", 0xCA3D8596u, contract::ForwardEnvVerdict::ForwardEnv, false, 2u},
};

struct SiteExpectation {
  uint32_t hash;
  size_t instruction_index;
  size_t token_offset;
  uint32_t dst_register;
  uint32_t dst_mask;
  uint32_t coord_register;
  uint32_t lod_type;
  uint32_t lod_register;
  uint32_t lod_component;
};

constexpr SiteExpectation kSiteExpectations[] = {
    {0x0FD9719Fu, 308u, 2101u, 4u, 0xEu, 4u, dxbc::OPERAND_TYPE_TEMP, 3u, 2u},
    {0xECBAA364u, 449u, 3138u, 4u, 0x7u, 4u, dxbc::OPERAND_TYPE_TEMP, 3u, 1u},
    {0x9B6612FFu, 447u, 3124u, 4u, 0x7u, 4u, dxbc::OPERAND_TYPE_TEMP, 3u, 1u},
    {0xC2468BF2u, 424u, 2969u, 3u, 0x7u, 3u, dxbc::OPERAND_TYPE_TEMP, 4u, 0u},
    {0x2162672Fu, 396u, 2784u, 6u, 0x7u, 6u, dxbc::OPERAND_TYPE_IMMEDIATE32, 0u, 0u},
    {0xCA3D8596u, 447u, 3432u, 21u, 0x7u, 22u, dxbc::OPERAND_TYPE_TEMP, 8u, 2u},
    {0xCA3D8596u, 500u, 3828u, 21u, 0x7u, 21u, dxbc::OPERAND_TYPE_TEMP, 2u, 0u},
    {0xCA3D8596u, 508u, 3890u, 19u, 0x7u, 19u, dxbc::OPERAND_TYPE_TEMP, 2u, 0u},
};

struct SiteCensus {
  std::vector<const dxbc::Instruction*> sites;
  size_t other_env_references = 0u;
};

constexpr size_t kDumpCount = std::size(kDumps);
constexpr size_t kSweepCase = kFixtureCount + kDumpCount;
constexpr size_t kCaseCount = kFixtureCount + kDumpCount + 1u;
constexpr size_t kTailDumpCase = kFixtureCount + 4u;
static_assert(kDumps[kTailDumpCase - kFixtureCount].hash == 0x2162672Fu);

}  // namespace

int main(int argc, char** argv) {
  size_t failures = 0u;
#define CHECK(condition, ...)                                                       \
  do {                                                                              \
    if (!(condition)) {                                                             \
      ++failures;                                                                   \
      std::printf("FAIL %s:%d %s | ", __FILE__, __LINE__, #condition);              \
      std::printf(__VA_ARGS__);                                                     \
      std::printf("\n");                                                            \
    }                                                                               \
  } while (0)

  const auto hex = [](const uint8_t* bytes) {
    char text[dxbc::CHECKSUM_SIZE * 2u + 1u] = {};
    for (size_t i = 0u; i < dxbc::CHECKSUM_SIZE; ++i) {
      std::snprintf(text + i * 2u, 3u, "%02x", bytes[i]);
    }
    return std::string(text);
  };

  const auto census = [](const dxbc::Program& program) -> SiteCensus {
    SiteCensus result;
    for (const dxbc::Instruction& instruction : program.instructions) {
      bool t17_resource = false;
      for (const dxbc::Operand& operand : instruction.operands) {
        if (operand.Type() == dxbc::OPERAND_TYPE_RESOURCE
            && operand.Representation(0) == dxbc::INDEX_IMMEDIATE32
            && !operand.immediates.empty()
            && operand.immediates[0] == contract::kForwardEnvTextureSlot) {
          t17_resource = true;
        }
      }
      if (!t17_resource) {
        continue;
      }
      if (instruction.Opcode() == dxbc::OPCODE_SAMPLE_L && instruction.operands.size() == 5u) {
        const dxbc::Operand& resource = instruction.operands[2];
        if (resource.Type() == dxbc::OPERAND_TYPE_RESOURCE
            && resource.Representation(0) == dxbc::INDEX_IMMEDIATE32
            && resource.immediates[0] == contract::kForwardEnvTextureSlot) {
          result.sites.push_back(&instruction);
          continue;
        }
      }
      ++result.other_env_references;
    }
    return result;
  };

  if (argc == 3 && std::strcmp(argv[1], "--case") == 0) {
    const size_t index = static_cast<size_t>(std::strtoul(argv[2], nullptr, 10));
    if (index >= kCaseCount) {
      return 1;
    }

    char name[96] = {};
    std::vector<uint8_t> code;
    contract::ForwardEnvVerdict expected = contract::ForwardEnvVerdict::ForwardEnv;
    bool expected_eligible = true;
    if (index == kSweepCase) {
      size_t files = 0u;
      size_t long_tail_files = 0u;
      size_t decoded_files = 0u;
      size_t identical_files = 0u;
      size_t instructions = 0u;
      size_t immediates = 0u;
      size_t relative = 0u;
      size_t ext_operand = 0u;
      size_t ext_opcode = 0u;
      size_t customdata = 0u;
      size_t site_files = 0u;
      size_t sites = 0u;
      std::error_code error;
      for (const auto& entry : std::filesystem::directory_iterator(FALCOM_BYTECODE_DIR, error)) {
        if (entry.path().extension() != ".cso") {
          continue;
        }
        std::ifstream file(entry.path(), std::ios::binary);
        std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        ++files;
        const std::string file_name = entry.path().filename().string();
        std::array<uint8_t, dxbc::CHECKSUM_SIZE> checksum = {};
        const bool hashed = dxbc::ComputeHash(bytes.data(), bytes.size(), &checksum);
        CHECK(hashed, "%s: sweep ComputeHash rejected", file_name.c_str());
        CHECK(hashed && std::memcmp(checksum.data(), bytes.data() + dxbc::CHECKSUM_OFFSET, dxbc::CHECKSUM_SIZE) == 0,
              "%s: sweep checksum mismatch, computed=%s", file_name.c_str(), hex(checksum.data()).c_str());
        if (hashed && (bytes.size() - 20u) % 64u >= 56u) {
          ++long_tail_files;
        }
        std::vector<uint8_t> zeroed = bytes;
        std::memset(zeroed.data() + dxbc::CHECKSUM_OFFSET, 0u, dxbc::CHECKSUM_SIZE);
        const auto patched = dxbc::Patch(zeroed.data(), zeroed.size(), dxbc::PatchLevel::REHASH);
        CHECK(patched.valid, "%s: sweep REHASH rejected: %s", file_name.c_str(), patched.error.c_str());
        CHECK(patched.valid && patched.code == bytes, "%s: sweep REHASH not byte-identical", file_name.c_str());

        dxbc::internal::Span program;
        const bool chunk_found = dxbc::internal::ProgramChunk(bytes.data(), bytes.size(), &program);
        CHECK(chunk_found, "%s: sweep no SHEX/SHDR chunk", file_name.c_str());
        if (chunk_found) {
          const dxbc::Program decoded = dxbc::Decode(program);
          CHECK(decoded.valid, "%s: sweep Decode: %s", file_name.c_str(), decoded.error.c_str());
          if (decoded.valid) {
            ++decoded_files;
            const size_t mismatch = dxbc::FirstTokenMismatch(program, dxbc::Encode(decoded));
            CHECK(mismatch == dxbc::TOKENS_IDENTICAL, "%s: sweep re-encode differs at token %zu",
                  file_name.c_str(), mismatch);
            if (mismatch == dxbc::TOKENS_IDENTICAL) {
              ++identical_files;
            }
            instructions += decoded.instructions.size();
            for (const dxbc::Instruction& instruction : decoded.instructions) {
              ext_opcode += instruction.extended_opcode_tokens.size();
              if (instruction.Opcode() == dxbc::kOpcodeCustomData) {
                ++customdata;
              }
              for (const dxbc::Operand& operand : instruction.operands) {
                if (operand.Type() == dxbc::OPERAND_TYPE_IMMEDIATE32) {
                  ++immediates;
                }
                relative += operand.relative.size();
                ext_operand += operand.extended_tokens.size();
              }
            }
            const SiteCensus env = census(decoded);
            if (!env.sites.empty()) {
              ++site_files;
              sites += env.sites.size();
              bool name_matched = false;
              for (size_t i = 0u; i < kDumpCount; ++i) {
                if (file_name == kDumps[i].file) {
                  name_matched = true;
                  size_t expected = 0u;
                  for (const SiteExpectation& expectation : kSiteExpectations) {
                    if (expectation.hash == kDumps[i].hash) {
                      ++expected;
                    }
                  }
                  CHECK(env.sites.size() == expected, "%s: sweep sites=%zu expected=%zu", file_name.c_str(),
                        env.sites.size(), expected);
                  break;
                }
              }
              CHECK(name_matched, "%s: sweep site file not in kDumps", file_name.c_str());
            }
          }
        }
      }
      CHECK(!error, "sweep directory_iterator: %s", error.message().c_str());
      CHECK(files >= kDumpCount, "sweep files=%zu expected >= %zu", files, kDumpCount);
      CHECK(long_tail_files >= 1u, "sweep long_tail=%zu", long_tail_files);
      CHECK(decoded_files == files, "sweep decoded=%zu files=%zu", decoded_files, files);
      CHECK(identical_files == files, "sweep identical=%zu files=%zu", identical_files, files);
      CHECK(site_files == kDumpCount, "sweep site_files=%zu expected=%zu", site_files, kDumpCount);
      CHECK(sites == std::size(kSiteExpectations), "sweep sites=%zu expected=%zu", sites,
            std::size(kSiteExpectations));
      CHECK(immediates > 0u, "sweep immediates=%zu", immediates);
      CHECK(relative > 0u, "sweep relative=%zu", relative);
      CHECK(ext_operand > 0u, "sweep ext_operand=%zu", ext_operand);
      CHECK(ext_opcode > 0u, "sweep ext_opcode=%zu", ext_opcode);
      CHECK(customdata > 0u, "sweep customdata=%zu", customdata);
      std::printf("dump folder sweep: files=%zu long_tail=%zu decoded=%zu identical=%zu instructions=%zu immediates=%zu relative=%zu ext_operand=%zu ext_opcode=%zu customdata=%zu site_files=%zu sites=%zu\n",
                  files, long_tail_files, decoded_files, identical_files, instructions, immediates, relative,
                  ext_operand, ext_opcode, customdata, site_files, sites);
      std::fflush(stdout);
      return failures == 0u ? 0 : 1;
    }
    if (index < kFixtureCount) {
      std::snprintf(name, sizeof(name), "fixture %zu %s", index, kFixtureNames[index]);
      ID3DBlob* shader_code = nullptr;
      ID3DBlob* errors = nullptr;
      const HRESULT compile_hr =
          D3DCompile(kFixtures[index], std::strlen(kFixtures[index]), name, nullptr, nullptr, "main",
                     "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &shader_code, &errors);
      if (errors != nullptr) {
        std::printf("%s: D3DCompile: %.*s\n", name, static_cast<int>(errors->GetBufferSize()),
                    static_cast<const char*>(errors->GetBufferPointer()));
        errors->Release();
      }
      if (FAILED(compile_hr)) {
        if (shader_code != nullptr) {
          shader_code->Release();
        }
      } else {
        const auto* begin = static_cast<const uint8_t*>(shader_code->GetBufferPointer());
        code.assign(begin, begin + shader_code->GetBufferSize());
        shader_code->Release();
      }
      if (index == 5u) {
        expected_eligible = false;
      }
    } else {
      const DumpCase& dump = kDumps[index - kFixtureCount];
      std::snprintf(name, sizeof(name), "dump %08X", dump.hash);
      expected = dump.expected;
      expected_eligible = dump.eligible;
      std::ifstream file(std::string(FALCOM_BYTECODE_DIR) + dump.file, std::ios::binary);
      code.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }

    CHECK(!code.empty(), "%s: empty bytecode", name);
    if (code.empty()) {
      return 1;
    }

    ID3DBlob* disassembly = nullptr;
    const HRESULT disasm_hr = D3DDisassemble(code.data(), code.size(), 0u, nullptr, &disassembly);
    CHECK(SUCCEEDED(disasm_hr), "%s: D3DDisassemble hr=0x%08X", name, disasm_hr);
    if (disassembly != nullptr) {
      disassembly->Release();
    }

    const dxbc::Reflection reflection = dxbc::Parse(code.data(), code.size());
    CHECK(reflection.valid, "%s: dxbc::Parse: %s", name, reflection.error.c_str());

    const auto classification = contract::ClassifyForwardEnv(reflection);
    CHECK(classification.verdict == expected, "%s: verdict %s, expected %s", name,
          contract::ForwardEnvVerdictName(classification.verdict),
          contract::ForwardEnvVerdictName(expected));

    const bool eligible =
        classification.verdict == contract::ForwardEnvVerdict::ForwardEnv &&
        reflection.FindResource(D3D_SIT_CBUFFER, contract::kForwardEnvMaterialSlot) != nullptr &&
        reflection.FindResource(D3D_SIT_CBUFFER, contract::kAlphaSwizzleSlot) != nullptr;
    CHECK(eligible == expected_eligible, "%s: eligible %d, expected %d", name, eligible,
          expected_eligible);

    bool created = false;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    const HRESULT device_hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u, &level, 1u,
                                                D3D11_SDK_VERSION, &device, nullptr, &context);
    if (FAILED(device_hr)) {
      std::printf("WARP D3D11CreateDevice failed: hr=0x%08X\n", device_hr);
    } else {
      ID3D11PixelShader* shader = nullptr;
      const HRESULT shader_hr = device->CreatePixelShader(code.data(), code.size(), nullptr, &shader);
      if (shader != nullptr) {
        shader->Release();
      }
      if (FAILED(shader_hr)) {
        std::printf("WARP CreatePixelShader failed: hr=0x%08X\n", shader_hr);
      }
      created = SUCCEEDED(shader_hr);
    }
    CHECK(created, "%s: CreatePixelShader", name);

    std::printf("%s: bytes=%zu disasm=%s parse=%s verdict=%s warp=%s eligible=%d\n", name,
                code.size(), SUCCEEDED(disasm_hr) ? "ok" : "failed",
                reflection.valid ? "ok" : "failed",
                contract::ForwardEnvVerdictName(classification.verdict), created ? "ok" : "failed",
                eligible);
    std::fflush(stdout);

    std::array<uint8_t, dxbc::CHECKSUM_SIZE> checksum = {};
    const bool computed = dxbc::ComputeHash(code.data(), code.size(), &checksum);
    CHECK(computed, "%s: ComputeHash rejected", name);
    const bool match =
        computed && std::memcmp(checksum.data(), code.data() + dxbc::CHECKSUM_OFFSET, dxbc::CHECKSUM_SIZE) == 0;
    CHECK(match, "%s: stored checksum mismatch computed=%s", name, hex(checksum.data()).c_str());

    const auto none = dxbc::Patch(code.data(), code.size(), dxbc::PatchLevel::NONE);
    CHECK(none.valid, "%s: NONE rejected: %s", name, none.error.c_str());
    const bool none_identical = none.valid && none.code == code;
    CHECK(none_identical, "%s: NONE not byte-identical", name);

    std::vector<uint8_t> zeroed = code;
    std::memset(zeroed.data() + dxbc::CHECKSUM_OFFSET, 0u, dxbc::CHECKSUM_SIZE);
    const auto rehashed = dxbc::Patch(zeroed.data(), zeroed.size(), dxbc::PatchLevel::REHASH);
    CHECK(rehashed.valid, "%s: REHASH rejected: %s", name, rehashed.error.c_str());
    const bool rehash_identical = rehashed.valid && rehashed.code == code;
    CHECK(rehash_identical, "%s: REHASH not byte-identical", name);

    HRESULT zeroed_hr = S_OK;
    if (device != nullptr) {
      ID3D11PixelShader* zeroed_shader = nullptr;
      zeroed_hr = device->CreatePixelShader(zeroed.data(), zeroed.size(), nullptr, &zeroed_shader);
      if (zeroed_shader != nullptr) {
        zeroed_shader->Release();
      }
    }
    CHECK(FAILED(zeroed_hr), "%s: WARP accepted zeroed checksum hr=0x%08X", name, zeroed_hr);
    if (index == kTailDumpCase) {
      const size_t tail = (code.size() - 20u) % 64u;
      CHECK(tail >= 4u && tail < 56u, "%s: tail %zu not a short tail >= 4", name, tail);
      std::vector<uint8_t> mutated = code;
      for (size_t i = 0u; i < 4u; ++i) {
        mutated[mutated.size() - 1u - i] ^= 0xFFu;
      }
      const auto retagged = dxbc::Patch(mutated.data(), mutated.size(), dxbc::PatchLevel::REHASH);
      CHECK(retagged.valid, "%s: tail REHASH rejected: %s", name, retagged.error.c_str());
      CHECK(retagged.valid && std::memcmp(retagged.code.data() + dxbc::CHECKSUM_OFFSET,
                                          code.data() + dxbc::CHECKSUM_OFFSET, dxbc::CHECKSUM_SIZE) != 0,
            "%s: tail bytes did not change checksum", name);
      HRESULT stale_hr = S_OK;
      HRESULT tail_hr = E_FAIL;
      if (device != nullptr) {
        ID3D11PixelShader* stale_shader = nullptr;
        stale_hr = device->CreatePixelShader(mutated.data(), mutated.size(), nullptr, &stale_shader);
        if (stale_shader != nullptr) {
          stale_shader->Release();
        }
        if (retagged.valid) {
          ID3D11PixelShader* tail_shader = nullptr;
          tail_hr = device->CreatePixelShader(retagged.code.data(), retagged.code.size(), nullptr, &tail_shader);
          if (tail_shader != nullptr) {
            tail_shader->Release();
          }
        }
      }
      CHECK(FAILED(stale_hr), "%s: WARP accepted tail-mutated blob with stale checksum hr=0x%08X", name,
            stale_hr);
      CHECK(SUCCEEDED(tail_hr), "%s: WARP rejected rehashed tail-mutated blob hr=0x%08X", name, tail_hr);
      std::printf("%s: tail_regression tail=%zu rehashed=%s stale_warp=0x%08X tail_warp=0x%08X\n", name, tail,
                  retagged.valid ? hex(retagged.code.data() + dxbc::CHECKSUM_OFFSET).c_str() : "invalid",
                  stale_hr, tail_hr);
      std::fflush(stdout);
    }
    if (context != nullptr) {
      context->Release();
    }
    if (device != nullptr) {
      device->Release();
    }
    std::printf("%s: rehash computed=%s match=%d none_identical=%d rehash_identical=%d zeroed_warp=0x%08X\n", name,
                hex(checksum.data()).c_str(), match ? 1 : 0, none_identical ? 1 : 0, rehash_identical ? 1 : 0,
                zeroed_hr);
    std::fflush(stdout);

    dxbc::internal::Span program;
    const bool chunk_found = dxbc::internal::ProgramChunk(code.data(), code.size(), &program);
    CHECK(chunk_found, "%s: no SHEX/SHDR chunk", name);
    if (chunk_found) {
      const dxbc::Program decoded = dxbc::Decode(program);
      CHECK(decoded.valid, "%s: Decode: %s", name, decoded.error.c_str());
      if (decoded.valid) {
        const size_t mismatch = dxbc::FirstTokenMismatch(program, dxbc::Encode(decoded));
        CHECK(mismatch == dxbc::TOKENS_IDENTICAL, "%s: re-encode differs at token %zu", name, mismatch);

        const SiteCensus env = census(decoded);
        if (index < kFixtureCount) {
          CHECK(env.sites.size() == 1u, "%s: fixture sites=%zu expected 1", name, env.sites.size());
          CHECK(env.other_env_references == 0u, "%s: fixture other_t17=%zu expected 0", name,
                env.other_env_references);
        } else {
          const DumpCase& dump = kDumps[index - kFixtureCount];
          CHECK(env.other_env_references == dump.other_env_references, "%s: other_t17=%zu expected=%zu", name,
                env.other_env_references, dump.other_env_references);
          size_t k = 0u;
          for (const SiteExpectation& expectation : kSiteExpectations) {
            if (expectation.hash != dump.hash) {
              continue;
            }
            CHECK(k < env.sites.size(), "%s: site %zu missing", name, k);
            if (k < env.sites.size()) {
              const dxbc::Instruction* site = env.sites[k];
              const size_t instruction_index = static_cast<size_t>(site - decoded.instructions.data());
              CHECK(instruction_index == expectation.instruction_index, "%s: site %zu inst=%zu expected=%zu", name, k,
                    instruction_index, expectation.instruction_index);
              CHECK(site->token_offset == expectation.token_offset, "%s: site %zu token=%zu expected=%zu", name, k,
                    site->token_offset, expectation.token_offset);
              const dxbc::Operand& dst = site->operands[0];
              CHECK(dst.Type() == dxbc::OPERAND_TYPE_TEMP && ((dst.token >> 2u) & 3u) == 0u
                        && !dst.immediates.empty() && dst.immediates[0] == expectation.dst_register
                        && ((dst.token >> 4u) & 0xFu) == expectation.dst_mask,
                    "%s: site %zu dst failed", name, k);
              const dxbc::Operand& coord = site->operands[1];
              CHECK(coord.Type() == dxbc::OPERAND_TYPE_TEMP && !coord.immediates.empty()
                        && coord.immediates[0] == expectation.coord_register,
                    "%s: site %zu coord failed", name, k);
              const dxbc::Operand& lod = site->operands[4];
              if (expectation.lod_type == dxbc::OPERAND_TYPE_TEMP) {
                CHECK(lod.Type() == dxbc::OPERAND_TYPE_TEMP && ((lod.token >> 2u) & 3u) == 2u
                          && !lod.immediates.empty() && lod.immediates[0] == expectation.lod_register
                          && ((lod.token >> 4u) & 3u) == expectation.lod_component,
                      "%s: site %zu lod failed", name, k);
              } else {
                CHECK(lod.Type() == expectation.lod_type && lod.immediates.size() == 1u
                          && lod.immediates[0] == 0u,
                      "%s: site %zu lod failed", name, k);
              }
              ++k;
            }
          }
          CHECK(env.sites.size() == k, "%s: sites=%zu expected=%zu", name, env.sites.size(), k);
        }

        std::printf("%s: decode instructions=%zu identical=%d sites=%zu other_t17=%zu\n", name,
                    decoded.instructions.size(), mismatch == dxbc::TOKENS_IDENTICAL ? 1 : 0, env.sites.size(),
                    env.other_env_references);
        for (const dxbc::Instruction* site : env.sites) {
          const dxbc::Operand& sampler = site->operands[3];
          CHECK(sampler.Type() == dxbc::OPERAND_TYPE_SAMPLER
                    && sampler.Representation(0) == dxbc::INDEX_IMMEDIATE32
                    && !sampler.immediates.empty()
                    && sampler.immediates[0] == contract::kForwardEnvSamplerSlot,
                "%s: site sampler s%u", name, contract::kForwardEnvSamplerSlot);
          const dxbc::Operand& dst = site->operands[0];
          const dxbc::Operand& lod = site->operands[4];
          char lod_text[32] = {};
          if (lod.Type() == dxbc::OPERAND_TYPE_TEMP) {
            constexpr char kComponents[] = "xyzw";
            std::snprintf(lod_text, sizeof(lod_text), "r%u.%c", lod.immediates[0],
                          kComponents[(lod.token >> 4u) & 3u]);
          } else {
            std::snprintf(lod_text, sizeof(lod_text), "l(0x%08X)", lod.immediates[0]);
          }
          std::printf("%s: site inst=%zu token=%zu dst=r%u mask=0x%X coord=r%u lod=%s\n", name,
                      static_cast<size_t>(site - decoded.instructions.data()), site->token_offset,
                      dst.immediates[0], (dst.token >> 4u) & 0xFu, site->operands[1].immediates[0], lod_text);
        }
        std::fflush(stdout);

        if (index == kTailDumpCase) {
          CHECK(std::memcmp(code.data() + 7092u, "SHEX", 4u) == 0, "%s: no SHEX header at byte 7092", name);

          std::vector<uint8_t> length_mutated = code;
          uint32_t length_token = 0u;
          std::memcpy(&length_token, length_mutated.data() + 7100u + 4u, 4u);
          ++length_token;
          std::memcpy(length_mutated.data() + 7100u + 4u, &length_token, 4u);
          dxbc::internal::Span length_program;
          (void)dxbc::internal::ProgramChunk(length_mutated.data(), length_mutated.size(), &length_program);
          const dxbc::Program length_decoded = dxbc::Decode(length_program);
          CHECK(!length_decoded.valid && !length_decoded.error.empty(), "%s: length mutation accepted: %s", name,
                length_decoded.error.c_str());

          std::string truncated_error;
          std::string representation_error;
          if (!env.sites.empty()) {
            std::vector<uint8_t> truncated = code;
            uint32_t opcode_token = 0u;
            const size_t site_byte = 7100u + 4u * env.sites[0]->token_offset;
            std::memcpy(&opcode_token, truncated.data() + site_byte, 4u);
            opcode_token -= 1u << 24u;
            std::memcpy(truncated.data() + site_byte, &opcode_token, 4u);
            dxbc::internal::Span truncated_program;
            (void)dxbc::internal::ProgramChunk(truncated.data(), truncated.size(), &truncated_program);
            const dxbc::Program truncated_decoded = dxbc::Decode(truncated_program);
            truncated_error = truncated_decoded.error;
            CHECK(!truncated_decoded.valid && !truncated_decoded.error.empty(),
                  "%s: truncated mutation accepted: %s", name, truncated_error.c_str());
            CHECK(!dxbc::Patch(truncated.data(), truncated.size(), dxbc::PatchLevel::REHASH).valid,
                  "%s: truncated REHASH accepted", name);

            std::vector<uint8_t> representation = code;
            const size_t operand_token =
                env.sites[0]->token_offset + 1u + env.sites[0]->extended_opcode_tokens.size();
            uint32_t dst_token = 0u;
            std::memcpy(&dst_token, representation.data() + 7100u + 4u * operand_token, 4u);
            dst_token = (dst_token & ~(7u << 22u)) | (5u << 22u);
            std::memcpy(representation.data() + 7100u + 4u * operand_token, &dst_token, 4u);
            dxbc::internal::Span representation_program;
            (void)dxbc::internal::ProgramChunk(representation.data(), representation.size(), &representation_program);
            const dxbc::Program representation_decoded = dxbc::Decode(representation_program);
            representation_error = representation_decoded.error;
            CHECK(!representation_decoded.valid && !representation_decoded.error.empty(),
                  "%s: representation mutation accepted: %s", name, representation_error.c_str());
          }
          std::printf("%s: decode_hardening length=[%s] truncated=[%s] representation=[%s]\n", name,
                      length_decoded.error.c_str(), truncated_error.c_str(), representation_error.c_str());
          std::fflush(stdout);
        }
      }
    }
    return failures == 0u ? 0 : 1;
#undef CHECK
  }

  char executable[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, executable, MAX_PATH);
  for (size_t index = 0u; index < kCaseCount; ++index) {
    char command_line[512] = {};
    std::snprintf(command_line, sizeof(command_line), "\"%s\" --case %zu", executable, index);
    STARTUPINFOA startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    int exit_code = 1;
    if (!CreateProcessA(executable, command_line, nullptr, nullptr, FALSE, 0u, nullptr, nullptr,
                        &startup, &process)) {
      std::printf("FAIL case %zu: CreateProcessA error %lu\n", index, GetLastError());
    } else {
      const DWORD wait_result = WaitForSingleObject(process.hProcess, INFINITE);
      DWORD child_exit_code = 1u;
      GetExitCodeProcess(process.hProcess, &child_exit_code);
      CloseHandle(process.hThread);
      CloseHandle(process.hProcess);
      if (wait_result != WAIT_OBJECT_0) {
        std::printf("FAIL case %zu: WaitForSingleObject %lu\n", index, wait_result);
      } else {
        exit_code = static_cast<int>(child_exit_code);
      }
    }
    if (exit_code == 0) {
      std::printf("case %zu: PASS\n", index);
    } else {
      std::printf("case %zu: FAIL (child exit %d)\n", index, exit_code);
      ++failures;
    }
    std::fflush(stdout);
  }
  std::printf("A74 M1.2 Decode identity: %zu failure(s), %zu case(s)\n", failures, kCaseCount);
  return failures == 0u ? 0 : 1;
}
