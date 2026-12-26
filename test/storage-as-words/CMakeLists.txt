project(indium-test-storage-as-words)

add_executable(indium-test-storage-as-words storage-as-words.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/storage-as-words.h"
	COMMAND xxd -i -n "storage_as_words" "${CMAKE_CURRENT_SOURCE_DIR}/storage-as-words.metallib" "${CMAKE_CURRENT_BINARY_DIR}/storage-as-words.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/storage-as-words.metallib"
)
target_sources(indium-test-storage-as-words PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/storage-as-words.h")

target_include_directories(indium-test-storage-as-words PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-storage-as-words PRIVATE indium_kit indium_private)
set_target_properties(indium-test-storage-as-words PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME storage-as-words-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/storage-as-words.metallib" "${CMAKE_CURRENT_BINARY_DIR}/storage-as-words.spv")
add_test(NAME storage-as-words-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/storage-as-words.spv")
set_tests_properties(storage-as-words-translate PROPERTIES FIXTURES_SETUP storage-as-words-spirv)
set_tests_properties(storage-as-words-spirv-val PROPERTIES FIXTURES_REQUIRED storage-as-words-spirv)
add_test(NAME storage-as-words COMMAND indium-test-storage-as-words)
