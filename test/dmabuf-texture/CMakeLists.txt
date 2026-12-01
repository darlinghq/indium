project(indium-test-dmabuf-texture)

add_executable(indium-test-dmabuf-texture dmabuf-texture.cpp)
target_link_libraries(indium-test-dmabuf-texture PRIVATE indium_kit indium_private)
set_target_properties(indium-test-dmabuf-texture PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
