// A74 offline DXBC gate, M2.1: Levels None to FRR_EXPORT, token decode/re-emit identity, the t17 site census, the
// encoding oracle and the WARP render harness. Fixtures are compiled from HLSL
// with D3DCompile; the real DevKit dumps in FALCOM_BYTECODE_DIR are authority.
// Every case runs in its own child process so a crash is a reported FAIL.
#include <windows.h>

#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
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
    "no temps, output destination",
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
  clip(input.position.xy);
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
  clip(input.position.xy);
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
  clip(input.position.xy);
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
  clip(input.position.xy);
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
  clip(input.position.xy);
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
  clip(input.position.xy);
  float3 sampled = texEnvMap_g.SampleLevel(SmplCube_s, input.coord.xyz, sceneParams_g.y).xyz;
  return float4(sampled, 1.0) + lights_g[0] * materialParams_g;
}
)hlsl",
    R"hlsl(
struct PSInput { float4 position : SV_Position; float3 coord : TEXCOORD0; };
TextureCube texEnvMap_g : register(t17);
SamplerState SmplCube_s : register(s14);
float4 main(PSInput input) : SV_Target {
  return texEnvMap_g.SampleLevel(SmplCube_s, input.coord, 0);
}
)hlsl",
};

static_assert(std::size(kFixtureNames) == std::size(kFixtures));
constexpr size_t kFixtureCount = std::size(kFixtures);
constexpr size_t kNoTempFixture = 6u;
static_assert(kNoTempFixture < kFixtureCount);

// fxc reuses r0 for the LOD (r0.x) and the .xyz destination, so Patch refuses fixture 2 as LodClobbered.
constexpr size_t kLodClobberFixture = 2u;
constexpr const char* kLodClobberFixtureError =
    "site at instruction 15: LodClobbered (LOD r0 component 0 is in the destination mask)";

struct DumpCase {
  const char* file;
  uint32_t hash;
  contract::ForwardEnvVerdict expected;
  bool eligible;
  int32_t gbuffer_flag;
  size_t other_env_references;
};

// Deferred: 0x491E80DF (census verdict forward_env, cbv [0,2,4,6,7], no b5/b10)
// was not tracked on device #0 in the M1.0 session, so there is no dump. Its
// negative eligibility path is covered by fixture 5. Add
// {"0x491E80DF.ps.cso", 0x491E80DFu, ForwardEnv, false} once a session tracks it.
constexpr DumpCase kDumps[] = {
    {"0x0FD9719F.ps.cso", 0x0FD9719Fu, contract::ForwardEnvVerdict::ForwardEnv, true, 64, 1u},
    {"0xECBAA364.ps.cso", 0xECBAA364u, contract::ForwardEnvVerdict::ForwardEnv, true, 1, 1u},
    {"0x9B6612FF.ps.cso", 0x9B6612FFu, contract::ForwardEnvVerdict::ForwardEnv, true, 1, 1u},
    {"0xC2468BF2.ps.cso", 0xC2468BF2u, contract::ForwardEnvVerdict::ForwardEnv, true, 1, 1u},
    {"0x2162672F.ps.cso", 0x2162672Fu, contract::ForwardEnvVerdict::ForwardEnv, true, 1, 0u},
    {"0xCA3D8596.ps.cso", 0xCA3D8596u, contract::ForwardEnvVerdict::ForwardEnv, false, -1, 2u},
    {"0xE85C5065.ps.cso", 0xE85C5065u, contract::ForwardEnvVerdict::ForwardEnv, true, 1, 0u},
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
    {0xE85C5065u, 221u, 1551u, 5u, 0x7u, 5u, dxbc::OPERAND_TYPE_IMMEDIATE32, 0u, 0u},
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
constexpr size_t kLodClobberDumpCase = kFixtureCount + 1u;
static_assert(kDumps[kLodClobberDumpCase - kFixtureCount].hash == 0xECBAA364u);

// RT0 pixel (0,0) with t49 = FRR (1, 0, 0.5, 1), b0-b13 = 0.5f and lights_g unbound (0). Fixtures 2 (LodClobbered) and 6 are refused.
constexpr float kFrrExpected[][4] = {
    {1.0f, 0.0f, 0.5f, 1.0f},  {0.5f, 1.0f, 0.0f, 0.5f}, {0.0f, 0.0f, 0.0f, 0.0f},  {1.0f, 0.0f, 0.5f, 1.0f},
    {1.0f, 0.0f, 0.5f, 1.0f},  {1.0f, 0.0f, 0.5f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f},
};
static_assert(std::size(kFrrExpected) == kFixtureCount);

// D3DDisassemble lines of the 0x2162672F ONE_SITE patch: dcl_temps 12 -> 13, FRR temp r12, site r6.xyz <- t17.xyzw.
constexpr const char* kTailOneSiteLines[] = {
    "dcl_resource_texture2d (float,float,float,float) t49\n",
    "dcl_temps 13\n",
    "ftou r12.xy, v0.xyxx\n",
    "mov r12.zw, l(0,0,0,0)\n",
    "ld_indexable(texture2d)(float,float,float,float) r12.xyzw, r12.xyzw, t49.xyzw\n",
    "lt r12.w, l(0.000000), r12.w\n",
    "movc r6.xyz, r12.wwww, r12.xyzw, r6.xyzw\n",
};

// u7 at pixel (0,0) after an FRR_EXPORT render: z = 0.5 -> depth24 0x7FFFFF; LOD 0.5 (b-registers 0.5f) -> 8, immediate 0 -> 0.
constexpr uint32_t kLodExportExpected[] = {0x7FFFFF08u, 0x7FFFFF08u, 0u, 0x7FFFFF00u, 0x7FFFFF08u, 0x7FFFFF08u, 0u};
static_assert(std::size(kLodExportExpected) == kFixtureCount);
constexpr uint32_t kExportBlockOpcodes[17] = {0x1Cu, 0x36u, 0x38u, 0x1Cu, 0x32u, 0x33u, 0x1Cu, 0x8Cu, 0xB0u,
                                              0x2Du, 0x55u, 0x55u, 0x20u, 0x2Du, 0x31u, 0x01u, 0x37u};
// D3DDisassemble lines of the 0x2162672F FRR_EXPORT patch: dcl_temps 12 -> 14, T = r12, U = r13, site r6.xyz, LOD l(0).
constexpr const char* kTailExportLines[] = {
    "dcl_resource_texture2d (uint,uint,uint,uint) t50\n", "dcl_uav_typed_texture2d (uint,uint,uint,uint) u7\n",
    "dcl_input_ps_siv linear noperspective v0.xyz, position\n", "dcl_temps 14\n",
    "mul r13.x, v0.z, l(16777215.000000)\n", "mad r13.y, l(0.000000), l(16.000000), l(0.500000)\n",
    "min r13.y, r13.y, l(255.000000)\n", "bfi r13.x, l(24), l(8), r13.x, r13.y\n",
    "atomic_umax u7, r12.xyxx, r13.x\n",
    "ld_indexable(texture2d)(uint,uint,uint,uint) r13.y, r12.xyzw, t50.xxxx\n",
    "ushr r13.x, r13.x, l(8)\n", "ieq r13.x, r13.x, r13.y\n", "and r12.w, r12.w, r13.x\n",
    "movc r6.xyz, r12.wwww, r12.xyzw, r6.xyzw\n"};
// fxc authority for the t50/u7/SV_Position.xyz tokens the FRR_EXPORT block and declarations use.
constexpr const char* kEncodingOracleSource = R"hlsl(
Texture2D<uint> forward_depth : register(t50);
RWTexture2D<uint> forward_lod : register(u7);
cbuffer oracle_constants : register(b0) { uint4 oracle_values; };
float4 main(float4 position : SV_Position) : SV_Target {
  InterlockedMax(forward_lod[uint2(position.xy)], oracle_values.x);
  const uint depth = forward_depth.Load(int3(position.xy, 0));
  return float4(depth, position.z, 0.0, 1.0);
}
)hlsl";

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

  const auto disassemble = [](const std::vector<uint8_t>& bytes, std::string* text) -> HRESULT {
    ID3DBlob* blob = nullptr;
    const HRESULT disassemble_hr = D3DDisassemble(bytes.data(), bytes.size(), 0u, nullptr, &blob);
    text->clear();
    if (blob != nullptr) {
      text->assign(static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize());
      blob->Release();
    }
    return disassemble_hr;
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
      size_t pixel_files = 0u;
      size_t declared_files = 0u;
      size_t all_sites_files = 0u;
      size_t all_sites_total = 0u;
      size_t export_files = 0u;
      size_t export_sites = 0u;
      std::error_code error;
      {
        ID3DBlob* oracle_code = nullptr;
        ID3DBlob* oracle_errors = nullptr;
        const HRESULT oracle_compile_hr =
            D3DCompile(kEncodingOracleSource, std::strlen(kEncodingOracleSource), "encoding oracle", nullptr, nullptr,
                       "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &oracle_code, &oracle_errors);
        if (oracle_errors != nullptr) {
          std::printf("encoding oracle: D3DCompile: %.*s\n", static_cast<int>(oracle_errors->GetBufferSize()),
                      static_cast<const char*>(oracle_errors->GetBufferPointer()));
          oracle_errors->Release();
        }
        CHECK(SUCCEEDED(oracle_compile_hr) && oracle_code != nullptr, "encoding oracle: D3DCompile hr=0x%08X",
              oracle_compile_hr);
        if (SUCCEEDED(oracle_compile_hr) && oracle_code != nullptr) {
          const auto* oracle_begin = static_cast<const uint8_t*>(oracle_code->GetBufferPointer());
          const std::vector<uint8_t> oracle_bytes(oracle_begin, oracle_begin + oracle_code->GetBufferSize());
          oracle_code->Release();
          const auto token_text = [](const std::vector<uint32_t>& tokens) {
            std::string text;
            char word[16] = {};
            for (const uint32_t token : tokens) {
              std::snprintf(word, sizeof(word), "0x%08X ", token);
              text += word;
            }
            return text;
          };
          dxbc::internal::Span oracle_program;
          const bool oracle_chunk =
              dxbc::internal::ProgramChunk(oracle_bytes.data(), oracle_bytes.size(), &oracle_program);
          CHECK(oracle_chunk, "encoding oracle: no SHEX/SHDR chunk");
          if (oracle_chunk) {
            const dxbc::Program oracle = dxbc::Decode(oracle_program);
            CHECK(oracle.valid, "encoding oracle: Decode: %s", oracle.error.c_str());
            if (oracle.valid) {
              const dxbc::Instruction* uav_declaration = nullptr;
              const dxbc::Instruction* depth_declaration = nullptr;
              const dxbc::Instruction* lod_atomic = nullptr;
              const dxbc::Instruction* depth_load = nullptr;
              const dxbc::Instruction* position_declaration = nullptr;
              for (const dxbc::Instruction& instruction : oracle.instructions) {
                if (instruction.Opcode() == dxbc::OPCODE_DCL_UAV_TYPED && uav_declaration == nullptr) {
                  uav_declaration = &instruction;
                }
                if (instruction.Opcode() == dxbc::OPCODE_DCL_RESOURCE && instruction.declaration_tokens.size() >= 2u
                    && instruction.declaration_tokens[1] == contract::kForwardEnvDepthSlot) {
                  depth_declaration = &instruction;
                }
                if (instruction.Opcode() == 0xB0u && lod_atomic == nullptr) {
                  lod_atomic = &instruction;
                }
                if (instruction.Opcode() == 0x2Du && depth_load == nullptr) {
                  depth_load = &instruction;
                }
                if (instruction.Opcode() == dxbc::OPCODE_DCL_INPUT_PS_SIV && instruction.declaration_tokens.size() == 3u
                    && instruction.declaration_tokens[2] == dxbc::kSystemValuePosition) {
                  position_declaration = &instruction;
                }
              }
              CHECK(uav_declaration != nullptr && uav_declaration->opcode_token == 0x0400189Cu
                        && uav_declaration->declaration_tokens
                               == (std::vector<uint32_t>{0x0011E000u, contract::kForwardEnvLodSlot, 0x00004444u}),
                    "encoding oracle: u7 declaration opcode=0x%08X tokens=[%s]",
                    (uav_declaration != nullptr ? uav_declaration->opcode_token : 0u),
                    (uav_declaration != nullptr ? token_text(uav_declaration->declaration_tokens).c_str() : ""));
              CHECK(depth_declaration != nullptr && depth_declaration->opcode_token == 0x04001858u
                        && depth_declaration->declaration_tokens
                               == (std::vector<uint32_t>{0x00107000u, contract::kForwardEnvDepthSlot, 0x00004444u}),
                    "encoding oracle: t50 declaration opcode=0x%08X tokens=[%s]",
                    (depth_declaration != nullptr ? depth_declaration->opcode_token : 0u),
                    (depth_declaration != nullptr ? token_text(depth_declaration->declaration_tokens).c_str() : ""));
              CHECK(lod_atomic != nullptr && lod_atomic->operands.size() == 3u
                        && lod_atomic->operands[0].token == 0x0011E000u
                        && lod_atomic->operands[0].immediates == (std::vector<uint32_t>{contract::kForwardEnvLodSlot}),
                    "encoding oracle: atomic_umax u7 operand=0x%08X tokens=[%s]",
                    (lod_atomic != nullptr && !lod_atomic->operands.empty() ? lod_atomic->operands[0].token : 0u),
                    (lod_atomic != nullptr && !lod_atomic->operands.empty()
                         ? token_text(lod_atomic->operands[0].immediates).c_str()
                         : ""));
              CHECK(depth_load != nullptr
                        && depth_load->extended_opcode_tokens
                               == (std::vector<uint32_t>{0x800000C2u, 0x00111103u}),
                    "encoding oracle: t50 load extended=[%s]",
                    (depth_load != nullptr ? token_text(depth_load->extended_opcode_tokens).c_str() : ""));
              CHECK(position_declaration != nullptr
                        && position_declaration->declaration_tokens[0] == 0x00101072u,
                    "encoding oracle: SV_Position declaration=[%s]",
                    (position_declaration != nullptr ? token_text(position_declaration->declaration_tokens).c_str() : ""));
              dxbc::internal::Span oracle_signature;
              bool oracle_rw_read = false;
              uint8_t oracle_rw_mask = 0u;
              if (dxbc::internal::ChunkData(oracle_bytes.data(), oracle_bytes.size(),
                                            dxbc::internal::FourCC('I', 'S', 'G', 'N'), &oracle_signature)) {
                uint32_t oracle_elements = 0u;
                (void)oracle_signature.Read32(0u, &oracle_elements);
                for (uint32_t element = 0u; element < oracle_elements && !oracle_rw_read; ++element) {
                  uint32_t oracle_system_value = 0u;
                  if (!oracle_signature.Read32(8u + 24u * element + 8u, &oracle_system_value)) break;
                  if (oracle_system_value != dxbc::kSystemValuePosition) continue;
                  oracle_rw_read = oracle_signature.Read8(8u + 24u * element + 21u, &oracle_rw_mask);
                }
              }
              CHECK(oracle_rw_read && oracle_rw_mask == 0x7u, "encoding oracle: ISGN SV_Position rw mask=0x%02X",
                    oracle_rw_mask);
              std::printf("encoding oracle: %s\n", (failures == 0u ? "ok" : "mismatch"));
              std::fflush(stdout);
            }
          }
        }
      }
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

            const bool pixel = (decoded.version_token >> 16u) == 0u;
            if (pixel) {
              ++pixel_files;
            }
            const auto declared_sweep = dxbc::Patch(bytes.data(), bytes.size(), dxbc::PatchLevel::DECL);
            CHECK(declared_sweep.valid == pixel, "%s: sweep DECL valid=%d pixel=%d: %s", file_name.c_str(),
                  declared_sweep.valid ? 1 : 0, pixel ? 1 : 0, declared_sweep.error.c_str());
            if (declared_sweep.valid) {
              ++declared_files;
              dxbc::internal::Span declared_sweep_program;
              const bool declared_sweep_chunk = dxbc::internal::ProgramChunk(
                  declared_sweep.code.data(), declared_sweep.code.size(), &declared_sweep_program);
              CHECK(declared_sweep_chunk, "%s: sweep DECL no SHEX/SHDR chunk", file_name.c_str());
              if (declared_sweep_chunk) {
                const dxbc::Program declared_sweep_decoded = dxbc::Decode(declared_sweep_program);
                CHECK(declared_sweep_decoded.valid, "%s: sweep DECL Decode: %s", file_name.c_str(),
                      declared_sweep_decoded.error.c_str());
              }
            } else {
              CHECK(declared_sweep.error.find("is not ps_5_0") != std::string::npos,
                    "%s: sweep DECL unexpected error: %s", file_name.c_str(), declared_sweep.error.c_str());
            }
            const auto all_sites = dxbc::Patch(bytes.data(), bytes.size(), dxbc::PatchLevel::ALL_SITES);
            CHECK(all_sites.valid == !env.sites.empty(), "%s: sweep ALL_SITES valid=%d sites=%zu: %s",
                  file_name.c_str(), all_sites.valid ? 1 : 0, all_sites.sites, all_sites.error.c_str());
            if (all_sites.valid) {
              ++all_sites_files;
              all_sites_total += all_sites.sites;
            }
            const auto exported = dxbc::Patch(bytes.data(), bytes.size(), dxbc::PatchLevel::FRR_EXPORT);
            CHECK(exported.valid == !env.sites.empty(), "%s: sweep FRR_EXPORT valid=%d sites=%zu: %s",
                  file_name.c_str(), exported.valid ? 1 : 0, exported.sites, exported.error.c_str());
            if (exported.valid) {
              ++export_files;
              export_sites += exported.sites;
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
      CHECK(declared_files == pixel_files && pixel_files >= kDumpCount,
            "sweep declared=%zu pixel=%zu expected=%zu", declared_files, pixel_files, kDumpCount);
      CHECK(all_sites_files == kDumpCount && all_sites_total == std::size(kSiteExpectations),
            "sweep all_sites_files=%zu all_sites=%zu expected files=%zu sites=%zu", all_sites_files,
            all_sites_total, kDumpCount, std::size(kSiteExpectations));
      CHECK(export_files == kDumpCount && export_sites == std::size(kSiteExpectations),
            "sweep export_files=%zu export_sites=%zu expected files=%zu sites=%zu", export_files, export_sites,
            kDumpCount, std::size(kSiteExpectations));
      std::printf("dump folder sweep: files=%zu long_tail=%zu decoded=%zu identical=%zu instructions=%zu immediates=%zu relative=%zu ext_operand=%zu ext_opcode=%zu customdata=%zu site_files=%zu sites=%zu pixel=%zu declared=%zu all_sites_files=%zu all_sites=%zu export_files=%zu export_sites=%zu\n",
                  files, long_tail_files, decoded_files, identical_files, instructions, immediates, relative,
                  ext_operand, ext_opcode, customdata, site_files, sites, pixel_files, declared_files,
                  all_sites_files, all_sites_total, export_files, export_sites);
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
      if (index >= 5u) {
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

    const bool eligible = classification.verdict == contract::ForwardEnvVerdict::ForwardEnv && classification.material;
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
          contract::ForwardEnvInfo info = classification;
          info.gbuffer_flag = dxbc::GBufferFlagLiteral(code.data(), code.size());
          CHECK(info.gbuffer_flag == dump.gbuffer_flag, "%s: gbuffer_flag=%d expected=%d", name,
                info.gbuffer_flag, dump.gbuffer_flag);
          const char* const ineligibility = contract::ForwardEnvIneligibility(info);
          CHECK((ineligibility == nullptr) == dump.eligible, "%s: ineligible=%s eligible=%d", name,
                (ineligibility != nullptr ? ineligibility : "none"), dump.eligible);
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

        if (device != nullptr) {
          // Render harness: a generated fullscreen VS whose outputs mirror this PS's input signature, one float4/uint4/int4
          // per register. Fixtures get 0.5f in b0-b13; dumps get 0 so loops driven by constant-buffer values stay empty on WARP.
          std::string vs_fields;
          std::string vs_values;
          bool linkable = true;
          uint32_t output_register = 0u;
          for (const dxbc::SignatureElement& input : reflection.inputs) {
            const bool position = input.system_value == dxbc::kSystemValuePosition;
            if (input.system_value != 0u && !position) {
              continue;
            }
            linkable = linkable && input.reg == output_register;
            const std::string member = "m" + std::to_string(output_register);
            const std::string type = (input.component_type == dxbc::kComponentUint32
                                          ? "uint4"
                                          : (input.component_type == dxbc::kComponentSint32 ? "int4" : "float4"));
            vs_fields += "  " + type + " " + member + " : " + input.semantic + std::to_string(input.semantic_index) + ";\n";
            if (position) {
              vs_values += "  output." + member + " = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.5, 1.0);\n";
            } else if (type == "float4") {
              vs_values += "  output." + member + " = float4(0.5, 0.25, 0.75, 1.0);\n";
            } else {
              vs_values += "  output." + member + " = " + type + "(0, 0, 0, 0);\n";
            }
            ++output_register;
          }
          CHECK(linkable, "%s: input signature is packed; the generated VS cannot link", name);
          const std::string vs_source = "struct VSOutput {\n" + vs_fields +
                                        "};\nVSOutput main(uint id : SV_VertexID) {\n  VSOutput output;\n"
                                        "  const float2 uv = float2((id << 1) & 2, id & 2);\n" +
                                        vs_values + "  return output;\n}\n";
          ID3DBlob* vs_code = nullptr;
          ID3DBlob* vs_errors = nullptr;
          const HRESULT compile_vs_hr =
              D3DCompile(vs_source.data(), vs_source.size(), "generated vs", nullptr, nullptr, "main", "vs_5_0",
                         D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &vs_code, &vs_errors);
          if (vs_errors != nullptr) {
            std::printf("%s: generated VS D3DCompile: %.*s\n", name, static_cast<int>(vs_errors->GetBufferSize()),
                        static_cast<const char*>(vs_errors->GetBufferPointer()));
            vs_errors->Release();
          }
          ID3D11VertexShader* vertex_shader = nullptr;
          HRESULT vs_hr = compile_vs_hr;
          if (SUCCEEDED(compile_vs_hr)) {
            vs_hr = device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr,
                                               &vertex_shader);
          }
          if (vs_code != nullptr) {
            vs_code->Release();
          }
          CHECK(SUCCEEDED(vs_hr) && vertex_shader != nullptr, "%s: generated VS hr=0x%08X\n%s", name, vs_hr,
                vs_source.c_str());

          constexpr UINT kRenderSize = 8u;
          ID3D11Texture2D* targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
          ID3D11Texture2D* readbacks[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
          ID3D11RenderTargetView* target_views[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
          UINT target_count = 0u;
          for (const dxbc::SignatureElement& output : reflection.outputs) {
            if (output.semantic != "SV_Target" || output.semantic_index >= D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT) {
              continue;
            }
            const DXGI_FORMAT format =
                (output.component_type == dxbc::kComponentUint32
                     ? DXGI_FORMAT_R32G32B32A32_UINT
                     : (output.component_type == dxbc::kComponentSint32 ? DXGI_FORMAT_R32G32B32A32_SINT
                                                                        : DXGI_FORMAT_R32G32B32A32_FLOAT));
            const D3D11_TEXTURE2D_DESC target_desc = {.Width = kRenderSize,
                                                      .Height = kRenderSize,
                                                      .MipLevels = 1u,
                                                      .ArraySize = 1u,
                                                      .Format = format,
                                                      .SampleDesc = {.Count = 1u},
                                                      .Usage = D3D11_USAGE_DEFAULT,
                                                      .BindFlags = D3D11_BIND_RENDER_TARGET};
            if (SUCCEEDED(device->CreateTexture2D(&target_desc, nullptr, &targets[output.semantic_index]))) {
              const D3D11_TEXTURE2D_DESC readback_desc = {.Width = kRenderSize,
                                                          .Height = kRenderSize,
                                                          .MipLevels = 1u,
                                                          .ArraySize = 1u,
                                                          .Format = format,
                                                          .SampleDesc = {.Count = 1u},
                                                          .Usage = D3D11_USAGE_STAGING,
                                                          .BindFlags = 0u,
                                                          .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
              (void)device->CreateTexture2D(&readback_desc, nullptr, &readbacks[output.semantic_index]);
              (void)device->CreateRenderTargetView(targets[output.semantic_index], nullptr,
                                                   &target_views[output.semantic_index]);
            }
            target_count = std::max(target_count, output.semantic_index + 1u);
          }

          constexpr uint16_t kCubeTexel[4] = {0x3400u, 0x3800u, 0x3A00u, 0x3C00u};  // (0.25, 0.5, 0.75, 1) half
          D3D11_SUBRESOURCE_DATA cube_faces[6] = {};
          for (D3D11_SUBRESOURCE_DATA& face : cube_faces) {
            face = {.pSysMem = kCubeTexel, .SysMemPitch = sizeof(kCubeTexel)};
          }
          const D3D11_TEXTURE2D_DESC cube_desc = {.Width = 1u,
                                                  .Height = 1u,
                                                  .MipLevels = 1u,
                                                  .ArraySize = 6u,
                                                  .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                  .SampleDesc = {.Count = 1u},
                                                  .Usage = D3D11_USAGE_IMMUTABLE,
                                                  .BindFlags = D3D11_BIND_SHADER_RESOURCE,
                                                  .MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE};
          ID3D11Texture2D* cube_texture = nullptr;
          (void)device->CreateTexture2D(&cube_desc, cube_faces, &cube_texture);
          D3D11_SHADER_RESOURCE_VIEW_DESC cube_view_desc = {
              .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
              .ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE,
          };
          cube_view_desc.TextureCube.MipLevels = 1u;
          ID3D11ShaderResourceView* cube_view = nullptr;
          (void)device->CreateShaderResourceView(cube_texture, &cube_view_desc, &cube_view);

          std::vector<uint16_t> frr_texels(kRenderSize * kRenderSize * 4u);
          for (size_t texel = 0u; texel < frr_texels.size(); texel += 4u) {
            frr_texels[texel + 0u] = 0x3C00u;
            frr_texels[texel + 1u] = 0x0000u;
            frr_texels[texel + 2u] = 0x3800u;
            frr_texels[texel + 3u] = 0x3C00u;
          }
          const D3D11_TEXTURE2D_DESC frr_desc = {.Width = kRenderSize,
                                                  .Height = kRenderSize,
                                                  .MipLevels = 1u,
                                                  .ArraySize = 1u,
                                                  .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                  .SampleDesc = {.Count = 1u},
                                                  .Usage = D3D11_USAGE_IMMUTABLE,
                                                  .BindFlags = D3D11_BIND_SHADER_RESOURCE};
          const D3D11_SUBRESOURCE_DATA frr_data = {.pSysMem = frr_texels.data(),
                                                   .SysMemPitch = kRenderSize * 8u};
          ID3D11Texture2D* frr_texture = nullptr;
          (void)device->CreateTexture2D(&frr_desc, &frr_data, &frr_texture);
          ID3D11ShaderResourceView* frr_view = nullptr;
          (void)device->CreateShaderResourceView(frr_texture, nullptr, &frr_view);

          const D3D11_TEXTURE2D_DESC lod_desc = {.Width = kRenderSize,
                                                 .Height = kRenderSize,
                                                 .MipLevels = 1u,
                                                 .ArraySize = 1u,
                                                 .Format = DXGI_FORMAT_R32_UINT,
                                                 .SampleDesc = {.Count = 1u},
                                                 .Usage = D3D11_USAGE_DEFAULT,
                                                 .BindFlags = D3D11_BIND_UNORDERED_ACCESS};
          const D3D11_TEXTURE2D_DESC lod_readback_desc = {.Width = kRenderSize,
                                                          .Height = kRenderSize,
                                                          .MipLevels = 1u,
                                                          .ArraySize = 1u,
                                                          .Format = DXGI_FORMAT_R32_UINT,
                                                          .SampleDesc = {.Count = 1u},
                                                          .Usage = D3D11_USAGE_STAGING,
                                                          .BindFlags = 0u,
                                                          .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
          ID3D11Texture2D* lod_texture = nullptr;
          (void)device->CreateTexture2D(&lod_desc, nullptr, &lod_texture);
          ID3D11Texture2D* lod_readback = nullptr;
          (void)device->CreateTexture2D(&lod_readback_desc, nullptr, &lod_readback);
          ID3D11UnorderedAccessView* lod_uav = nullptr;
          (void)device->CreateUnorderedAccessView(lod_texture, nullptr, &lod_uav);

          std::vector<uint32_t> depth_match_texels(kRenderSize * kRenderSize, 0x7FFFFF00u);
          std::vector<uint32_t> depth_mismatch_texels(kRenderSize * kRenderSize, 0x12345600u);
          const D3D11_TEXTURE2D_DESC depth_desc = {.Width = kRenderSize,
                                                   .Height = kRenderSize,
                                                   .MipLevels = 1u,
                                                   .ArraySize = 1u,
                                                   .Format = DXGI_FORMAT_R32_UINT,
                                                   .SampleDesc = {.Count = 1u},
                                                   .Usage = D3D11_USAGE_IMMUTABLE,
                                                   .BindFlags = D3D11_BIND_SHADER_RESOURCE};
          const D3D11_SUBRESOURCE_DATA depth_match_data = {.pSysMem = depth_match_texels.data(),
                                                           .SysMemPitch = kRenderSize * 4u};
          const D3D11_SUBRESOURCE_DATA depth_mismatch_data = {.pSysMem = depth_mismatch_texels.data(),
                                                              .SysMemPitch = kRenderSize * 4u};
          ID3D11Texture2D* depth_match_texture = nullptr;
          ID3D11Texture2D* depth_mismatch_texture = nullptr;
          (void)device->CreateTexture2D(&depth_desc, &depth_match_data, &depth_match_texture);
          (void)device->CreateTexture2D(&depth_desc, &depth_mismatch_data, &depth_mismatch_texture);
          ID3D11ShaderResourceView* depth_match_view = nullptr;
          ID3D11ShaderResourceView* depth_mismatch_view = nullptr;
          (void)device->CreateShaderResourceView(depth_match_texture, nullptr, &depth_match_view);
          (void)device->CreateShaderResourceView(depth_mismatch_texture, nullptr, &depth_mismatch_view);

          const std::vector<uint32_t> constants(16384u, (index < kFixtureCount ? 0x3F000000u : 0u));
          const D3D11_BUFFER_DESC constant_desc = {.ByteWidth = 65536u,
                                                    .Usage = D3D11_USAGE_IMMUTABLE,
                                                    .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
          const D3D11_SUBRESOURCE_DATA constant_data = {.pSysMem = constants.data()};
          ID3D11Buffer* constant_buffer = nullptr;
          (void)device->CreateBuffer(&constant_desc, &constant_data, &constant_buffer);
          ID3D11Buffer* constant_buffers[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT] = {};
          std::fill(std::begin(constant_buffers), std::end(constant_buffers), constant_buffer);

          const D3D11_SAMPLER_DESC sampler_desc = {.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
                                                   .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                                                   .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
                                                   .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
                                                   .ComparisonFunc = D3D11_COMPARISON_NEVER,
                                                   .MaxLOD = D3D11_FLOAT32_MAX};
          ID3D11SamplerState* sampler = nullptr;
          (void)device->CreateSamplerState(&sampler_desc, &sampler);
          ID3D11SamplerState* samplers[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] = {};
          std::fill(std::begin(samplers), std::end(samplers), sampler);
          const D3D11_RASTERIZER_DESC rasterizer_desc = {.FillMode = D3D11_FILL_SOLID,
                                                         .CullMode = D3D11_CULL_NONE,
                                                         .DepthClipEnable = TRUE};
          ID3D11RasterizerState* rasterizer = nullptr;
          (void)device->CreateRasterizerState(&rasterizer_desc, &rasterizer);

          CHECK(target_count > 0u && cube_view != nullptr && frr_view != nullptr && constant_buffer != nullptr
                    && sampler != nullptr && rasterizer != nullptr,
                "%s: render harness setup failed", name);

          const auto render = [&](const std::vector<uint8_t>& pixel_code, ID3D11ShaderResourceView* frr,
                                  ID3D11ShaderResourceView* depth, ID3D11UnorderedAccessView* lod,
                                  std::vector<uint8_t>* pixels) -> HRESULT {
            pixels->clear();
            if (vertex_shader == nullptr) return E_FAIL;
            ID3D11PixelShader* pixel_shader = nullptr;
            const HRESULT shader_hr =
                device->CreatePixelShader(pixel_code.data(), pixel_code.size(), nullptr, &pixel_shader);
            if (FAILED(shader_hr)) return shader_hr;
            constexpr float kClear[4] = {};
            for (UINT slot = 0u; slot < target_count; ++slot) {
              if (target_views[slot] != nullptr) {
                context->ClearRenderTargetView(target_views[slot], kClear);
              }
            }
            const D3D11_VIEWPORT viewport = {.Width = static_cast<float>(kRenderSize),
                                             .Height = static_cast<float>(kRenderSize),
                                             .MaxDepth = 1.f};
            context->OMSetRenderTargetsAndUnorderedAccessViews(target_count, target_views, nullptr,
                                                               contract::kForwardEnvLodSlot, 1u, &lod, nullptr);
            context->RSSetViewports(1u, &viewport);
            context->RSSetState(rasterizer);
            context->IASetInputLayout(nullptr);
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            context->VSSetShader(vertex_shader, nullptr, 0u);
            context->PSSetShader(pixel_shader, nullptr, 0u);
            context->PSSetConstantBuffers(0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constant_buffers);
            context->PSSetSamplers(0u, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
            context->PSSetShaderResources(contract::kForwardEnvTextureSlot, 1u, &cube_view);
            context->PSSetShaderResources(contract::kForwardEnvFrrSlot, 1u, &frr);
            context->PSSetShaderResources(contract::kForwardEnvDepthSlot, 1u, &depth);
            context->Draw(3u, 0u);
            for (UINT slot = 0u; slot < target_count; ++slot) {
              if (targets[slot] == nullptr || readbacks[slot] == nullptr) continue;
              context->CopyResource(readbacks[slot], targets[slot]);
              D3D11_MAPPED_SUBRESOURCE mapped = {};
              if (FAILED(context->Map(readbacks[slot], 0u, D3D11_MAP_READ, 0u, &mapped))) continue;
              for (UINT row = 0u; row < kRenderSize; ++row) {
                const auto* row_bytes = static_cast<const uint8_t*>(mapped.pData) + row * mapped.RowPitch;
                pixels->insert(pixels->end(), row_bytes, row_bytes + kRenderSize * 16u);
              }
              context->Unmap(readbacks[slot], 0u);
            }
            pixel_shader->Release();
            return S_OK;
          };

          std::vector<uint8_t> vanilla_pixels;
          const HRESULT vanilla_hr = render(code, frr_view, nullptr, nullptr, &vanilla_pixels);
          CHECK(SUCCEEDED(vanilla_hr) && !vanilla_pixels.empty(), "%s: vanilla render hr=0x%08X", name, vanilla_hr);

          uint32_t original_temps = 0u;
          bool declares_temps = false;
          for (const dxbc::Instruction& instruction : decoded.instructions) {
            if (instruction.declaration && instruction.Opcode() == dxbc::OPCODE_DCL_TEMPS) {
              original_temps = instruction.declaration_tokens[0];
              declares_temps = true;
            }
          }

          const auto declared = dxbc::Patch(code.data(), code.size(), dxbc::PatchLevel::DECL);
          CHECK(declared.valid, "%s: DECL rejected: %s", name, declared.error.c_str());
          if (declared.valid) {
            std::string declared_text;
            const HRESULT declared_disasm_hr = disassemble(declared.code, &declared_text);
            CHECK(SUCCEEDED(declared_disasm_hr), "%s: DECL disassembly hr=0x%08X", name, declared_disasm_hr);
            CHECK(declared_text.find("dcl_resource_texture2d (float,float,float,float) t49\n") != std::string::npos,
                  "%s: DECL missing t49 declaration", name);
            CHECK(declared_text.find("dcl_temps " + std::to_string(original_temps + 1u) + "\n") != std::string::npos,
                  "%s: DECL dcl_temps %u missing", name, original_temps + 1u);

            dxbc::internal::Span declared_program;
            const bool declared_chunk =
                dxbc::internal::ProgramChunk(declared.code.data(), declared.code.size(), &declared_program);
            CHECK(declared_chunk, "%s: DECL no SHEX/SHDR chunk", name);
            if (declared_chunk) {
              const dxbc::Program declared_decoded = dxbc::Decode(declared_program);
              CHECK(declared_decoded.valid, "%s: DECL Decode: %s", name, declared_decoded.error.c_str());
              if (declared_decoded.valid) {
                const size_t declared_mismatch =
                    dxbc::FirstTokenMismatch(declared_program, dxbc::Encode(declared_decoded));
                CHECK(declared_mismatch == dxbc::TOKENS_IDENTICAL, "%s: DECL re-encode differs at token %zu", name,
                      declared_mismatch);
                CHECK(declared_decoded.instructions.size()
                          == decoded.instructions.size() + (declares_temps ? 1u : 2u),
                      "%s: DECL instructions=%zu expected=%zu", name, declared_decoded.instructions.size(),
                      decoded.instructions.size() + (declares_temps ? 1u : 2u));

                size_t frr_declaration = SIZE_MAX;
                size_t frr_declarations = 0u;
                for (size_t i = 0u; i < declared_decoded.instructions.size(); ++i) {
                  const dxbc::Instruction& instruction = declared_decoded.instructions[i];
                  if (instruction.declaration && instruction.opcode_token == 0x04001858u
                      && instruction.declaration_tokens
                             == std::vector<uint32_t>{0x00107000u, contract::kForwardEnvFrrSlot, 0x00005555u}) {
                    frr_declaration = i;
                    ++frr_declarations;
                  }
                }
                CHECK(frr_declarations == 1u, "%s: DECL t49 declarations=%zu expected 1", name, frr_declarations);
                if (frr_declaration != SIZE_MAX) {
                  CHECK(frr_declaration > 0u
                            && (declared_decoded.instructions[frr_declaration - 1u].Opcode()
                                    == dxbc::OPCODE_DCL_RESOURCE
                                || declared_decoded.instructions[frr_declaration - 1u].Opcode()
                                       == dxbc::OPCODE_DCL_RESOURCE_RAW
                                || declared_decoded.instructions[frr_declaration - 1u].Opcode()
                                       == dxbc::OPCODE_DCL_RESOURCE_STRUCTURED),
                        "%s: DECL t49 does not follow an SRV declaration", name);
                  CHECK(frr_declaration + 1u < declared_decoded.instructions.size()
                            && declared_decoded.instructions[frr_declaration + 1u].Opcode()
                                   != dxbc::OPCODE_DCL_RESOURCE
                            && declared_decoded.instructions[frr_declaration + 1u].Opcode()
                                   != dxbc::OPCODE_DCL_RESOURCE_RAW
                            && declared_decoded.instructions[frr_declaration + 1u].Opcode()
                                   != dxbc::OPCODE_DCL_RESOURCE_STRUCTURED,
                        "%s: DECL t49 is not after the last SRV declaration", name);
                }

                std::vector<uint8_t> declared_pixels;
                const HRESULT declared_hr = render(declared.code, frr_view, nullptr, nullptr, &declared_pixels);
                CHECK(SUCCEEDED(declared_hr) && declared_pixels == vanilla_pixels,
                      "%s: DECL pixels differ from vanilla hr=0x%08X", name, declared_hr);

                const auto redeclared =
                    dxbc::Patch(declared.code.data(), declared.code.size(), dxbc::PatchLevel::DECL);
                CHECK(!redeclared.valid && redeclared.error == "t49 already declared",
                      "%s: DECL re-patch accepted: %s", name, redeclared.error.c_str());

                std::printf("%s: decl temps=%u->%u instructions=%zu->%zu warp=0x%08X pixels=%s\n", name,
                            original_temps, original_temps + 1u, decoded.instructions.size(),
                            declared_decoded.instructions.size(), declared_hr,
                            declared_pixels == vanilla_pixels ? "identical" : "DIFFERENT");
                std::fflush(stdout);
              }
            }
          }

          if (index == kTailDumpCase) {
            std::vector<uint8_t> temps_mutated = code;
            uint32_t temps_value = 0u;
            std::memcpy(&temps_value, temps_mutated.data() + 7100u + 4u * 169u, 4u);
            CHECK(temps_value == 12u, "%s: tail dcl_temps token=%u expected 12", name, temps_value);
            temps_value = dxbc::MAX_TEMPS;
            std::memcpy(temps_mutated.data() + 7100u + 4u * 169u, &temps_value, 4u);
            const auto limited = dxbc::Patch(temps_mutated.data(), temps_mutated.size(), dxbc::PatchLevel::DECL);
            CHECK(!limited.valid && limited.error == "dcl_temps 4096 + 1 exceeds 4096",
                  "%s: decl_temps_limit=[%s]", name, limited.error.c_str());
            std::printf("%s: decl_temps_limit=[%s]\n", name, limited.error.c_str());
            std::fflush(stdout);
            const auto export_limited =
                dxbc::Patch(temps_mutated.data(), temps_mutated.size(), dxbc::PatchLevel::FRR_EXPORT);
            CHECK(!export_limited.valid && export_limited.error == "dcl_temps 4096 + 1 exceeds 4096",
                  "%s: export_decl_temps_limit=[%s]", name, export_limited.error.c_str());
            std::printf("%s: export_decl_temps_limit=[%s]\n", name, export_limited.error.c_str());
            std::fflush(stdout);

            size_t position_byte = 0u;
            for (const dxbc::Instruction& instruction : decoded.instructions) {
              if (instruction.Opcode() == dxbc::OPCODE_DCL_INPUT_PS_SIV && instruction.declaration_tokens.size() == 3u
                  && instruction.declaration_tokens[2] == dxbc::kSystemValuePosition) {
                position_byte = 7100u + 4u * (instruction.token_offset + 3u);  // opcode, operand, register, name
              }
            }
            CHECK(position_byte != 0u, "%s: tail has no dcl_input_ps_siv position", name);
            if (position_byte != 0u) {
              std::vector<uint8_t> unpositioned = code;
              constexpr uint32_t kUndefinedName = 0u;  // D3D10_SB_NAME_UNDEFINED
              std::memcpy(unpositioned.data() + position_byte, &kUndefinedName, 4u);
              const auto no_position =
                  dxbc::Patch(unpositioned.data(), unpositioned.size(), dxbc::PatchLevel::ONE_SITE);
              CHECK(!no_position.valid && no_position.error == "SV_Position is not declared (dcl_input_ps_siv)",
                    "%s: one_site_no_position=[%s]", name, no_position.error.c_str());
              std::printf("%s: one_site_no_position=[%s]\n", name, no_position.error.c_str());
              std::fflush(stdout);
            }
          }

          constexpr uint32_t kBlockOpcodes[5] = {0x1Cu, 0x36u, 0x2Du, 0x31u, 0x37u};
          const auto one_site = dxbc::Patch(code.data(), code.size(), dxbc::PatchLevel::ONE_SITE);
          if (index == kNoTempFixture) {
            CHECK(!one_site.valid && one_site.error.find("destination is not a plain temp") != std::string::npos,
                  "%s: ONE_SITE accepted output-destination fixture: %s", name, one_site.error.c_str());
          } else if (index == kLodClobberFixture) {
            CHECK(!one_site.valid && one_site.error == kLodClobberFixtureError,
                  "%s: ONE_SITE lod_clobbered=[%s]", name, one_site.error.c_str());
          } else {
            CHECK(one_site.valid && one_site.sites == 1u, "%s: ONE_SITE valid=%d sites=%zu: %s", name,
                  one_site.valid ? 1 : 0, one_site.sites, one_site.error.c_str());
          }
          if (one_site.valid) {
            std::string one_site_text;
            const HRESULT one_site_disasm_hr = disassemble(one_site.code, &one_site_text);
            CHECK(SUCCEEDED(one_site_disasm_hr), "%s: ONE_SITE disassembly hr=0x%08X", name, one_site_disasm_hr);

            dxbc::internal::Span one_site_program;
            const bool one_site_chunk =
                dxbc::internal::ProgramChunk(one_site.code.data(), one_site.code.size(), &one_site_program);
            CHECK(one_site_chunk, "%s: ONE_SITE no SHEX/SHDR chunk", name);
            if (one_site_chunk) {
              const dxbc::Program one_site_decoded = dxbc::Decode(one_site_program);
              CHECK(one_site_decoded.valid, "%s: ONE_SITE Decode: %s", name, one_site_decoded.error.c_str());
              if (one_site_decoded.valid) {
                const size_t one_site_mismatch =
                    dxbc::FirstTokenMismatch(one_site_program, dxbc::Encode(one_site_decoded));
                CHECK(one_site_mismatch == dxbc::TOKENS_IDENTICAL, "%s: ONE_SITE re-encode differs at token %zu", name,
                      one_site_mismatch);
                CHECK(one_site_decoded.instructions.size()
                          == decoded.instructions.size() + (declares_temps ? 1u : 2u) + 5u,
                      "%s: ONE_SITE instructions=%zu expected=%zu", name, one_site_decoded.instructions.size(),
                      decoded.instructions.size() + (declares_temps ? 1u : 2u) + 5u);

                const size_t site_index =
                    static_cast<size_t>(env.sites[0] - decoded.instructions.data()) + (declares_temps ? 1u : 2u);
                for (size_t k = 0u; k < std::size(kBlockOpcodes); ++k) {
                  const size_t block_index = site_index + 1u + k;
                  CHECK(block_index < one_site_decoded.instructions.size(),
                        "%s: ONE_SITE block index %zu out of %zu", name, block_index,
                        one_site_decoded.instructions.size());
                  if (block_index < one_site_decoded.instructions.size()) {
                    CHECK(one_site_decoded.instructions[block_index].Opcode() == kBlockOpcodes[k],
                          "%s: ONE_SITE block inst=%zu opcode=0x%X expected=0x%X", name, block_index,
                          one_site_decoded.instructions[block_index].Opcode(), kBlockOpcodes[k]);
                  }
                }

                std::vector<uint8_t> unbound_pixels;
                const HRESULT unbound_hr = render(one_site.code, nullptr, nullptr, nullptr, &unbound_pixels);
                CHECK(SUCCEEDED(unbound_hr) && unbound_pixels == vanilla_pixels,
                      "%s: ONE_SITE unbound pixels differ from vanilla hr=0x%08X", name, unbound_hr);

                std::vector<uint8_t> bound_pixels;
                const HRESULT bound_hr = render(one_site.code, frr_view, nullptr, nullptr, &bound_pixels);
                CHECK(SUCCEEDED(bound_hr), "%s: ONE_SITE bound render hr=0x%08X", name, bound_hr);
                const bool bound_differs = bound_pixels != vanilla_pixels;
                float rt0[4] = {};
                if (bound_pixels.size() >= sizeof(rt0)) {
                  std::memcpy(rt0, bound_pixels.data(), sizeof(rt0));
                }
                if (index < kFixtureCount) {
                  CHECK(bound_differs, "%s: ONE_SITE bound pixels equal vanilla", name);
                  CHECK(std::memcmp(rt0, kFrrExpected[index], sizeof(rt0)) == 0,
                        "%s: FRR rt0=(%g,%g,%g,%g) expected=(%g,%g,%g,%g)", name, rt0[0], rt0[1], rt0[2], rt0[3],
                        kFrrExpected[index][0], kFrrExpected[index][1], kFrrExpected[index][2],
                        kFrrExpected[index][3]);
                }
                if (index == kTailDumpCase) {
                  for (const char* line : kTailOneSiteLines) {
                    CHECK(one_site_text.find(line) != std::string::npos, "%s: ONE_SITE disassembly lacks %s", name,
                          line);
                  }
                }
                std::printf("%s: one_site sites=%zu temp=r%u instructions=%zu unbound_identical=%d "
                            "bound_differs=%d rt0=(%g,%g,%g,%g)\n",
                            name, one_site.sites, original_temps, one_site_decoded.instructions.size(),
                            (unbound_pixels == vanilla_pixels ? 1 : 0), (bound_differs ? 1 : 0), rt0[0], rt0[1],
                            rt0[2], rt0[3]);
                std::fflush(stdout);
              }
            }
          }

          size_t expected_sites = 1u;
          if (index >= kFixtureCount) {
            expected_sites = 0u;
            for (const SiteExpectation& expectation : kSiteExpectations) {
              if (expectation.hash == kDumps[index - kFixtureCount].hash) {
                ++expected_sites;
              }
            }
          }
          const auto all_sites = dxbc::Patch(code.data(), code.size(), dxbc::PatchLevel::ALL_SITES);
          if (index == kNoTempFixture) {
            CHECK(!all_sites.valid && all_sites.error.find("destination is not a plain temp") != std::string::npos,
                  "%s: ALL_SITES accepted output-destination fixture: %s", name, all_sites.error.c_str());
          } else if (index == kLodClobberFixture) {
            CHECK(!all_sites.valid && all_sites.error == kLodClobberFixtureError,
                  "%s: ALL_SITES lod_clobbered=[%s]", name, all_sites.error.c_str());
          } else {
            CHECK(all_sites.valid && all_sites.sites == expected_sites, "%s: ALL_SITES valid=%d sites=%zu: %s",
                  name, all_sites.valid ? 1 : 0, all_sites.sites, all_sites.error.c_str());
          }
          if (!all_sites.valid) {
            std::printf("%s: all_sites_refused=[%s]\n", name, all_sites.error.c_str());
            std::fflush(stdout);
          }
          if (all_sites.valid) {
            std::string all_sites_text;
            const HRESULT all_sites_disasm_hr = disassemble(all_sites.code, &all_sites_text);
            CHECK(SUCCEEDED(all_sites_disasm_hr), "%s: ALL_SITES disassembly hr=0x%08X", name,
                  all_sites_disasm_hr);

            dxbc::internal::Span all_sites_program;
            const bool all_sites_chunk =
                dxbc::internal::ProgramChunk(all_sites.code.data(), all_sites.code.size(), &all_sites_program);
            CHECK(all_sites_chunk, "%s: ALL_SITES no SHEX/SHDR chunk", name);
            if (all_sites_chunk) {
              const dxbc::Program all_sites_decoded = dxbc::Decode(all_sites_program);
              CHECK(all_sites_decoded.valid, "%s: ALL_SITES Decode: %s", name, all_sites_decoded.error.c_str());
              if (all_sites_decoded.valid) {
                const size_t all_sites_mismatch =
                    dxbc::FirstTokenMismatch(all_sites_program, dxbc::Encode(all_sites_decoded));
                CHECK(all_sites_mismatch == dxbc::TOKENS_IDENTICAL, "%s: ALL_SITES re-encode differs at token %zu",
                      name, all_sites_mismatch);
                CHECK(all_sites_decoded.instructions.size()
                          == decoded.instructions.size() + (declares_temps ? 1u : 2u) + 5u * expected_sites,
                      "%s: ALL_SITES instructions=%zu expected=%zu", name, all_sites_decoded.instructions.size(),
                      decoded.instructions.size() + (declares_temps ? 1u : 2u) + 5u * expected_sites);

                for (size_t k = 0u; k < expected_sites; ++k) {
                  const size_t site_index =
                      static_cast<size_t>(env.sites[k] - decoded.instructions.data())
                      + (declares_temps ? 1u : 2u) + 5u * k;
                  for (size_t block = 0u; block < std::size(kBlockOpcodes); ++block) {
                    const size_t block_index = site_index + 1u + block;
                    CHECK(block_index < all_sites_decoded.instructions.size(),
                          "%s: ALL_SITES block index %zu out of %zu", name, block_index,
                          all_sites_decoded.instructions.size());
                    if (block_index < all_sites_decoded.instructions.size()) {
                      CHECK(all_sites_decoded.instructions[block_index].Opcode() == kBlockOpcodes[block],
                            "%s: ALL_SITES block inst=%zu opcode=0x%X expected=0x%X", name, block_index,
                            all_sites_decoded.instructions[block_index].Opcode(), kBlockOpcodes[block]);
                    }
                  }
                }

                if (expected_sites == 1u) {
                  CHECK(all_sites.code == one_site.code, "%s: ALL_SITES differs from ONE_SITE", name);
                }

                std::vector<uint8_t> unbound_pixels;
                const HRESULT unbound_hr = render(all_sites.code, nullptr, nullptr, nullptr, &unbound_pixels);
                CHECK(SUCCEEDED(unbound_hr) && unbound_pixels == vanilla_pixels,
                      "%s: ALL_SITES unbound pixels differ from vanilla hr=0x%08X", name, unbound_hr);

                std::vector<uint8_t> bound_pixels;
                const HRESULT bound_hr = render(all_sites.code, frr_view, nullptr, nullptr, &bound_pixels);
                CHECK(SUCCEEDED(bound_hr), "%s: ALL_SITES bound render hr=0x%08X", name, bound_hr);
                const bool bound_differs = bound_pixels != vanilla_pixels;
                float rt0[4] = {};
                if (bound_pixels.size() >= sizeof(rt0)) {
                  std::memcpy(rt0, bound_pixels.data(), sizeof(rt0));
                }
                if (index < kFixtureCount) {
                  CHECK(bound_differs, "%s: ALL_SITES bound pixels equal vanilla", name);
                  CHECK(std::memcmp(rt0, kFrrExpected[index], sizeof(rt0)) == 0,
                        "%s: ALL_SITES FRR rt0=(%g,%g,%g,%g) expected=(%g,%g,%g,%g)", name, rt0[0], rt0[1],
                        rt0[2], rt0[3], kFrrExpected[index][0], kFrrExpected[index][1], kFrrExpected[index][2],
                        kFrrExpected[index][3]);
                }
                std::printf("%s: all_sites sites=%zu instructions=%zu unbound_identical=%d bound_differs=%d "
                            "rt0=(%g,%g,%g,%g)\n",
                            name, all_sites.sites, all_sites_decoded.instructions.size(),
                            (unbound_pixels == vanilla_pixels ? 1 : 0), (bound_differs ? 1 : 0), rt0[0], rt0[1],
                            rt0[2], rt0[3]);
                std::fflush(stdout);
              }
            }
          }

          const auto exported = dxbc::Patch(code.data(), code.size(), dxbc::PatchLevel::FRR_EXPORT);
          if (index == kNoTempFixture) {
            CHECK(!exported.valid && exported.error.find("destination is not a plain temp") != std::string::npos,
                  "%s: FRR_EXPORT accepted output-destination fixture: %s", name, exported.error.c_str());
          } else if (index == kLodClobberFixture) {
            CHECK(!exported.valid && exported.error == kLodClobberFixtureError,
                  "%s: FRR_EXPORT lod_clobbered=[%s]", name, exported.error.c_str());
          } else {
            CHECK(exported.valid && exported.sites == expected_sites, "%s: FRR_EXPORT valid=%d sites=%zu: %s", name,
                  exported.valid ? 1 : 0, exported.sites, exported.error.c_str());
          }
          if (!exported.valid) {
            std::printf("%s: frr_export_refused=[%s]\n", name, exported.error.c_str());
            std::fflush(stdout);
          }
          if (exported.valid) {
            std::string export_text;
            const HRESULT export_disasm_hr = disassemble(exported.code, &export_text);
            CHECK(SUCCEEDED(export_disasm_hr), "%s: FRR_EXPORT disassembly hr=0x%08X", name, export_disasm_hr);

            dxbc::internal::Span export_program;
            const bool export_chunk =
                dxbc::internal::ProgramChunk(exported.code.data(), exported.code.size(), &export_program);
            CHECK(export_chunk, "%s: FRR_EXPORT no SHEX/SHDR chunk", name);
            if (export_chunk) {
              const dxbc::Program exported_decoded = dxbc::Decode(export_program);
              CHECK(exported_decoded.valid, "%s: FRR_EXPORT Decode: %s", name, exported_decoded.error.c_str());
              if (exported_decoded.valid) {
                const size_t export_mismatch =
                    dxbc::FirstTokenMismatch(export_program, dxbc::Encode(exported_decoded));
                CHECK(export_mismatch == dxbc::TOKENS_IDENTICAL, "%s: FRR_EXPORT re-encode differs at token %zu",
                      name, export_mismatch);
                // A74 F1: the patch never writes o1, so the G-buffer flag literal survives every eligible dump.
                if (index >= kFixtureCount && kDumps[index - kFixtureCount].eligible) {
                  CHECK(dxbc::GBufferFlagLiteral(exported.code.data(), exported.code.size())
                            == kDumps[index - kFixtureCount].gbuffer_flag,
                        "%s: FRR_EXPORT changed the G-buffer flag literal", name);
                }
                CHECK(exported_decoded.instructions.size()
                          == decoded.instructions.size() + (declares_temps ? 3u : 4u) + 17u * expected_sites,
                      "%s: FRR_EXPORT instructions=%zu expected=%zu", name, exported_decoded.instructions.size(),
                      decoded.instructions.size() + (declares_temps ? 3u : 4u) + 17u * expected_sites);

                for (size_t k = 0u; k < expected_sites; ++k) {
                  const size_t site_index = static_cast<size_t>(env.sites[k] - decoded.instructions.data())
                                            + (declares_temps ? 3u : 4u) + 17u * k;
                  for (size_t block = 0u; block < std::size(kExportBlockOpcodes); ++block) {
                    const size_t block_index = site_index + 1u + block;
                    CHECK(block_index < exported_decoded.instructions.size(),
                          "%s: FRR_EXPORT block index %zu out of %zu", name, block_index,
                          exported_decoded.instructions.size());
                    if (block_index < exported_decoded.instructions.size()) {
                      CHECK(exported_decoded.instructions[block_index].Opcode() == kExportBlockOpcodes[block],
                            "%s: FRR_EXPORT block inst=%zu opcode=0x%X expected=0x%X", name, block_index,
                            exported_decoded.instructions[block_index].Opcode(), kExportBlockOpcodes[block]);
                    }
                  }
                }

                if (index == kTailDumpCase) {
                  for (const char* line : kTailExportLines) {
                    CHECK(export_text.find(line) != std::string::npos, "%s: FRR_EXPORT disassembly lacks %s", name,
                          line);
                  }
                }

                std::vector<uint8_t> export_unbound_pixels;
                const HRESULT export_unbound_hr =
                    render(exported.code, nullptr, nullptr, nullptr, &export_unbound_pixels);
                CHECK(SUCCEEDED(export_unbound_hr) && export_unbound_pixels == vanilla_pixels,
                      "%s: FRR_EXPORT unbound pixels differ from vanilla hr=0x%08X", name, export_unbound_hr);

                constexpr UINT kLodClear[4] = {};
                context->ClearUnorderedAccessViewUint(lod_uav, kLodClear);
                std::vector<uint8_t> lod_pixels;
                const HRESULT lod_hr = render(exported.code, nullptr, nullptr, lod_uav, &lod_pixels);
                CHECK(SUCCEEDED(lod_hr) && lod_pixels == vanilla_pixels,
                      "%s: FRR_EXPORT lod pixels differ from vanilla hr=0x%08X", name, lod_hr);
                context->CopyResource(lod_readback, lod_texture);
                uint32_t lod_export = 0u;
                D3D11_MAPPED_SUBRESOURCE lod_map = {};
                if (SUCCEEDED(context->Map(lod_readback, 0u, D3D11_MAP_READ, 0u, &lod_map))) {
                  lod_export = *static_cast<const uint32_t*>(lod_map.pData);
                  context->Unmap(lod_readback, 0u);
                }
                if (index < kFixtureCount) {
                  CHECK(lod_export == kLodExportExpected[index],
                        "%s: FRR_EXPORT lod=0x%08X expected=0x%08X", name, lod_export, kLodExportExpected[index]);
                } else if (eligible) {
                  CHECK((lod_export >> 8u) == 0x7FFFFFu, "%s: FRR_EXPORT lod=0x%08X depth24=0x%X", name, lod_export,
                        lod_export >> 8u);
                } else {
                  CHECK(lod_export == 0u || (lod_export >> 8u) == 0x7FFFFFu, "%s: FRR_EXPORT non-eligible lod=0x%08X",
                        name, lod_export);
                }

                std::vector<uint8_t> match_pixels;
                const HRESULT match_hr = render(exported.code, frr_view, depth_match_view, nullptr, &match_pixels);
                CHECK(SUCCEEDED(match_hr), "%s: FRR_EXPORT depth match render hr=0x%08X", name, match_hr);
                float match_rt0[4] = {};
                if (match_pixels.size() >= sizeof(match_rt0)) {
                  std::memcpy(match_rt0, match_pixels.data(), sizeof(match_rt0));
                }
                if (index < kFixtureCount) {
                  CHECK(match_pixels != vanilla_pixels, "%s: FRR_EXPORT match pixels equal vanilla", name);
                  CHECK(std::memcmp(match_rt0, kFrrExpected[index], sizeof(match_rt0)) == 0,
                        "%s: FRR_EXPORT match rt0=(%g,%g,%g,%g) expected=(%g,%g,%g,%g)", name, match_rt0[0],
                        match_rt0[1], match_rt0[2], match_rt0[3], kFrrExpected[index][0], kFrrExpected[index][1],
                        kFrrExpected[index][2], kFrrExpected[index][3]);
                }

                std::vector<uint8_t> mismatch_pixels;
                const HRESULT mismatch_hr =
                    render(exported.code, frr_view, depth_mismatch_view, nullptr, &mismatch_pixels);
                CHECK(SUCCEEDED(mismatch_hr) && mismatch_pixels == vanilla_pixels,
                      "%s: FRR_EXPORT depth mismatch pixels differ from vanilla hr=0x%08X", name, mismatch_hr);

                std::vector<uint8_t> frr_only_pixels;
                const HRESULT frr_only_hr = render(exported.code, frr_view, nullptr, nullptr, &frr_only_pixels);
                CHECK(SUCCEEDED(frr_only_hr) && frr_only_pixels == vanilla_pixels,
                      "%s: FRR_EXPORT frr-only pixels differ from vanilla hr=0x%08X", name, frr_only_hr);

                std::printf("%s: frr_export sites=%zu unbound_identical=%d export_identical=%d lod=0x%08X match_rt0=(%g,%g,%g,%g) mismatch_identical=%d frr_only_identical=%d\n",
                            name, exported.sites, (export_unbound_pixels == vanilla_pixels ? 1 : 0),
                            (lod_pixels == vanilla_pixels ? 1 : 0), lod_export, match_rt0[0], match_rt0[1],
                            match_rt0[2], match_rt0[3], (mismatch_pixels == vanilla_pixels ? 1 : 0),
                            (frr_only_pixels == vanilla_pixels ? 1 : 0));
                std::fflush(stdout);
              }
            }
          }

          if (!eligible) {
            std::printf("%s: registry gate leaves this shader vanilla (no_material_cb)\n", name);
            std::fflush(stdout);
          }
          if (index == kLodClobberDumpCase && !env.sites.empty()) {
            CHECK(std::memcmp(code.data() + 7640u, "SHEX", 4u) == 0, "%s: no SHEX header at byte 7640", name);
            const uint32_t site_length = (env.sites[0]->opcode_token >> 24u) & 0x7Fu;
            CHECK(site_length == 13u, "%s: lod_clobber site length %u expected 13", name, site_length);
            std::vector<uint8_t> clobbered = code;
            const size_t lod_byte = 7648u + 4u * (env.sites[0]->token_offset + 12u);
            uint32_t lod_register = 0u;
            std::memcpy(&lod_register, clobbered.data() + lod_byte, 4u);
            CHECK(lod_register == 3u, "%s: lod_clobber register token=%u expected 3", name, lod_register);
            const uint32_t destination_register = 4u;
            std::memcpy(clobbered.data() + lod_byte, &destination_register, 4u);

            dxbc::internal::Span clobbered_program;
            const bool clobbered_chunk =
                dxbc::internal::ProgramChunk(clobbered.data(), clobbered.size(), &clobbered_program);
            CHECK(clobbered_chunk, "%s: lod_clobber no SHEX/SHDR chunk", name);
            if (clobbered_chunk) {
              const dxbc::Program clobbered_decoded = dxbc::Decode(clobbered_program);
              CHECK(clobbered_decoded.valid, "%s: lod_clobber Decode: %s", name, clobbered_decoded.error.c_str());
            }
            const auto clobbered_all =
                dxbc::Patch(clobbered.data(), clobbered.size(), dxbc::PatchLevel::ALL_SITES);
            const auto clobbered_one =
                dxbc::Patch(clobbered.data(), clobbered.size(), dxbc::PatchLevel::ONE_SITE);
            CHECK(!clobbered_all.valid && clobbered_all.error.find("LodClobbered") != std::string::npos,
                  "%s: ALL_SITES accepted the clobbering mutation: %s", name, clobbered_all.error.c_str());
            CHECK(!clobbered_one.valid && clobbered_one.error.find("LodClobbered") != std::string::npos,
                  "%s: ONE_SITE accepted the clobbering mutation: %s", name, clobbered_one.error.c_str());
            std::printf("%s: lod_clobbered=[%s]\n", name, clobbered_all.error.c_str());
            std::fflush(stdout);
          }

          for (UINT slot = 0u; slot < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++slot) {
            if (target_views[slot] != nullptr) {
              target_views[slot]->Release();
            }
            if (readbacks[slot] != nullptr) {
              readbacks[slot]->Release();
            }
            if (targets[slot] != nullptr) {
              targets[slot]->Release();
            }
          }
          if (rasterizer != nullptr) {
            rasterizer->Release();
          }
          if (sampler != nullptr) {
            sampler->Release();
          }
          if (constant_buffer != nullptr) {
            constant_buffer->Release();
          }
          if (frr_view != nullptr) {
            frr_view->Release();
          }
          if (frr_texture != nullptr) {
            frr_texture->Release();
          }
          if (lod_uav != nullptr) {
            lod_uav->Release();
          }
          if (lod_readback != nullptr) {
            lod_readback->Release();
          }
          if (lod_texture != nullptr) {
            lod_texture->Release();
          }
          if (depth_match_view != nullptr) {
            depth_match_view->Release();
          }
          if (depth_match_texture != nullptr) {
            depth_match_texture->Release();
          }
          if (depth_mismatch_view != nullptr) {
            depth_mismatch_view->Release();
          }
          if (depth_mismatch_texture != nullptr) {
            depth_mismatch_texture->Release();
          }
          if (cube_view != nullptr) {
            cube_view->Release();
          }
          if (cube_texture != nullptr) {
            cube_texture->Release();
          }
          if (vertex_shader != nullptr) {
            vertex_shader->Release();
          }
        }
      }
    }
    if (context != nullptr) {
      context->Release();
    }
    if (device != nullptr) {
      device->Release();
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
  std::printf("A74 M2.1 FrrExport: %zu failure(s), %zu case(s)\n", failures, kCaseCount);
  return failures == 0u ? 0 : 1;
}
