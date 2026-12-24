project(indium-test-undefined-weak-functions)

add_executable(indium-test-undefined-weak-functions undefined-weak-functions.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/undefined-weak-functions.h"
	COMMAND xxd -i -n "undefined_weak_functions_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/undefined-weak-functions.metallib" "${CMAKE_CURRENT_BINARY_DIR}/undefined-weak-functions.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/undefined-weak-functions.metallib"
)
target_sources(indium-test-undefined-weak-functions PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/undefined-weak-functions.h")

target_include_directories(indium-test-undefined-weak-functions PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-undefined-weak-functions PRIVATE indium indium_private)
set_target_properties(indium-test-undefined-weak-functions PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME undefined-weak-functions-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/undefined-weak-functions.metallib" "${CMAKE_CURRENT_BINARY_DIR}/undefined-weak-functions.spv")
add_test(NAME undefined-weak-functions-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/undefined-weak-functions.spv")
set_tests_properties(undefined-weak-functions-translate PROPERTIES FIXTURES_SETUP undefined-weak-functions-spirv)
set_tests_properties(undefined-weak-functions-spirv-val PROPERTIES FIXTURES_REQUIRED undefined-weak-functions-spirv)
add_test(NAME undefined-weak-functions COMMAND indium-test-undefined-weak-functions)
# a call that does not test the function's address first is refused, with the reason
add_test(NAME undefined-weak-functions-refused COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/refused/unguarded-call.metallib" "${CMAKE_CURRENT_BINARY_DIR}/unguarded-call.spv")
set_tests_properties(undefined-weak-functions-refused PROPERTIES PASS_REGULAR_EXPRESSION "without testing that it is defined")
