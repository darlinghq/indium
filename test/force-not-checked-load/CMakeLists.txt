project(indium-test-force-not-checked-load)

add_executable(indium-test-force-not-checked-load force-not-checked-load.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/force-not-checked-load.h"
	COMMAND xxd -i -n "force_not_checked_load_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/force-not-checked-load.metallib" "${CMAKE_CURRENT_BINARY_DIR}/force-not-checked-load.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/force-not-checked-load.metallib"
)
target_sources(indium-test-force-not-checked-load PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/force-not-checked-load.h")

target_include_directories(indium-test-force-not-checked-load PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-force-not-checked-load PRIVATE indium indium_private)
set_target_properties(indium-test-force-not-checked-load PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the translation is validated too, which needs no device
find_program(SPIRV_VAL spirv-val REQUIRED)
add_test(NAME force-not-checked-load-translate COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/force-not-checked-load.metallib" "${CMAKE_CURRENT_BINARY_DIR}/force-not-checked-load.spv")
add_test(NAME force-not-checked-load-spirv-val COMMAND "${SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/force-not-checked-load.spv")
set_tests_properties(force-not-checked-load-translate PROPERTIES FIXTURES_SETUP force-not-checked-load-spirv)
set_tests_properties(force-not-checked-load-spirv-val PROPERTIES FIXTURES_REQUIRED force-not-checked-load-spirv)
add_test(NAME force-not-checked-load COMMAND indium-test-force-not-checked-load)
# a declaration whose name and type disagree stays an undefined function, refused
add_test(NAME force-not-checked-load-refused COMMAND mtl2spv "${CMAKE_CURRENT_SOURCE_DIR}/refused/mismatched-type.metallib" "${CMAKE_CURRENT_BINARY_DIR}/mismatched-type.spv")
set_tests_properties(force-not-checked-load-refused PROPERTIES PASS_REGULAR_EXPRESSION "mtl.force_not_checked.load.i32.p1, which no library defines")
