# Copyright (C) 2026 Lubos Dolezel
project(indium-test-argument-buffer-air-reflection)

add_executable(indium-test-argument-buffer-air-reflection argument-buffer-air-reflection.cpp)
foreach(fixture IN ITEMS argbuf-3.0.metallib argbuf-3.2.metallib argbuf-partial.metallib)
	string(MAKE_C_IDENTIFIER "${fixture}" identifier)
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${identifier}.h"
		COMMAND xxd -i -n "${identifier}" "${CMAKE_CURRENT_SOURCE_DIR}/${fixture}" "${CMAKE_CURRENT_BINARY_DIR}/${identifier}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${fixture}"
	)
	target_sources(indium-test-argument-buffer-air-reflection PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${identifier}.h")
endforeach()
target_include_directories(indium-test-argument-buffer-air-reflection PRIVATE
	"${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../argument-encoder")
target_link_libraries(indium-test-argument-buffer-air-reflection PRIVATE indium indium_private)
set_target_properties(indium-test-argument-buffer-air-reflection PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME argument-buffer-air-reflection COMMAND indium-test-argument-buffer-air-reflection)

add_test(NAME argument-buffer-air-3.0-translate COMMAND mtl2spv
	"${CMAKE_CURRENT_SOURCE_DIR}/argbuf-3.0.metallib" "${CMAKE_CURRENT_BINARY_DIR}/argbuf-3.0.spv")
add_test(NAME argument-buffer-air-3.0-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3
	"${CMAKE_CURRENT_BINARY_DIR}/argbuf-3.0.spv")
set_tests_properties(argument-buffer-air-3.0-translate PROPERTIES FIXTURES_SETUP argument-buffer-air-3.0)
set_tests_properties(argument-buffer-air-3.0-spirv-val PROPERTIES FIXTURES_REQUIRED argument-buffer-air-3.0)

add_test(NAME argument-buffer-air-3.2-translate COMMAND mtl2spv
	"${CMAKE_CURRENT_SOURCE_DIR}/argbuf-3.2.metallib" "${CMAKE_CURRENT_BINARY_DIR}/argbuf-3.2.spv")
add_test(NAME argument-buffer-air-3.2-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3
	"${CMAKE_CURRENT_BINARY_DIR}/argbuf-3.2.spv")
set_tests_properties(argument-buffer-air-3.2-translate PROPERTIES FIXTURES_SETUP argument-buffer-air-3.2)
set_tests_properties(argument-buffer-air-3.2-spirv-val PROPERTIES FIXTURES_REQUIRED argument-buffer-air-3.2)
