add_executable(indium-test-depth-shader-write depth-shader-write.cpp)
target_link_libraries(indium-test-depth-shader-write PRIVATE indium indium_private)
set_target_properties(indium-test-depth-shader-write PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
