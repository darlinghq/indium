project(indium-test-function-constants-gpu)

add_executable(indium-test-function-constants-gpu function-constants-gpu.cpp)

foreach(library function-constants short-function-constants)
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
