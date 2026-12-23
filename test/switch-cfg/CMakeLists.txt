project(indium-test-switch-cfg)

add_executable(indium-test-switch-cfg switch-cfg.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/switch-cfg.h"
	COMMAND xxd -i -n "switch_cfg_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/switch-cfg.metallib" "${CMAKE_CURRENT_BINARY_DIR}/switch-cfg.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/switch-cfg.metallib"
)
target_sources(indium-test-switch-cfg PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/switch-cfg.h")

target_include_directories(indium-test-switch-cfg PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-switch-cfg PRIVATE indium indium_private)
set_target_properties(indium-test-switch-cfg PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# drivers run some invalid SPIR-V without complaint, so the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME switch-cfg-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/switch-cfg.metallib" "${CMAKE_CURRENT_BINARY_DIR}/switch-cfg.spv")
add_test(NAME switch-cfg-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/switch-cfg.spv")
set_tests_properties(switch-cfg-translate PROPERTIES FIXTURES_SETUP switch-cfg-spirv)
set_tests_properties(switch-cfg-spirv-val PROPERTIES FIXTURES_REQUIRED switch-cfg-spirv)
add_test(NAME switch-cfg COMMAND indium-test-switch-cfg)
