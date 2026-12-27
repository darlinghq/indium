# Copyright (C) 2026 Lubos Dolezel

project(indium-test-stage-io-feature-rewrite)

find_program(SPIRV_AS spirv-as REQUIRED)
find_program(SPIRV_VAL spirv-val REQUIRED)

add_executable(indium-test-stage-io-feature-rewrite stage-io-feature-rewrite.cpp)
foreach(module sample-variable sample-member builtin-member geometry-other)
	string(REPLACE "-" "_" symbol "${module}_spv")
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${module}.spv" "${CMAKE_CURRENT_BINARY_DIR}/${module}.h"
		COMMAND "${SPIRV_AS}" --target-env spv1.5 "${CMAKE_CURRENT_SOURCE_DIR}/${module}.spvasm" -o "${CMAKE_CURRENT_BINARY_DIR}/${module}.spv"
		COMMAND xxd -i -n "${symbol}" "${CMAKE_CURRENT_BINARY_DIR}/${module}.spv" "${CMAKE_CURRENT_BINARY_DIR}/${module}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${module}.spvasm"
	)
	target_sources(indium-test-stage-io-feature-rewrite PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${module}.h")
endforeach()

target_include_directories(indium-test-stage-io-feature-rewrite PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-stage-io-feature-rewrite PRIVATE indium indium_private)
set_target_properties(indium-test-stage-io-feature-rewrite PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

set(variable_output "${CMAKE_CURRENT_BINARY_DIR}/sample-variable-rewritten.spv")
set(member_output "${CMAKE_CURRENT_BINARY_DIR}/sample-member-rewritten.spv")
add_test(NAME stage-io-feature-rewrite COMMAND indium-test-stage-io-feature-rewrite "${variable_output}" "${member_output}")
add_test(NAME stage-io-feature-rewrite-val-variable COMMAND "${SPIRV_VAL}" --target-env vulkan1.2 "${variable_output}")
add_test(NAME stage-io-feature-rewrite-val-member COMMAND "${SPIRV_VAL}" --target-env vulkan1.2 "${member_output}")
set_tests_properties(stage-io-feature-rewrite-val-variable stage-io-feature-rewrite-val-member PROPERTIES DEPENDS stage-io-feature-rewrite)
