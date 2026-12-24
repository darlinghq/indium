project(indium-test-argument-buffers)

add_executable(indium-test-argument-buffers argument-buffers.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/argument-buffers.h"
	COMMAND xxd -i -n "argument_buffers_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/argument-buffers.metallib" "${CMAKE_CURRENT_BINARY_DIR}/argument-buffers.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/argument-buffers.metallib"
)
target_sources(indium-test-argument-buffers PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/argument-buffers.h")

target_include_directories(indium-test-argument-buffers PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-argument-buffers PRIVATE indium indium_private)
set_target_properties(indium-test-argument-buffers PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME argument-buffers-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/argument-buffers.metallib" "${CMAKE_CURRENT_BINARY_DIR}/argument-buffers.spv")
add_test(NAME argument-buffers-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/argument-buffers.spv")
set_tests_properties(argument-buffers-translate PROPERTIES FIXTURES_SETUP argument-buffers-spirv)
set_tests_properties(argument-buffers-spirv-val PROPERTIES FIXTURES_REQUIRED argument-buffers-spirv)
add_test(NAME argument-buffers COMMAND indium-test-argument-buffers)
