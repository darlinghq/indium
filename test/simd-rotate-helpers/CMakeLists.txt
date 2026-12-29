# Copyright (C) 2026 Lubos Dolezel

add_air_function_test(simd-rotate simd-rotate.cpp ../quad-functions/quad-arith-3.2.metallib simd_shuffle_rotate_up.metallib simd_shuffle_rotate_down.metallib ../quad-functions/quad-votes-3.2.metallib)

target_authored_air(indium-test-simd-rotate)

add_executable(indium-test-shader-features shader-features.cpp)
target_sources(indium-test-shader-features PRIVATE
	"${CMAKE_CURRENT_BINARY_DIR}/quad-arith.h" "${CMAKE_CURRENT_BINARY_DIR}/quad-votes.h")
target_include_directories(indium-test-shader-features PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-shader-features PRIVATE indium indium_private)
set_target_properties(indium-test-shader-features PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_authored_air(indium-test-shader-features)
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/interpolant.h"
	COMMAND xxd -i -n interpolant_metallib "${CMAKE_CURRENT_SOURCE_DIR}/../interpolants/interpolant-3.2.metallib" "${CMAKE_CURRENT_BINARY_DIR}/interpolant.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../interpolants/interpolant-3.2.metallib"
	VERBATIM
)
target_sources(indium-test-shader-features PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/interpolant.h")
add_test(NAME shader-features COMMAND indium-test-shader-features)
set_tests_properties(shader-features PROPERTIES SKIP_RETURN_CODE 77)
