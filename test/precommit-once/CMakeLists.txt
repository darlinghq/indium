project(indium-test-precommit-once)

add_executable(indium-test-precommit-once precommit-once.cpp)
target_link_libraries(indium-test-precommit-once PRIVATE indium_kit indium_private)
set_target_properties(indium-test-precommit-once PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME precommit-once COMMAND indium-test-precommit-once)
set_tests_properties(precommit-once PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
