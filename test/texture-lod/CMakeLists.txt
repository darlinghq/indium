# Copyright (C) 2026 Lubos Dolezel

add_air_function_test(texture-lod texture-lod.cpp lod-3.2.metallib)
target_link_libraries(indium-test-texture-lod PRIVATE iridium)

find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
find_program(SPIRV_VAL spirv-val REQUIRED)
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/quad.h"
	COMMAND "${GLSLANG_VALIDATOR}" -V "${CMAKE_CURRENT_SOURCE_DIR}/quad.vert" -o "${CMAKE_CURRENT_BINARY_DIR}/quad.spv"
	COMMAND xxd -i -n lod_quad_spv "${CMAKE_CURRENT_BINARY_DIR}/quad.spv" "${CMAKE_CURRENT_BINARY_DIR}/quad.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/quad.vert"
	VERBATIM
)
target_sources(indium-test-texture-lod PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/quad.h")

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sampler-array.h"
	COMMAND "${GLSLANG_VALIDATOR}" --target-env vulkan1.3 -V "${CMAKE_CURRENT_SOURCE_DIR}/sampler-array.frag" -o "${CMAKE_CURRENT_BINARY_DIR}/sampler-array.spv"
	COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/sampler-array.spv"
	COMMAND xxd -i -n lod_sampler_array_spv "${CMAKE_CURRENT_BINARY_DIR}/sampler-array.spv" "${CMAKE_CURRENT_BINARY_DIR}/sampler-array.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/sampler-array.frag"
	VERBATIM
)
target_sources(indium-test-texture-lod PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/sampler-array.h")

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/lod-source.h"
	COMMAND xxd -i -n lod_source_spv "${CMAKE_CURRENT_SOURCE_DIR}/lod-source.spv.bin" "${CMAKE_CURRENT_BINARY_DIR}/lod-source.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/lod-source.spv.bin"
	VERBATIM
)
target_sources(indium-test-texture-lod PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/lod-source.h")
