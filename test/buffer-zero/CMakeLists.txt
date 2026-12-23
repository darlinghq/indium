project(indium-test-buffer-zero)

add_executable(indium-test-buffer-zero buffer-zero.cpp)
target_link_libraries(indium-test-buffer-zero PRIVATE indium_kit indium_private)
set_target_properties(indium-test-buffer-zero PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
