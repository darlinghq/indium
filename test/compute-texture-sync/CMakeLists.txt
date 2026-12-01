project(indium-test-compute-texture-sync)

add_executable(indium-test-compute-texture-sync compute-texture-sync.cpp)

# the write_2d kernel of the texture-write test
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/texture-write.h"
	COMMAND xxd -i -n "texture_write_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/../texture-write/texture-write.metallib" "${CMAKE_CURRENT_BINARY_DIR}/texture-write.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../texture-write/texture-write.metallib"
)
target_sources(indium-test-compute-texture-sync PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/texture-write.h")

target_include_directories(indium-test-compute-texture-sync PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-compute-texture-sync PRIVATE indium indium_private)
set_target_properties(indium-test-compute-texture-sync PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
