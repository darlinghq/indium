project(indium-test-air-framebuffer-fetch)

add_executable(indium-test-air-framebuffer-fetch air-framebuffer-fetch.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/air-framebuffer-fetch.h"
	COMMAND xxd -i -n "air_framebuffer_fetch_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/air-framebuffer-fetch.metallib" "${CMAKE_CURRENT_BINARY_DIR}/air-framebuffer-fetch.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/air-framebuffer-fetch.metallib"
)
target_sources(indium-test-air-framebuffer-fetch PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/air-framebuffer-fetch.h")

target_include_directories(indium-test-air-framebuffer-fetch PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-air-framebuffer-fetch PRIVATE indium indium_private)
set_target_properties(indium-test-air-framebuffer-fetch PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME air-framebuffer-fetch-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/air-framebuffer-fetch.metallib" "${CMAKE_CURRENT_BINARY_DIR}/air-framebuffer-fetch.spv")
add_test(NAME air-framebuffer-fetch-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/air-framebuffer-fetch.spv")
set_tests_properties(air-framebuffer-fetch-translate PROPERTIES FIXTURES_SETUP air-framebuffer-fetch-spirv)
set_tests_properties(air-framebuffer-fetch-spirv-val PROPERTIES FIXTURES_REQUIRED air-framebuffer-fetch-spirv)
add_test(NAME air-framebuffer-fetch COMMAND indium-test-air-framebuffer-fetch)
