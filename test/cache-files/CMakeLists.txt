project(indium-test-cache-files)

# The file helpers the caches share (no Vulkan, no LLVM)
add_executable(indium-test-cache-files cache-files.cpp "${CMAKE_CURRENT_SOURCE_DIR}/../../src/indium/cache-files.cpp")
target_include_directories(indium-test-cache-files PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../private-include")
target_link_libraries(indium-test-cache-files PRIVATE pthread)
set_target_properties(indium-test-cache-files PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME cache-files COMMAND indium-test-cache-files "${CMAKE_CURRENT_BINARY_DIR}/work")
