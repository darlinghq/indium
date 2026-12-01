project(indium-test-air-memcpy-run)

add_executable(indium-test-air-memcpy-run air-memcpy-run.cpp)
target_include_directories(indium-test-air-memcpy-run PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../air-memcpy" ${LLVM_INCLUDE_DIRS})
target_link_libraries(indium-test-air-memcpy-run PRIVATE indium_kit indium_private LLVM)
set_target_properties(indium-test-air-memcpy-run PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME air-memcpy-run COMMAND indium-test-air-memcpy-run)
