project(indium-test-null-addresses)

add_executable(indium-test-null-addresses null-addresses.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/null-addresses.h"
	COMMAND xxd -i -n "null_addresses_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/null-addresses.metallib" "${CMAKE_CURRENT_BINARY_DIR}/null-addresses.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/null-addresses.metallib"
)
target_sources(indium-test-null-addresses PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/null-addresses.h")

target_include_directories(indium-test-null-addresses PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-null-addresses PRIVATE indium indium_private)
set_target_properties(indium-test-null-addresses PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME null-addresses-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/null-addresses.metallib" "${CMAKE_CURRENT_BINARY_DIR}/null-addresses.spv")
add_test(NAME null-addresses-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/null-addresses.spv")
set_tests_properties(null-addresses-translate PROPERTIES FIXTURES_SETUP null-addresses-spirv)
set_tests_properties(null-addresses-spirv-val PROPERTIES FIXTURES_REQUIRED null-addresses-spirv)
add_test(NAME null-addresses COMMAND indium-test-null-addresses)
