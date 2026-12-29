# Copyright (C) 2026 Lubos Dolezel

add_air_function_test(interpolants interpolants.cpp interpolant-3.2.metallib)
target_authored_air(indium-test-interpolants)

find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
foreach(width RANGE 1 4)
	set(quad "${CMAKE_CURRENT_BINARY_DIR}/quad${width}")
	add_custom_command(
		OUTPUT "${quad}.h"
		COMMAND "${GLSLANG_VALIDATOR}" -DWIDTH=${width} -V "${CMAKE_CURRENT_SOURCE_DIR}/quad.vert" -o "${quad}.spv"
		COMMAND xxd -i -n "quad${width}_spv" "${quad}.spv" "${quad}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/quad.vert"
		VERBATIM
	)
	target_sources(indium-test-interpolants PRIVATE "${quad}.h")
endforeach()
