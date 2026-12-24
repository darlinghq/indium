project(indium-test-simd-vectors)

add_executable(indium-test-simd-vectors simd-vectors.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/simd-vectors.h"
	COMMAND xxd -i -n "simd_vectors_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/simd-vectors.metallib" "${CMAKE_CURRENT_BINARY_DIR}/simd-vectors.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/simd-vectors.metallib"
)
target_sources(indium-test-simd-vectors PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/simd-vectors.h")

target_include_directories(indium-test-simd-vectors PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-simd-vectors PRIVATE indium indium_private)
set_target_properties(indium-test-simd-vectors PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME simd-vectors-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/simd-vectors.metallib" "${CMAKE_CURRENT_BINARY_DIR}/simd-vectors.spv")
add_test(NAME simd-vectors-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/simd-vectors.spv")
set_tests_properties(simd-vectors-translate PROPERTIES FIXTURES_SETUP simd-vectors-spirv)
set_tests_properties(simd-vectors-spirv-val PROPERTIES FIXTURES_REQUIRED simd-vectors-spirv)
add_test(NAME simd-vectors COMMAND indium-test-simd-vectors)
