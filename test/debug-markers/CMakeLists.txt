# Copyright (C) 2026 Lubos Dolezel
project(indium-test-debug-markers)

add_executable(indium-test-debug-markers debug-markers.cpp)
target_link_libraries(indium-test-debug-markers PRIVATE indium indium_private)
set_target_properties(indium-test-debug-markers PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME debug-markers COMMAND indium-test-debug-markers)
add_test(NAME debug-markers-enabled COMMAND indium-test-debug-markers enabled)
