project(indium-test-discard-unreachable)

add_executable(indium-test-discard-unreachable discard-unreachable.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/discard-unreachable.h"
	COMMAND xxd -i -n "discard_unreachable_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/discard-unreachable.metallib" "${CMAKE_CURRENT_BINARY_DIR}/discard-unreachable.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/discard-unreachable.metallib"
)
target_sources(indium-test-discard-unreachable PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/discard-unreachable.h")

target_include_directories(indium-test-discard-unreachable PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-discard-unreachable PRIVATE indium indium_private)
set_target_properties(indium-test-discard-unreachable PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# drivers run some unstructured SPIR-V without complaint, so the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME discard-unreachable-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/discard-unreachable.metallib" "${CMAKE_CURRENT_BINARY_DIR}/discard-unreachable.spv")
add_test(NAME discard-unreachable-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/discard-unreachable.spv")
set_tests_properties(discard-unreachable-translate PROPERTIES FIXTURES_SETUP discard-unreachable-spirv)
set_tests_properties(discard-unreachable-spirv-val PROPERTIES FIXTURES_REQUIRED discard-unreachable-spirv)
add_test(NAME discard-unreachable COMMAND indium-test-discard-unreachable)
