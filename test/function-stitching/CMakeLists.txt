# Copyright (C) 2026 Lubos Dolezel

add_executable(indium-test-function-stitching function-stitching.cpp)
foreach(library stitch-3.0 stitch-3.2 settings)
	string(MAKE_C_IDENTIFIER "${library}" symbol)
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${symbol}.h"
		COMMAND xxd -i -n "${symbol}" "${CMAKE_CURRENT_SOURCE_DIR}/${library}.metallib" "${CMAKE_CURRENT_BINARY_DIR}/${symbol}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${library}.metallib"
	)
	target_sources(indium-test-function-stitching PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${symbol}.h")
endforeach()
target_include_directories(indium-test-function-stitching PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-function-stitching PRIVATE indium)
target_compile_features(indium-test-function-stitching PRIVATE cxx_std_17)
add_test(NAME function-stitching COMMAND indium-test-function-stitching)
