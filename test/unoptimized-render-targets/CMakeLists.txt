project(indium-test-unoptimized-render-targets)

add_executable(indium-test-unoptimized-render-targets unoptimized-render-targets.cpp)

# The module is test/fill-mode-depth-clip's (mslc's output for its graphics.metal); modules are committed
# rather than produced by the build, for the reason test/basic-compute-mslc gives.
foreach(module graphics)
	string(REPLACE "-" "_" symbol "${module}")
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${module}-spv.h"
		COMMAND xxd -i -n "${symbol}_spv" "${CMAKE_CURRENT_SOURCE_DIR}/../fill-mode-depth-clip/${module}.spv" "${CMAKE_CURRENT_BINARY_DIR}/${module}-spv.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../fill-mode-depth-clip/${module}.spv"
	)
	target_sources(indium-test-unoptimized-render-targets PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${module}-spv.h")
endforeach()

target_include_directories(indium-test-unoptimized-render-targets PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-unoptimized-render-targets PRIVATE indium indium_private)
set_target_properties(indium-test-unoptimized-render-targets PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME unoptimized-render-targets COMMAND indium-test-unoptimized-render-targets)
set_tests_properties(unoptimized-render-targets PROPERTIES TIMEOUT 60)
