project(indium-test-program-scope-bindings)

add_executable(indium-test-program-scope-bindings program-scope-bindings.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/program-scope-bindings.h"
	COMMAND xxd -i -n "program_scope_bindings_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/program-scope-bindings.metallib" "${CMAKE_CURRENT_BINARY_DIR}/program-scope-bindings.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/program-scope-bindings.metallib"
)
target_sources(indium-test-program-scope-bindings PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/program-scope-bindings.h")

target_include_directories(indium-test-program-scope-bindings PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-program-scope-bindings PRIVATE indium indium_private)
set_target_properties(indium-test-program-scope-bindings PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME program-scope-bindings-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/program-scope-bindings.metallib" "${CMAKE_CURRENT_BINARY_DIR}/program-scope-bindings.spv")
add_test(NAME program-scope-bindings-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/program-scope-bindings.spv")
set_tests_properties(program-scope-bindings-translate PROPERTIES FIXTURES_SETUP program-scope-bindings-spirv)
set_tests_properties(program-scope-bindings-spirv-val PROPERTIES FIXTURES_REQUIRED program-scope-bindings-spirv)
add_test(NAME program-scope-bindings COMMAND indium-test-program-scope-bindings)
