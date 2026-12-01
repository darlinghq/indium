project(indium-test-function-resources-snapshots)

add_executable(indium-test-function-resources-snapshots function-resources-snapshots.cpp)
target_link_libraries(indium-test-function-resources-snapshots PRIVATE indium indium_private)
set_target_properties(indium-test-function-resources-snapshots PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
