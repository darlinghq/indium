add_executable(indium-test-silent-device-loss silent-device-loss.cpp)
# the module as a header, see test/command-queue-submission
set(step_module "${CMAKE_CURRENT_SOURCE_DIR}/../hazard-tracking/compute.spv")
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/compute-spv.h"
	COMMAND xxd -i -n "compute_spv" "${step_module}" "${CMAKE_CURRENT_BINARY_DIR}/compute-spv.h"
	DEPENDS "${step_module}"
)
target_sources(indium-test-silent-device-loss PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/compute-spv.h")
target_include_directories(indium-test-silent-device-loss PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-silent-device-loss PRIVATE indium indium_private)
set_target_properties(indium-test-silent-device-loss PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME silent-device-loss COMMAND indium-test-silent-device-loss)
set_tests_properties(silent-device-loss PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
