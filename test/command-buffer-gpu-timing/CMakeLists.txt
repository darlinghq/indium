# Copyright (C) 2026 Lubos Dolezel
# SPDX-License-Identifier: MPL-2.0

add_executable(indium-test-command-buffer-gpu-timing command-buffer-gpu-timing.cpp)
target_link_libraries(indium-test-command-buffer-gpu-timing PRIVATE indium)
set_target_properties(indium-test-command-buffer-gpu-timing PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME command-buffer-gpu-timing COMMAND indium-test-command-buffer-gpu-timing)
set_tests_properties(command-buffer-gpu-timing PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
