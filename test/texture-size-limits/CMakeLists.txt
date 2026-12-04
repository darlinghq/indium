add_executable(indium-test-texture-size-limits texture-size-limits.cpp)
target_link_libraries(indium-test-texture-size-limits PRIVATE indium indium_private)
set_target_properties(indium-test-texture-size-limits PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME texture-size-limits COMMAND indium-test-texture-size-limits)
