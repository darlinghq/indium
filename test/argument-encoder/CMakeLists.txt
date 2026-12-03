project(indium-test-argument-encoder)

add_executable(indium-test-argument-encoder argument-encoder.cpp)

# args.spv and args.reflect.json are committed rather than built, like the other mslc fixtures: they are args.metal
# compiled by mslc (https://github.com/darlinghq/mslc, the argument buffer support of darlinghq/mslc#103, and the
# resource arrays of #105 for bindless.metal) in this directory with
#   mslc -V --reflect args.reflect.json -o args.spv args.metal
#   mslc -V --reflect bindless.reflect.json -o bindless.spv bindless.metal
foreach(fixture IN ITEMS args.spv args.reflect.json bindless.spv bindless.reflect.json)
	string(MAKE_C_IDENTIFIER "${fixture}" identifier)
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${identifier}.h"
		COMMAND xxd -i -n "${identifier}" "${CMAKE_CURRENT_SOURCE_DIR}/${fixture}" "${CMAKE_CURRENT_BINARY_DIR}/${identifier}.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${fixture}"
	)
	target_sources(indium-test-argument-encoder PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${identifier}.h")
endforeach()

target_include_directories(indium-test-argument-encoder PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-argument-encoder PRIVATE indium indium_private)
set_target_properties(indium-test-argument-encoder PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME argument-encoder COMMAND indium-test-argument-encoder)

add_executable(indium-test-argument-buffer-dispatch dispatch.cpp)
target_sources(indium-test-argument-buffer-dispatch PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/args_spv.h" "${CMAKE_CURRENT_BINARY_DIR}/args_reflect_json.h")
target_include_directories(indium-test-argument-buffer-dispatch PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-argument-buffer-dispatch PRIVATE indium indium_private)
set_target_properties(indium-test-argument-buffer-dispatch PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME argument-buffer-dispatch COMMAND indium-test-argument-buffer-dispatch)

add_executable(indium-test-bindless bindless.cpp)
target_sources(indium-test-bindless PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/bindless_spv.h" "${CMAKE_CURRENT_BINARY_DIR}/bindless_reflect_json.h")
target_include_directories(indium-test-bindless PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-bindless PRIVATE indium indium_private)
set_target_properties(indium-test-bindless PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME bindless COMMAND indium-test-bindless)
