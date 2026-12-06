add_executable(indium-test-strip-restart strip-restart.cpp)
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/strip-spv.h"
	COMMAND xxd -i -n strip_spv "${CMAKE_CURRENT_SOURCE_DIR}/strip.spv" "${CMAKE_CURRENT_BINARY_DIR}/strip-spv.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/strip.spv"
)
target_sources(indium-test-strip-restart PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/strip-spv.h")
target_include_directories(indium-test-strip-restart PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-strip-restart PRIVATE indium)
set_target_properties(indium-test-strip-restart PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME strip-restart COMMAND indium-test-strip-restart)
set_tests_properties(strip-restart PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
