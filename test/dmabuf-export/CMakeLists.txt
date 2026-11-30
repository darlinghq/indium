project(indium-test-dmabuf-export)

add_executable(indium-test-dmabuf-export dmabuf-export.cpp)
target_link_libraries(indium-test-dmabuf-export PRIVATE indium_kit indium_private)
set_target_properties(indium-test-dmabuf-export PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
