# Copyright (C) 2026 Lubos Dolezel

project(indium-test-dynamic-libraries)

add_executable(indium-test-dynamic-libraries dynamic-libraries.cpp)

foreach(library dynlib-main dynlib-lib)
	string(REPLACE "-" "_" symbol "${library}_metallib")
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${library}.h"
		COMMAND xxd -i -n "${symbol}" "${CMAKE_CURRENT_SOURCE_DIR}/${library}.metallib" "${CMAKE_CURRENT_BINARY_DIR}/${library}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${library}.metallib"
	)
	target_sources(indium-test-dynamic-libraries PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${library}.h")
endforeach()

target_include_directories(indium-test-dynamic-libraries PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-dynamic-libraries PRIVATE indium indium_private)
set_target_properties(indium-test-dynamic-libraries PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME dynamic-libraries COMMAND indium-test-dynamic-libraries)
