# Copyright (C) 2027 Lê Đình Quốc Hưng (@bobbyshop-vui)

add_executable(indium-test-large-alignment large-alignment.cpp)
set_target_properties(indium-test-large-alignment PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(indium-test-large-alignment PRIVATE indium indium_private)
target_authored_air(indium-test-large-alignment)

find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME large-alignment COMMAND indium-test-large-alignment "${CMAKE_CURRENT_BINARY_DIR}/large-alignment.spv")
add_test(NAME large-alignment-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/large-alignment.spv")
set_tests_properties(large-alignment PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_SETUP large-alignment-spirv)
set_tests_properties(large-alignment-spirv-val PROPERTIES FIXTURES_REQUIRED large-alignment-spirv)
