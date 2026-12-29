# Copyright (C) 2026 Lubos Dolezel
project(indium-test-reflection-types)

add_executable(indium-test-reflection-types reflection-types.cpp)
target_link_libraries(indium-test-reflection-types PRIVATE iridium indium)
set_target_properties(indium-test-reflection-types PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME reflection-types COMMAND indium-test-reflection-types "${CMAKE_CURRENT_SOURCE_DIR}/argbuf.metallib")
