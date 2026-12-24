project(indium-test-function-constants-gpu)

add_executable(indium-test-function-constants-gpu function-constants-gpu.cpp)

foreach(library function-constants short-function-constants vector-function-constants)
	string(REPLACE "-" "_" symbol "${library}_metallib")
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${library}.h"
		COMMAND xxd -i -n "${symbol}" "${CMAKE_CURRENT_SOURCE_DIR}/${library}.metallib" "${CMAKE_CURRENT_BINARY_DIR}/${library}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${library}.metallib"
	)
	target_sources(indium-test-function-constants-gpu PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${library}.h")
endforeach()

target_include_directories(indium-test-function-constants-gpu PRIVATE
	"${CMAKE_CURRENT_BINARY_DIR}"
)

target_link_libraries(indium-test-function-constants-gpu PRIVATE
	indium_kit
	indium_private
)

set_target_properties(indium-test-function-constants-gpu
	PROPERTIES
		CXX_STANDARD 17
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
)

# prints SKIP and passes without a Vulkan device
add_test(NAME function-constants-gpu COMMAND indium-test-function-constants-gpu)

# the translation of the vector constants is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME vector-function-constants-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/vector-function-constants.metallib" "${CMAKE_CURRENT_BINARY_DIR}/vector-function-constants.spv")
add_test(NAME vector-function-constants-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/vector-function-constants.spv")
set_tests_properties(vector-function-constants-translate PROPERTIES FIXTURES_SETUP vector-function-constants-spirv)
set_tests_properties(vector-function-constants-spirv-val PROPERTIES FIXTURES_REQUIRED vector-function-constants-spirv)
