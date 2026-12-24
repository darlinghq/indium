project(indium-test-texture-level-array)

add_executable(indium-test-texture-level-array texture-level-array.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/texture-level-array.h"
	COMMAND xxd -i -n "texture_level_array_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/texture-level-array.metallib" "${CMAKE_CURRENT_BINARY_DIR}/texture-level-array.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/texture-level-array.metallib"
)
target_sources(indium-test-texture-level-array PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/texture-level-array.h")

target_include_directories(indium-test-texture-level-array PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-texture-level-array PRIVATE indium indium_private)
set_target_properties(indium-test-texture-level-array PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME texture-level-array-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/texture-level-array.metallib" "${CMAKE_CURRENT_BINARY_DIR}/texture-level-array.spv")
add_test(NAME texture-level-array-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/texture-level-array.spv")
set_tests_properties(texture-level-array-translate PROPERTIES FIXTURES_SETUP texture-level-array-spirv)
set_tests_properties(texture-level-array-spirv-val PROPERTIES FIXTURES_REQUIRED texture-level-array-spirv)
add_test(NAME texture-level-array COMMAND indium-test-texture-level-array)
