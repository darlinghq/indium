project(indium-test-srgb-shader-write)

add_executable(indium-test-srgb-shader-write srgb-shader-write.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/srgb-shader-write.h"
	COMMAND xxd -i -n "srgb_shader_write_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/srgb-shader-write.metallib" "${CMAKE_CURRENT_BINARY_DIR}/srgb-shader-write.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/srgb-shader-write.metallib"
)
target_sources(indium-test-srgb-shader-write PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/srgb-shader-write.h")

target_include_directories(indium-test-srgb-shader-write PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-srgb-shader-write PRIVATE indium indium_private)
set_target_properties(indium-test-srgb-shader-write PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME srgb-shader-write COMMAND indium-test-srgb-shader-write)
