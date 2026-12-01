project(indium-test-present-race)

add_executable(indium-test-present-race present-race.cpp)
target_link_libraries(indium-test-present-race PRIVATE indium_kit indium_private)
set_target_properties(indium-test-present-race PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
