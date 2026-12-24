project(indium-test-visible-functions)

add_executable(indium-test-visible-functions visible-functions.cpp)

foreach(library visible-functions other)
	string(REPLACE "-" "_" symbol "${library}_metallib")
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${library}.h"
		COMMAND xxd -i -n "${symbol}" "${CMAKE_CURRENT_SOURCE_DIR}/${library}.metallib" "${CMAKE_CURRENT_BINARY_DIR}/${library}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${library}.metallib"
	)
	target_sources(indium-test-visible-functions PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${library}.h")
endforeach()

target_include_directories(indium-test-visible-functions PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-visible-functions PRIVATE indium indium_private)
set_target_properties(indium-test-visible-functions PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation of the library is validated too, which needs no device; the other library has no entry function,
# so its module has no entry point to validate
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME visible-functions-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/visible-functions.metallib" "${CMAKE_CURRENT_BINARY_DIR}/visible-functions.spv")
add_test(NAME visible-functions-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/visible-functions.spv")
set_tests_properties(visible-functions-translate PROPERTIES FIXTURES_SETUP visible-functions-spirv)
set_tests_properties(visible-functions-spirv-val PROPERTIES FIXTURES_REQUIRED visible-functions-spirv)
add_test(NAME visible-functions-other-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/other.metallib" "${CMAKE_CURRENT_BINARY_DIR}/other.spv")
add_test(NAME visible-functions COMMAND indium-test-visible-functions)
