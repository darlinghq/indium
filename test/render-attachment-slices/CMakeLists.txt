project(indium-test-render-attachment-slices)

add_executable(indium-test-render-attachment-slices render-attachment-slices.cpp)
target_link_libraries(indium-test-render-attachment-slices PRIVATE indium indium_private)
set_target_properties(indium-test-render-attachment-slices PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
