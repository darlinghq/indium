project(indium-test-mslc-argument-reflection)

add_executable(indium-test-mslc-argument-reflection mslc-argument-reflection.cpp)

# shaders.spv is committed rather than built: it is shaders.metal compiled by mslc (https://github.com/darlinghq/mslc)
# in this directory with
#   mslc -o shaders.spv shaders.metal

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders-spv.h"
	COMMAND xxd -i -n "shaders_spv" "${CMAKE_CURRENT_SOURCE_DIR}/shaders.spv" "${CMAKE_CURRENT_BINARY_DIR}/shaders-spv.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders.spv"
)
target_sources(indium-test-mslc-argument-reflection PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/shaders-spv.h")
target_include_directories(indium-test-mslc-argument-reflection PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-mslc-argument-reflection PRIVATE indium indium_private)
set_target_properties(indium-test-mslc-argument-reflection PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME mslc-argument-reflection COMMAND indium-test-mslc-argument-reflection)
