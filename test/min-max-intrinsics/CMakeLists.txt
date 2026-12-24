project(indium-test-min-max-intrinsics)

add_executable(indium-test-min-max-intrinsics min-max-intrinsics.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/min-max-intrinsics.h"
	COMMAND xxd -i -n "min_max_intrinsics_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/min-max-intrinsics.metallib" "${CMAKE_CURRENT_BINARY_DIR}/min-max-intrinsics.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/min-max-intrinsics.metallib"
)
target_sources(indium-test-min-max-intrinsics PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/min-max-intrinsics.h")

target_include_directories(indium-test-min-max-intrinsics PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-min-max-intrinsics PRIVATE indium indium_private)
set_target_properties(indium-test-min-max-intrinsics PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME min-max-intrinsics-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/min-max-intrinsics.metallib" "${CMAKE_CURRENT_BINARY_DIR}/min-max-intrinsics.spv")
add_test(NAME min-max-intrinsics-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/min-max-intrinsics.spv")
set_tests_properties(min-max-intrinsics-translate PROPERTIES FIXTURES_SETUP min-max-intrinsics-spirv)
set_tests_properties(min-max-intrinsics-spirv-val PROPERTIES FIXTURES_REQUIRED min-max-intrinsics-spirv)
add_test(NAME min-max-intrinsics COMMAND indium-test-min-max-intrinsics)
