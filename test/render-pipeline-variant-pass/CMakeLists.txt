project(indium-test-render-pipeline-variant-pass)

add_executable(indium-test-render-pipeline-variant-pass render-pipeline-variant-pass.cpp)

# the vertex and fragment shaders of triangle
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/AAPLShaders.h"
	COMMAND xxd -i -n "shader" "${CMAKE_CURRENT_SOURCE_DIR}/../triangle/AAPLShaders.metallib" "${CMAKE_CURRENT_BINARY_DIR}/AAPLShaders.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../triangle/AAPLShaders.metallib"
)
target_sources(indium-test-render-pipeline-variant-pass PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/AAPLShaders.h")
target_include_directories(indium-test-render-pipeline-variant-pass PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-render-pipeline-variant-pass PRIVATE indium_private)
set_target_properties(indium-test-render-pipeline-variant-pass PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
