project(indium-test-one-component-vectors)

add_executable(indium-test-one-component-vectors one-component-vectors.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/one-component-vectors.h"
	COMMAND xxd -i -n "one_component_vectors_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/one-component-vectors.metallib" "${CMAKE_CURRENT_BINARY_DIR}/one-component-vectors.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/one-component-vectors.metallib"
)
target_sources(indium-test-one-component-vectors PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/one-component-vectors.h")

target_include_directories(indium-test-one-component-vectors PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-one-component-vectors PRIVATE indium indium_private)
set_target_properties(indium-test-one-component-vectors PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME one-component-vectors-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/one-component-vectors.metallib" "${CMAKE_CURRENT_BINARY_DIR}/one-component-vectors.spv")
add_test(NAME one-component-vectors-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/one-component-vectors.spv")
set_tests_properties(one-component-vectors-translate PROPERTIES FIXTURES_SETUP one-component-vectors-spirv)
set_tests_properties(one-component-vectors-spirv-val PROPERTIES FIXTURES_REQUIRED one-component-vectors-spirv)
add_test(NAME one-component-vectors COMMAND indium-test-one-component-vectors)
