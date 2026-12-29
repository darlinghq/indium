# Copyright (C) 2026 Lubos Dolezel

add_executable(indium-test-texture-lod-query texture-lod-query.cpp)
target_link_libraries(indium-test-texture-lod-query PRIVATE indium)
target_compile_features(indium-test-texture-lod-query PRIVATE cxx_std_17)
target_include_directories(indium-test-texture-lod-query PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/vertex.h"
	COMMAND "${GLSLANG_VALIDATOR}" -V "${CMAKE_CURRENT_SOURCE_DIR}/fullscreen.vert" -o "${CMAKE_CURRENT_BINARY_DIR}/vertex.spv"
	COMMAND xxd -i -n fullscreen_vertex "${CMAKE_CURRENT_BINARY_DIR}/vertex.spv" "${CMAKE_CURRENT_BINARY_DIR}/vertex.h"
	DEPENDS fullscreen.vert
)
target_sources(indium-test-texture-lod-query PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/vertex.h")
add_test(NAME texture-lod-query COMMAND indium-test-texture-lod-query "${CMAKE_CURRENT_SOURCE_DIR}/lod.metallib")
