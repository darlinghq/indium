project(indium-test-front-facing)

add_executable(indium-test-front-facing front-facing.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/front-facing.h"
	COMMAND xxd -i -n "front_facing_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/front-facing.metallib" "${CMAKE_CURRENT_BINARY_DIR}/front-facing.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/front-facing.metallib"
)
target_sources(indium-test-front-facing PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/front-facing.h")

target_include_directories(indium-test-front-facing PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-front-facing PRIVATE indium indium_private)
set_target_properties(indium-test-front-facing PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# drivers run some invalid SPIR-V without complaint, so the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME front-facing-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/front-facing.metallib" "${CMAKE_CURRENT_BINARY_DIR}/front-facing.spv")
add_test(NAME front-facing-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/front-facing.spv")
set_tests_properties(front-facing-translate PROPERTIES FIXTURES_SETUP front-facing-spirv)
set_tests_properties(front-facing-spirv-val PROPERTIES FIXTURES_REQUIRED front-facing-spirv)
add_test(NAME front-facing COMMAND indium-test-front-facing)
