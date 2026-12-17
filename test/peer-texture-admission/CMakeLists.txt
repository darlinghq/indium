add_executable(indium-test-peer-texture-admission peer-texture-admission.cpp)
target_link_libraries(indium-test-peer-texture-admission PRIVATE indium indium_private)
set_target_properties(indium-test-peer-texture-admission PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME peer-texture-admission COMMAND indium-test-peer-texture-admission)
add_test(NAME peer-texture-external-admission COMMAND indium-test-peer-texture-admission --vulkan-peer)
set_tests_properties(peer-texture-admission peer-texture-external-admission PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 20)
