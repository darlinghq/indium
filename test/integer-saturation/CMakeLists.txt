project(indium-test-integer-saturation)

add_executable(indium-test-integer-saturation integer-saturation.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/integer-saturation.h"
	COMMAND xxd -i -n "integer_saturation_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/integer-saturation.metallib" "${CMAKE_CURRENT_BINARY_DIR}/integer-saturation.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/integer-saturation.metallib"
)
target_sources(indium-test-integer-saturation PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/integer-saturation.h")

target_include_directories(indium-test-integer-saturation PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-integer-saturation PRIVATE indium indium_private)
set_target_properties(indium-test-integer-saturation PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME integer-saturation-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/integer-saturation.metallib" "${CMAKE_CURRENT_BINARY_DIR}/integer-saturation.spv")
add_test(NAME integer-saturation-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/integer-saturation.spv")
set_tests_properties(integer-saturation-translate PROPERTIES FIXTURES_SETUP integer-saturation-spirv)
set_tests_properties(integer-saturation-spirv-val PROPERTIES FIXTURES_REQUIRED integer-saturation-spirv)
add_test(NAME integer-saturation COMMAND indium-test-integer-saturation)
