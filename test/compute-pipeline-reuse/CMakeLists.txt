project(indium-test-compute-pipeline-reuse)

add_executable(indium-test-compute-pipeline-reuse compute-pipeline-reuse.cpp)

# the kernel of test/basic-compute
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/add.h"
	COMMAND xxd -i -n "compute_add" "${CMAKE_CURRENT_SOURCE_DIR}/../basic-compute/add.metallib" "${CMAKE_CURRENT_BINARY_DIR}/add.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../basic-compute/add.metallib"
)
target_sources(indium-test-compute-pipeline-reuse PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/add.h")
target_include_directories(indium-test-compute-pipeline-reuse PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

target_link_libraries(indium-test-compute-pipeline-reuse PRIVATE
	indium
	indium_private
)

set_target_properties(indium-test-compute-pipeline-reuse
	PROPERTIES
		CXX_STANDARD 17
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
)
