project(indium-test-dual-source-output-clamp)

add_executable(indium-test-dual-source-output-clamp dual-source-output-clamp.cpp)
target_link_libraries(indium-test-dual-source-output-clamp PRIVATE indium indium_private)
set_target_properties(indium-test-dual-source-output-clamp PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME dual-source-output-clamp COMMAND indium-test-dual-source-output-clamp "${SPIRV_VAL}")
