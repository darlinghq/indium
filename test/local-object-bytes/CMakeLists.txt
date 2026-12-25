project(indium-test-local-object-bytes)

add_executable(indium-test-local-object-bytes local-object-bytes.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/local-object-bytes.h"
	COMMAND xxd -i -n "local_object_bytes_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/local-object-bytes.metallib" "${CMAKE_CURRENT_BINARY_DIR}/local-object-bytes.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/local-object-bytes.metallib"
)
target_sources(indium-test-local-object-bytes PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/local-object-bytes.h")

target_include_directories(indium-test-local-object-bytes PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-local-object-bytes PRIVATE indium indium_private)
set_target_properties(indium-test-local-object-bytes PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME local-object-bytes-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/local-object-bytes.metallib" "${CMAKE_CURRENT_BINARY_DIR}/local-object-bytes.spv")
add_test(NAME local-object-bytes-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/local-object-bytes.spv")
set_tests_properties(local-object-bytes-translate PROPERTIES FIXTURES_SETUP local-object-bytes-spirv)
set_tests_properties(local-object-bytes-spirv-val PROPERTIES FIXTURES_REQUIRED local-object-bytes-spirv)
add_test(NAME local-object-bytes COMMAND indium-test-local-object-bytes)
