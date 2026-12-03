# Offline RTGI patcher classifier gate against the DevKit shader dump (not built by default).
add_executable(fh6-rtgi-patcher-test EXCLUDE_FROM_ALL "${ADDON_PATH}/patcher/rtgi_signature_test.cpp")
target_include_directories(fh6-rtgi-patcher-test PRIVATE $<TARGET_PROPERTY:${ADDON},INCLUDE_DIRECTORIES>)
