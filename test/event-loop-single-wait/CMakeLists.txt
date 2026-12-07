project(indium-test-event-loop-single-wait)

add_executable(indium-test-event-loop-single-wait event-loop-single-wait.cpp)
target_link_libraries(indium-test-event-loop-single-wait PRIVATE indium_kit indium_private)
set_target_properties(indium-test-event-loop-single-wait PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
