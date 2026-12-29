# Copyright (C) 2026 Lubos Dolezel

add_air_function_test(texture-atomics texture-atomics-check.cpp texture-atomics-3.2.metallib texture-atomics64-3.2.metallib)
target_authored_air(indium-test-texture-atomics)

find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME texture-atomic-orders-spirv-val
	COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/texture-orders.spv")
set_tests_properties(texture-atomics PROPERTIES FIXTURES_SETUP texture-atomic-orders)
set_tests_properties(texture-atomic-orders-spirv-val PROPERTIES FIXTURES_REQUIRED texture-atomic-orders)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/operands.h"
	COMMAND xxd -i -n atomic_operands_ir "${CMAKE_CURRENT_SOURCE_DIR}/operands.ll" "${CMAKE_CURRENT_BINARY_DIR}/operands.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/operands.ll"
	VERBATIM
)
target_sources(indium-test-texture-atomics PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/operands.h")
