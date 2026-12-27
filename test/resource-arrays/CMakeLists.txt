project(indium-test-resource-arrays)

add_executable(indium-test-resource-arrays resource-arrays.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/resource-arrays.h"
	COMMAND xxd -i -n "resource_arrays_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/resource-arrays.metallib" "${CMAKE_CURRENT_BINARY_DIR}/resource-arrays.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resource-arrays.metallib"
)
target_sources(indium-test-resource-arrays PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/resource-arrays.h")

target_include_directories(indium-test-resource-arrays PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-resource-arrays PRIVATE indium indium_private)
set_target_properties(indium-test-resource-arrays PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME resource-arrays COMMAND indium-test-resource-arrays)
