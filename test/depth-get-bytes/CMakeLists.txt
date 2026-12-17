add_executable(indium-test-depth-get-bytes depth-get-bytes.cpp)
target_link_libraries(indium-test-depth-get-bytes PRIVATE indium indium_private)
set_target_properties(indium-test-depth-get-bytes PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
