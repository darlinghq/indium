project(indium-test-sample-operands)

add_executable(indium-test-sample-operands sample-operands.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sample-operands.h"
	COMMAND xxd -i -n "sample_operands_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/sample-operands.metallib" "${CMAKE_CURRENT_BINARY_DIR}/sample-operands.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/sample-operands.metallib"
)
target_sources(indium-test-sample-operands PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/sample-operands.h")

target_include_directories(indium-test-sample-operands PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-sample-operands PRIVATE indium indium_private)
set_target_properties(indium-test-sample-operands PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME sample-operands-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/sample-operands.metallib" "${CMAKE_CURRENT_BINARY_DIR}/sample-operands.spv")
add_test(NAME sample-operands-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/sample-operands.spv")
set_tests_properties(sample-operands-translate PROPERTIES FIXTURES_SETUP sample-operands-spirv)
set_tests_properties(sample-operands-spirv-val PROPERTIES FIXTURES_REQUIRED sample-operands-spirv)
add_test(NAME sample-operands COMMAND indium-test-sample-operands)
