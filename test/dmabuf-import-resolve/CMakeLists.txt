add_executable(indium-test-dmabuf-import-resolve dmabuf-import-resolve.cpp)
target_link_libraries(indium-test-dmabuf-import-resolve PRIVATE indium indium_private)
set_target_properties(indium-test-dmabuf-import-resolve PROPERTIES
	CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
