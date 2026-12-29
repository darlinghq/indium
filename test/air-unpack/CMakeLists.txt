project(indium-test-air-unpack)

add_executable(indium-test-air-unpack air-unpack.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/air-unpack.h"
	COMMAND xxd -i -n "air_unpack_metallib" "${CMAKE_CURRENT_SOURCE_DIR}/air-unpack.metallib" "${CMAKE_CURRENT_BINARY_DIR}/air-unpack.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/air-unpack.metallib"
)
target_sources(indium-test-air-unpack PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/air-unpack.h")

target_include_directories(indium-test-air-unpack PRIVATE
	"${CMAKE_CURRENT_BINARY_DIR}"
)

target_link_libraries(indium-test-air-unpack PRIVATE
	indium_kit
	indium_private
)

set_target_properties(indium-test-air-unpack
	PROPERTIES
		CXX_STANDARD 17
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
)

add_test(NAME air-unpack COMMAND indium-test-air-unpack)

add_executable(indium-test-air-packing air-packing.cpp)
target_link_libraries(indium-test-air-packing PRIVATE indium indium_private)
set_target_properties(indium-test-air-packing PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

find_program(SPIRV_VAL spirv-val REQUIRED)
find_program(SPIRV_DIS spirv-dis REQUIRED)
set(packing_fixture "${CMAKE_CURRENT_SOURCE_DIR}/air-packing.metallib")
add_test(NAME air-packing-native COMMAND "${CMAKE_COMMAND}"
	-DTRANSLATE=$<TARGET_FILE:mtl2spv> -DVALIDATE=${SPIRV_VAL} -DDISASSEMBLE=${SPIRV_DIS}
	-DINPUT=${packing_fixture} -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/air-packing.spv
	-P "${CMAKE_CURRENT_SOURCE_DIR}/check-packing.cmake")
add_test(NAME air-packing COMMAND indium-test-air-packing "${packing_fixture}")
