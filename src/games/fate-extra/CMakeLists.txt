if(NOT FATE_EXTRA_TRACY_DIR)
  return()
endif()

add_library(fate-extra-tracy MODULE EXCLUDE_FROM_ALL
  "${CMAKE_CURRENT_SOURCE_DIR}/addon.cpp"
  "${FATE_EXTRA_TRACY_DIR}/public/TracyClient.cpp"
)
target_compile_definitions(fate-extra-tracy PRIVATE
  FATE_EXTRA_TRACY
  TRACY_ENABLE
  TRACY_ON_DEMAND
  TRACY_MANUAL_LIFETIME
)
target_include_directories(fate-extra-tracy SYSTEM PUBLIC
  "${CMAKE_SOURCE_DIR}/external/Detours/include"
  "${CMAKE_SOURCE_DIR}/external/minhook/include"
  "${CMAKE_SOURCE_DIR}/external/json/include"
  "${CMAKE_SOURCE_DIR}/external/frozen/include"
  "${CMAKE_SOURCE_DIR}/external/gtl/include"
  "${CMAKE_SOURCE_DIR}/external/Streamline/include"
  "${CMAKE_SOURCE_DIR}/external/DLSS/include"
  "${CMAKE_SOURCE_DIR}/external/reshade"
)
target_include_directories(fate-extra-tracy PRIVATE
  "${CMAKE_BINARY_DIR}/fate-extra.include"
)
target_include_directories(fate-extra-tracy SYSTEM PRIVATE
  "${FATE_EXTRA_TRACY_DIR}/public"
)
target_link_libraries(fate-extra-tracy PRIVATE detours minhook)
add_dependencies(fate-extra-tracy detours fate-extra-shaders)
set_target_properties(fate-extra-tracy PROPERTIES
  PREFIX "renodx-"
  SUFFIX "${TARGET_SUFFIX}"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)
target_compile_options(fate-extra-tracy PRIVATE
  "$<$<CONFIG:Release>:/Zi>"
)
target_link_options(fate-extra-tracy PRIVATE
  "$<$<CONFIG:Release>:/DEBUG>"
  "$<$<CONFIG:Release>:/OPT:REF>"
  "$<$<CONFIG:Release>:/OPT:ICF>"
)
