project(indium-test-int-to-pointer)

add_executable(indium-test-int-to-pointer int-to-pointer.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/int-to-pointer.h"
	COMMAND xxd -i -n "int_to_pointer_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/int-to-pointer.metallib" "${CMAKE_CURRENT_BINARY_DIR}/int-to-pointer.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/int-to-pointer.metallib"
)
target_sources(indium-test-int-to-pointer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/int-to-pointer.h")

target_include_directories(indium-test-int-to-pointer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-int-to-pointer PRIVATE indium indium_private)
set_target_properties(indium-test-int-to-pointer PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME int-to-pointer-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/int-to-pointer.metallib" "${CMAKE_CURRENT_BINARY_DIR}/int-to-pointer.spv")
add_test(NAME int-to-pointer-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/int-to-pointer.spv")
set_tests_properties(int-to-pointer-translate PROPERTIES FIXTURES_SETUP int-to-pointer-spirv)
set_tests_properties(int-to-pointer-spirv-val PROPERTIES FIXTURES_REQUIRED int-to-pointer-spirv)
add_test(NAME int-to-pointer COMMAND indium-test-int-to-pointer)
