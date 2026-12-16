set(FALCOM_RTXDI_ROOT "${ADDON_PATH}/world/rtxdi/vendor/rtxdi")
add_library(falcom-rtxdi-sdk STATIC
  "${FALCOM_RTXDI_ROOT}/Source/ReSTIRDI.cpp"
  "${FALCOM_RTXDI_ROOT}/Source/ReSTIRPT.cpp"
  "${FALCOM_RTXDI_ROOT}/Source/RtxdiUtils.cpp")
target_include_directories(falcom-rtxdi-sdk SYSTEM PUBLIC "${FALCOM_RTXDI_ROOT}/Include")
target_link_libraries(${ADDON} PRIVATE falcom-rtxdi-sdk)
set_property(TARGET ${ADDON} PROPERTY RENODX_DXC_INCLUDE_DIRS "${FALCOM_RTXDI_ROOT}/Include")
add_executable(falcom-rtxdi-contract EXCLUDE_FROM_ALL "${ADDON_PATH}/world/rtxdi/tests/rtxdi_contract.cpp")
target_include_directories(falcom-rtxdi-contract PRIVATE $<TARGET_PROPERTY:${ADDON},INCLUDE_DIRECTORIES>)
target_link_libraries(falcom-rtxdi-contract PRIVATE falcom-rtxdi-sdk)
add_executable(falcom-rtxdi-bridge EXCLUDE_FROM_ALL
  "${ADDON_PATH}/world/rtxdi/tests/rtxdi_bridge.cpp"
  "${ADDON_PATH}/world/rtxdi/tests/rtxdi_dxr_bridge.cpp")
target_link_libraries(falcom-rtxdi-bridge PRIVATE d3d11 d3d12 dxgi falcom-rtxdi-sdk)
target_include_directories(falcom-rtxdi-bridge PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed")
target_include_directories(falcom-rtxdi-bridge PRIVATE $<TARGET_PROPERTY:${ADDON},INCLUDE_DIRECTORIES>)
target_sources(falcom-rtxdi-bridge PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_rtxdi_pack_inputs.h"
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_rtxdi_pack_records.h"
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_rtxdi_unpack_records.h"
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/rtxdi_surface_contract.h")
target_sources(falcom-rtxdi-bridge PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_rtxdi_classify_lights.h"
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_light_table.h"
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/rtxdi_raw_guard_contract.h")
target_sources(falcom-rtxdi-bridge PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_regir_register.h"
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_regir_weights.h"
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_regir_build.h"
  "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_regir_selection_contract.h")

# A74 M1.1 offline DXBC gate: HLSL fixtures plus the real DevKit dumps, Levels None and Rehash.
add_executable(falcom-dxbc-patch-test EXCLUDE_FROM_ALL
  "${ADDON_PATH}/world/contract/tests/dxbc_patch_test.cpp")
target_include_directories(falcom-dxbc-patch-test PRIVATE $<TARGET_PROPERTY:${ADDON},INCLUDE_DIRECTORIES>)
target_link_libraries(falcom-dxbc-patch-test PRIVATE d3d11 d3dcompiler dxgi)
target_compile_definitions(falcom-dxbc-patch-test PRIVATE
  FALCOM_BYTECODE_DIR="${CMAKE_SOURCE_DIR}/.falcom-dev/bytecode/")
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag("/fsanitize=address" FALCOM_DXBC_TEST_ASAN)
if(FALCOM_DXBC_TEST_ASAN)
  target_compile_options(falcom-dxbc-patch-test PRIVATE $<$<CONFIG:Debug>:/fsanitize=address>)
  target_link_options(falcom-dxbc-patch-test PRIVATE $<$<CONFIG:Debug>:/fsanitize=address>)
else()
  target_compile_options(falcom-dxbc-patch-test PRIVATE $<$<CONFIG:Debug>:/RTC1>)
endif()

option(FALCOM_NRD_ENABLED "Enable the private NRD path in falcomengine-plus" ON)
set(FALCOM_NRD_SDK_ROOT "" CACHE PATH "Optional NRD 4.17.1 SDK root for the private D3D12 adapter harness")
if(NOT FALCOM_NRD_SDK_ROOT AND EXISTS "${CMAKE_BINARY_DIR}/nrd-sdk/include/NRD.h")
  set(FALCOM_NRD_SDK_ROOT "${CMAKE_BINARY_DIR}/nrd-sdk" CACHE PATH "Optional NRD 4.17.1 SDK root for the private D3D12 adapter harness" FORCE)
endif()
if(FALCOM_NRD_ENABLED AND NOT FALCOM_NRD_SDK_ROOT)
  message(WARNING "NRD SDK not found (set FALCOM_NRD_SDK_ROOT or place it in ${CMAKE_BINARY_DIR}/nrd-sdk); building falcomengine-plus without NRD")
  set(FALCOM_NRD_ENABLED OFF CACHE BOOL "Enable the private NRD path in falcomengine-plus" FORCE)
endif()
if(FALCOM_NRD_SDK_ROOT)
  if(NOT EXISTS "${FALCOM_NRD_SDK_ROOT}/include/NRD.h"
      OR NOT EXISTS "${FALCOM_NRD_SDK_ROOT}/lib/Debug/NRD.lib"
      OR NOT EXISTS "${FALCOM_NRD_SDK_ROOT}/lib/Release/NRD.lib"
      OR NOT EXISTS "${FALCOM_NRD_SDK_ROOT}/lib/Debug/ShaderMakeBlob.lib"
      OR NOT EXISTS "${FALCOM_NRD_SDK_ROOT}/lib/Release/ShaderMakeBlob.lib")
    message(FATAL_ERROR "FALCOM_NRD_SDK_ROOT must contain include/NRD.h and Debug/Release NRD and ShaderMakeBlob static libraries")
  endif()

  add_library(falcom-nrd-shadermakeblob STATIC IMPORTED GLOBAL)
  set_target_properties(falcom-nrd-shadermakeblob PROPERTIES
    IMPORTED_CONFIGURATIONS "DEBUG;RELEASE;RELWITHDEBINFO;MINSIZEREL"
    IMPORTED_LOCATION_DEBUG "${FALCOM_NRD_SDK_ROOT}/lib/Debug/ShaderMakeBlob.lib"
    IMPORTED_LOCATION_RELEASE "${FALCOM_NRD_SDK_ROOT}/lib/Release/ShaderMakeBlob.lib"
    IMPORTED_LOCATION_RELWITHDEBINFO "${FALCOM_NRD_SDK_ROOT}/lib/Release/ShaderMakeBlob.lib"
    IMPORTED_LOCATION_MINSIZEREL "${FALCOM_NRD_SDK_ROOT}/lib/Release/ShaderMakeBlob.lib")
  add_library(falcom-nrd-sdk STATIC IMPORTED GLOBAL)
  set_target_properties(falcom-nrd-sdk PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${FALCOM_NRD_SDK_ROOT}/include"
    INTERFACE_LINK_LIBRARIES falcom-nrd-shadermakeblob
    IMPORTED_CONFIGURATIONS "DEBUG;RELEASE;RELWITHDEBINFO;MINSIZEREL"
    IMPORTED_LOCATION_DEBUG "${FALCOM_NRD_SDK_ROOT}/lib/Debug/NRD.lib"
    IMPORTED_LOCATION_RELEASE "${FALCOM_NRD_SDK_ROOT}/lib/Release/NRD.lib"
    IMPORTED_LOCATION_RELWITHDEBINFO "${FALCOM_NRD_SDK_ROOT}/lib/Release/NRD.lib"
    IMPORTED_LOCATION_MINSIZEREL "${FALCOM_NRD_SDK_ROOT}/lib/Release/NRD.lib")

  add_executable(falcom-nrd-bridge EXCLUDE_FROM_ALL "${ADDON_PATH}/world/rt12/tests/nrd_d3d12_bridge.cpp")
  target_link_libraries(falcom-nrd-bridge PRIVATE d3d12 dxgi falcom-nrd-sdk)
  target_include_directories(falcom-nrd-bridge PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed")
  target_include_directories(falcom-nrd-bridge PRIVATE $<TARGET_PROPERTY:${ADDON},INCLUDE_DIRECTORIES>)
  target_sources(falcom-nrd-bridge PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_rtxdi_nrd_probe.h"
    "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_rtxdi_nrd_prep.h"
    "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_rtxdi_nrd_publish.h"
    "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/world_rtxdi_debug_distance.h")
  if(FALCOM_NRD_ENABLED)
    target_link_libraries(${ADDON} PRIVATE d3d12 falcom-nrd-sdk)
    target_compile_definitions(${ADDON} PRIVATE FALCOM_NRD_ENABLED=1)
  endif()
endif()

# Lighting shader specialization (M3a): bundle the lighting HLSL graph into a runtime source header while keeping #if OPT_FEAT_* intact.
set(FALCOM_OPT_LIGHTING_SOURCE "${ADDON_PATH}/games/kai/lighting/lighting_0x430ED091.ps_5_0.hlsl")
set(FALCOM_OPT_LIGHTING_HEADER "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed/opt_0x430ED091_src.h")
file(GLOB_RECURSE FALCOM_OPT_LIGHTING_DEPS CONFIGURE_DEPENDS
  "${ADDON_PATH}/customshaders/*.hlsli"
  "${ADDON_PATH}/customshaders/*.hlsl"
  "${ADDON_PATH}/reference/*.hlsl"
  "${ADDON_PATH}/include/*.hlsli"
  "${CMAKE_SOURCE_DIR}/src/shaders/*.hlsl")
list(APPEND FALCOM_OPT_LIGHTING_DEPS
  "${FALCOM_OPT_LIGHTING_SOURCE}"
  "${ADDON_PATH}/shared.h"
  "${ADDON_PATH}/cmake/bundle_hlsl.cmake")
add_custom_command(
  OUTPUT "${FALCOM_OPT_LIGHTING_HEADER}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/${ADDON}.include/embed"
  COMMAND "${CMAKE_COMMAND}" -D "SOURCE=${FALCOM_OPT_LIGHTING_SOURCE}" -D "OUTPUT=${FALCOM_OPT_LIGHTING_HEADER}" -P "${ADDON_PATH}/cmake/bundle_hlsl.cmake"
  DEPENDS ${FALCOM_OPT_LIGHTING_DEPS}
  COMMENT "Bundling lighting shader source for specialization"
  VERBATIM)
add_custom_target(${ADDON}-opt-lighting-src DEPENDS "${FALCOM_OPT_LIGHTING_HEADER}")
add_dependencies(${ADDON} ${ADDON}-opt-lighting-src)

# Frame generation (M4b): the Streamline runtime loader checks sl.interposer.dll's Authenticode signature before
# loading it (framegen/framegen_runtime.hpp VerifySignedBy: WinVerifyTrust/WTHelper* from wintrust, CertGetNameStringW
# from crypt32).
target_link_libraries(${ADDON} PRIVATE wintrust crypt32)

# Frame generation M1 probe: presentation layouts, device isolation and runtime loading, with no ReShade and no game.
# Its vendored Streamline/FidelityFX headers are reached only through quoted relative includes.
add_executable(falcom-fg-present-probe EXCLUDE_FROM_ALL "${ADDON_PATH}/framegen/tests/fg_present_probe.cpp")
target_link_libraries(falcom-fg-present-probe PRIVATE d3d11 d3d12 dxgi wintrust crypt32)
