project(indium-test-short-textures)

add_executable(indium-test-short-textures short-textures.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/short-textures.h"
	COMMAND xxd -i -n "short_textures_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/short-textures.metallib" "${CMAKE_CURRENT_BINARY_DIR}/short-textures.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/short-textures.metallib"
)
target_sources(indium-test-short-textures PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/short-textures.h")

target_include_directories(indium-test-short-textures PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-short-textures PRIVATE indium indium_private)
set_target_properties(indium-test-short-textures PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME short-textures-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/short-textures.metallib" "${CMAKE_CURRENT_BINARY_DIR}/short-textures.spv")
add_test(NAME short-textures-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/short-textures.spv")
set_tests_properties(short-textures-translate PROPERTIES FIXTURES_SETUP short-textures-spirv)
set_tests_properties(short-textures-spirv-val PROPERTIES FIXTURES_REQUIRED short-textures-spirv)
add_test(NAME short-textures COMMAND indium-test-short-textures)
