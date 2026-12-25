project(indium-test-pixel-sampler)

add_executable(indium-test-pixel-sampler pixel-sampler.cpp)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/pixel-sampler.h"
	COMMAND xxd -i -n "pixel_sampler" "${CMAKE_CURRENT_SOURCE_DIR}/pixel-sampler.metallib" "${CMAKE_CURRENT_BINARY_DIR}/pixel-sampler.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/pixel-sampler.metallib"
)
target_sources(indium-test-pixel-sampler PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/pixel-sampler.h")

target_include_directories(indium-test-pixel-sampler PRIVATE
	"${CMAKE_CURRENT_BINARY_DIR}"
)

target_link_libraries(indium-test-pixel-sampler PRIVATE
	indium_kit
	indium_private
)

set_target_properties(indium-test-pixel-sampler
	PROPERTIES
		CXX_STANDARD 17
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
)
