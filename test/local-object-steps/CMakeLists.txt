project(indium-test-local-object-steps)

add_executable(indium-test-local-object-steps local-object-steps.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/local-object-steps.h"
	COMMAND xxd -i -n "local_object_steps_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/local-object-steps.metallib" "${CMAKE_CURRENT_BINARY_DIR}/local-object-steps.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/local-object-steps.metallib"
)
target_sources(indium-test-local-object-steps PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/local-object-steps.h")

target_include_directories(indium-test-local-object-steps PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-local-object-steps PRIVATE indium indium_private)
set_target_properties(indium-test-local-object-steps PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME local-object-steps-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/local-object-steps.metallib" "${CMAKE_CURRENT_BINARY_DIR}/local-object-steps.spv")
add_test(NAME local-object-steps-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/local-object-steps.spv")
set_tests_properties(local-object-steps-translate PROPERTIES FIXTURES_SETUP local-object-steps-spirv)
set_tests_properties(local-object-steps-spirv-val PROPERTIES FIXTURES_REQUIRED local-object-steps-spirv)
add_test(NAME local-object-steps COMMAND indium-test-local-object-steps)
