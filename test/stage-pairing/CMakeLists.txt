project(indium-test-stage-pairing)

add_executable(indium-test-stage-pairing stage-pairing.cpp)
target_link_libraries(indium-test-stage-pairing PRIVATE indium indium_private LLVM dl)
target_include_directories(indium-test-stage-pairing PRIVATE ${LLVM_INCLUDE_DIRS})
set_target_properties(indium-test-stage-pairing PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
