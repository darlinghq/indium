project(indium-test-air-threadgroup-arguments)

add_executable(indium-test-air-threadgroup-arguments air-threadgroup-arguments.cpp)

# The library is committed rather than produced by the build; README.md has the command.
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/air-threadgroup-arguments.h"
	COMMAND xxd -i -n "air_threadgroup_arguments_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/air-threadgroup-arguments.metallib" "${CMAKE_CURRENT_BINARY_DIR}/air-threadgroup-arguments.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/air-threadgroup-arguments.metallib"
)
target_sources(indium-test-air-threadgroup-arguments PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/air-threadgroup-arguments.h")

target_include_directories(indium-test-air-threadgroup-arguments PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-air-threadgroup-arguments PRIVATE indium indium_private)
set_target_properties(indium-test-air-threadgroup-arguments PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME air-threadgroup-arguments-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/air-threadgroup-arguments.metallib" "${CMAKE_CURRENT_BINARY_DIR}/air-threadgroup-arguments.spv")
add_test(NAME air-threadgroup-arguments-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/air-threadgroup-arguments.spv")
set_tests_properties(air-threadgroup-arguments-translate PROPERTIES FIXTURES_SETUP air-threadgroup-arguments-spirv)
set_tests_properties(air-threadgroup-arguments-spirv-val PROPERTIES FIXTURES_REQUIRED air-threadgroup-arguments-spirv)
add_test(NAME air-threadgroup-arguments COMMAND indium-test-air-threadgroup-arguments)
