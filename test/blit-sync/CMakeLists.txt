project(indium-test-blit-sync)

add_executable(indium-test-blit-sync blit-sync.cpp)

target_link_libraries(indium-test-blit-sync PRIVATE
	indium
	indium_private
	vulkan
)

set_target_properties(indium-test-blit-sync
	PROPERTIES
		CXX_STANDARD 17
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
)
