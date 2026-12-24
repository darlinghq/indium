project(indium-test-texture-choice)

add_executable(indium-test-texture-choice texture-choice.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/texture-choice.h"
	COMMAND xxd -i -n "texture_choice_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/texture-choice.metallib" "${CMAKE_CURRENT_BINARY_DIR}/texture-choice.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/texture-choice.metallib"
)
target_sources(indium-test-texture-choice PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/texture-choice.h")

target_include_directories(indium-test-texture-choice PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-texture-choice PRIVATE indium indium_private)
set_target_properties(indium-test-texture-choice PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME texture-choice-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/texture-choice.metallib" "${CMAKE_CURRENT_BINARY_DIR}/texture-choice.spv")
add_test(NAME texture-choice-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/texture-choice.spv")
set_tests_properties(texture-choice-translate PROPERTIES FIXTURES_SETUP texture-choice-spirv)
set_tests_properties(texture-choice-spirv-val PROPERTIES FIXTURES_REQUIRED texture-choice-spirv)
add_test(NAME texture-choice COMMAND indium-test-texture-choice)
