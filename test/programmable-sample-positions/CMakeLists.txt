# Copyright (C) 2026 Lubos Dolezel
project(indium-test-programmable-sample-positions)

add_executable(indium-test-programmable-sample-positions programmable-sample-positions.cpp)
target_link_libraries(indium-test-programmable-sample-positions PRIVATE indium)
set_target_properties(indium-test-programmable-sample-positions PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME programmable-sample-positions COMMAND indium-test-programmable-sample-positions)
