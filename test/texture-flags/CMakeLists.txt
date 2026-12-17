add_executable(indium-test-texture-flags texture-flags.cpp)

# the module is committed (see README.md), so that the test does not depend on what mslc emits today
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/texture-flags-spv.h"
	COMMAND xxd -i -n "texture_flags_spv" "${CMAKE_CURRENT_SOURCE_DIR}/texture-flags.spv" "${CMAKE_CURRENT_BINARY_DIR}/texture-flags-spv.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/texture-flags.spv"
)
target_sources(indium-test-texture-flags PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/texture-flags-spv.h")
target_include_directories(indium-test-texture-flags PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-texture-flags PRIVATE indium indium_private)
set_target_properties(indium-test-texture-flags PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
