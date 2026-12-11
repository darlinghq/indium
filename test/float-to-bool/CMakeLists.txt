project(indium-test-float-to-bool)

add_executable(indium-test-float-to-bool float-to-bool.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/float-to-bool.h"
	COMMAND xxd -i -n "float_to_bool_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/float-to-bool.metallib" "${CMAKE_CURRENT_BINARY_DIR}/float-to-bool.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/float-to-bool.metallib"
)
target_sources(indium-test-float-to-bool PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/float-to-bool.h")

target_include_directories(indium-test-float-to-bool PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-float-to-bool PRIVATE indium indium_private)
set_target_properties(indium-test-float-to-bool PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# drivers run some invalid SPIR-V without complaint, so the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME float-to-bool-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/float-to-bool.metallib" "${CMAKE_CURRENT_BINARY_DIR}/float-to-bool.spv")
add_test(NAME float-to-bool-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/float-to-bool.spv")
set_tests_properties(float-to-bool-translate PROPERTIES FIXTURES_SETUP float-to-bool-spirv)
set_tests_properties(float-to-bool-spirv-val PROPERTIES FIXTURES_REQUIRED float-to-bool-spirv)
