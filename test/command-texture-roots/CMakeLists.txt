add_executable(indium-test-command-texture-roots command-texture-roots.cpp)
target_link_libraries(indium-test-command-texture-roots PRIVATE indium indium_private)
set_target_properties(indium-test-command-texture-roots PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME command-texture-roots COMMAND indium-test-command-texture-roots)
set_tests_properties(command-texture-roots PROPERTIES SKIP_RETURN_CODE 77)
