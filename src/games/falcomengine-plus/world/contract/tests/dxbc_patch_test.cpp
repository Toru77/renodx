// A74 offline DXBC gate, M1.1: Levels None and Rehash. Fixtures are compiled from HLSL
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
};

// Deferred: 0x491E80DF (census verdict forward_env, cbv [0,2,4,6,7], no b5/b10)
// was not tracked on device #0 in the M1.0 session, so there is no dump. Its
// negative eligibility path is covered by fixture 5. Add
// {"0x491E80DF.ps.cso", 0x491E80DFu, ForwardEnv, false} once a session tracks it.
constexpr DumpCase kDumps[] = {
    {"0x0FD9719F.ps.cso", 0x0FD9719Fu, contract::ForwardEnvVerdict::ForwardEnv, true},
    {"0xECBAA364.ps.cso", 0xECBAA364u, contract::ForwardEnvVerdict::ForwardEnv, true},
    {"0x9B6612FF.ps.cso", 0x9B6612FFu, contract::ForwardEnvVerdict::ForwardEnv, true},
    {"0xC2468BF2.ps.cso", 0xC2468BF2u, contract::ForwardEnvVerdict::ForwardEnv, true},
    {"0x2162672F.ps.cso", 0x2162672Fu, contract::ForwardEnvVerdict::ForwardEnv, true},
    {"0xCA3D8596.ps.cso", 0xCA3D8596u, contract::ForwardEnvVerdict::ForwardEnv, false},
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
      }
      CHECK(!error, "sweep directory_iterator: %s", error.message().c_str());
      CHECK(files >= kDumpCount, "sweep files=%zu expected >= %zu", files, kDumpCount);
      CHECK(long_tail_files >= 1u, "sweep long_tail=%zu", long_tail_files);
      std::printf("dump folder sweep: files=%zu long_tail=%zu\n", files, long_tail_files);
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
  std::printf("A74 M1.1 Level Rehash: %zu failure(s), %zu case(s)\n", failures, kCaseCount);
  return failures == 0u ? 0 : 1;
}
