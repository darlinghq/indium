project(indium-test-nil-depth-stencil-state)

add_executable(indium-test-nil-depth-stencil-state nil-depth-stencil-state.cpp)

# The module of test/render-target-depth-barrier: its coverVertex draws a full-target triangle at depth 0.5 and its
# redFragment writes opaque red.
set(module "${CMAKE_CURRENT_SOURCE_DIR}/../render-target-depth-barrier/graphics.spv")
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/graphics-spv.h"
	COMMAND xxd -i -n graphics_spv "${module}" "${CMAKE_CURRENT_BINARY_DIR}/graphics-spv.h"
	DEPENDS "${module}"
)
target_sources(indium-test-nil-depth-stencil-state PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/graphics-spv.h")

target_include_directories(indium-test-nil-depth-stencil-state PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-nil-depth-stencil-state PRIVATE indium indium_private)
set_target_properties(indium-test-nil-depth-stencil-state PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME nil-depth-stencil-state COMMAND indium-test-nil-depth-stencil-state)
set_tests_properties(nil-depth-stencil-state PROPERTIES TIMEOUT 60)
