# Copyright (C) 2026 Lubos Dolezel
project(indium-test-tessellation)

add_executable(indium-test-tessellation tessellation.cpp)
foreach(module tess tess-mslc)
	string(REPLACE "-" "_" symbol "${module}")
	if(module STREQUAL "tess")
		set(extension metallib)
	else()
		set(extension spvbin)
	endif()
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${module}.h"
		COMMAND xxd -i -n "${symbol}" "${CMAKE_CURRENT_SOURCE_DIR}/${module}.${extension}" "${CMAKE_CURRENT_BINARY_DIR}/${module}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${module}.${extension}"
	)
	target_sources(indium-test-tessellation PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${module}.h")
endforeach()

target_include_directories(indium-test-tessellation PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-tessellation PRIVATE indium indium_private)
set_target_properties(indium-test-tessellation PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME tessellation COMMAND indium-test-tessellation)

add_executable(indium-test-tessellation-proof tessellation-proof.cpp)
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/tess-more.h"
	COMMAND xxd -i -n tess_more "${CMAKE_CURRENT_SOURCE_DIR}/tess-more.spvbin" "${CMAKE_CURRENT_BINARY_DIR}/tess-more.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tess-more.spvbin"
)
target_sources(indium-test-tessellation-proof PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/tess-more.h")
target_include_directories(indium-test-tessellation-proof PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-tessellation-proof PRIVATE indium indium_private)
set_target_properties(indium-test-tessellation-proof PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME tessellation-proof COMMAND indium-test-tessellation-proof)
