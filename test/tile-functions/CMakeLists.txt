# Copyright (C) 2026 Lubos Dolezel
project(indium-test-tile-functions)

add_executable(indium-test-tile-functions tile-functions.cpp)

foreach(input tile.metallib tile-mslc.spv)
	string(REPLACE "." "_" symbol "${input}")
	string(REPLACE "-" "_" symbol "${symbol}")
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${input}.h"
		COMMAND xxd -i -n "${symbol}" "${CMAKE_CURRENT_SOURCE_DIR}/${input}" "${CMAKE_CURRENT_BINARY_DIR}/${input}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${input}"
	)
	target_sources(indium-test-tile-functions PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${input}.h")
endforeach()

target_include_directories(indium-test-tile-functions PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-tile-functions PRIVATE indium indium_private)
set_target_properties(indium-test-tile-functions PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

find_program(SPIRV_VAL spirv-val REQUIRED)
find_program(SPIRV_DIS spirv-dis REQUIRED)
add_test(NAME tile-functions-mslc-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_SOURCE_DIR}/tile-mslc.spv")
add_test(NAME tile-functions COMMAND indium-test-tile-functions)
add_test(NAME tile-functions-air-bounds COMMAND "${CMAKE_COMMAND}"
	-DTRANSLATE=$<TARGET_FILE:mtl2spv> -DVALIDATE=${SPIRV_VAL} -DDISASSEMBLE=${SPIRV_DIS}
	-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/tile.metallib -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/tile-air.spv
	-P "${CMAKE_CURRENT_SOURCE_DIR}/air-bounds.cmake")
