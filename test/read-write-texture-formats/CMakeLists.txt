# Copyright (C) 2026 Lubos Dolezel
# SPDX-License-Identifier: MPL-2.0

add_executable(indium-test-read-write-texture-formats read-write-texture-formats.cpp)
target_link_libraries(indium-test-read-write-texture-formats PRIVATE indium indium_private)
set_target_properties(indium-test-read-write-texture-formats PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME read-write-texture-formats COMMAND indium-test-read-write-texture-formats)
