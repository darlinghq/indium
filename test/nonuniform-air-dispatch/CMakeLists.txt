project(indium-test-nonuniform-air-dispatch)

add_executable(indium-test-nonuniform-air-dispatch nonuniform-air-dispatch.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/nonuniform-air-dispatch.h"
	COMMAND xxd -i -n "nonuniform_air_dispatch_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/nonuniform-air-dispatch.metallib" "${CMAKE_CURRENT_BINARY_DIR}/nonuniform-air-dispatch.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/nonuniform-air-dispatch.metallib"
)
target_sources(indium-test-nonuniform-air-dispatch PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/nonuniform-air-dispatch.h")

target_include_directories(indium-test-nonuniform-air-dispatch PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-nonuniform-air-dispatch PRIVATE indium indium_private)
set_target_properties(indium-test-nonuniform-air-dispatch PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# drivers run some invalid SPIR-V without complaint, so the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME nonuniform-air-dispatch-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/nonuniform-air-dispatch.metallib" "${CMAKE_CURRENT_BINARY_DIR}/nonuniform-air-dispatch.spv")
add_test(NAME nonuniform-air-dispatch-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/nonuniform-air-dispatch.spv")
set_tests_properties(nonuniform-air-dispatch-translate PROPERTIES FIXTURES_SETUP nonuniform-air-dispatch-spirv)
set_tests_properties(nonuniform-air-dispatch-spirv-val PROPERTIES FIXTURES_REQUIRED nonuniform-air-dispatch-spirv)

add_test(NAME nonuniform-air-dispatch COMMAND indium-test-nonuniform-air-dispatch)

