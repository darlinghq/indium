project(indium-test-unbound-buffers)

add_executable(indium-test-unbound-buffers unbound-buffers.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/unbound-buffers.h"
	COMMAND xxd -i -n "unbound_buffers_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/unbound-buffers.metallib" "${CMAKE_CURRENT_BINARY_DIR}/unbound-buffers.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/unbound-buffers.metallib"
)
target_sources(indium-test-unbound-buffers PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/unbound-buffers.h")

target_include_directories(indium-test-unbound-buffers PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-unbound-buffers PRIVATE indium indium_private)
set_target_properties(indium-test-unbound-buffers PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME unbound-buffers COMMAND indium-test-unbound-buffers)
