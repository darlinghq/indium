# Copyright (C) 2026 Lubos Dolezel
project(indium-test-argument-buffer-tier2)

add_executable(indium-test-argument-buffer-tier2 argument-buffer-tier2.cpp)
target_link_libraries(indium-test-argument-buffer-tier2 PRIVATE indium indium_private)
target_include_directories(indium-test-argument-buffer-tier2 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../argument-encoder")
set_target_properties(indium-test-argument-buffer-tier2 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME argument-buffer-tier2 COMMAND indium-test-argument-buffer-tier2)
