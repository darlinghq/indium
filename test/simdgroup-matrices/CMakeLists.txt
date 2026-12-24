project(indium-test-simdgroup-matrices)

add_executable(indium-test-simdgroup-matrices simdgroup-matrices.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/simdgroup-matrices.h"
	COMMAND xxd -i -n "simdgroup_matrices_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/simdgroup-matrices.metallib" "${CMAKE_CURRENT_BINARY_DIR}/simdgroup-matrices.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/simdgroup-matrices.metallib"
)
target_sources(indium-test-simdgroup-matrices PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/simdgroup-matrices.h")

target_include_directories(indium-test-simdgroup-matrices PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-simdgroup-matrices PRIVATE indium indium_private)
set_target_properties(indium-test-simdgroup-matrices PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME simdgroup-matrices-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/simdgroup-matrices.metallib" "${CMAKE_CURRENT_BINARY_DIR}/simdgroup-matrices.spv")
add_test(NAME simdgroup-matrices-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/simdgroup-matrices.spv")
set_tests_properties(simdgroup-matrices-translate PROPERTIES FIXTURES_SETUP simdgroup-matrices-spirv)
set_tests_properties(simdgroup-matrices-spirv-val PROPERTIES FIXTURES_REQUIRED simdgroup-matrices-spirv)
add_test(NAME simdgroup-matrices COMMAND indium-test-simdgroup-matrices)
