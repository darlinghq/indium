# Copyright (C) 2026 Lubos Dolezel

add_executable(indium-test-mesh-shader-air mesh-shader-air.cpp)
target_link_libraries(indium-test-mesh-shader-air PRIVATE iridium)
target_include_directories(indium-test-mesh-shader-air PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../private-include")
set_target_properties(indium-test-mesh-shader-air PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME mesh-shader-air-translate COMMAND indium-test-mesh-shader-air
	"${CMAKE_CURRENT_SOURCE_DIR}/mesh.metallib" "${CMAKE_CURRENT_SOURCE_DIR}/mesh-extra.metallib"
	"${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(mesh-shader-air-translate PROPERTIES FIXTURES_SETUP mesh-shader-air)
foreach(entry obj meshFromPayload meshOnly meshLines meshPoints extra earlyReturn)
	add_test(NAME mesh-shader-air-${entry}-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3
		"${CMAKE_CURRENT_BINARY_DIR}/${entry}.spv")
	set_tests_properties(mesh-shader-air-${entry}-spirv-val PROPERTIES FIXTURES_REQUIRED mesh-shader-air)
endforeach()
