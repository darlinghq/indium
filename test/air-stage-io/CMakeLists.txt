# Copyright (C) 2026 Lubos Dolezel

project(indium-test-air-stage-io)

add_executable(indium-test-air-stage-io air-stage-io.cpp)

foreach(version 2.3 3.1)
	string(REPLACE "." "_" symbol "stage_io_${version}_metallib")
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/stage-io-${version}.h"
		COMMAND xxd -i -n "${symbol}" "${CMAKE_CURRENT_SOURCE_DIR}/shadersrc/io-${version}.metallib" "${CMAKE_CURRENT_BINARY_DIR}/stage-io-${version}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shadersrc/io-${version}.metallib"
	)
	target_sources(indium-test-air-stage-io PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/stage-io-${version}.h")
endforeach()

target_include_directories(indium-test-air-stage-io PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-air-stage-io PRIVATE indium indium_private)
set_target_properties(indium-test-air-stage-io PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME air-stage-io COMMAND indium-test-air-stage-io)
