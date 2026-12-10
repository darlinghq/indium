project(indium-test-surface-lifetime)

add_executable(indium-test-surface-lifetime surface-lifetime.cpp)
target_link_libraries(indium-test-surface-lifetime PRIVATE indium_kit_private indium_private)
set_target_properties(indium-test-surface-lifetime PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
