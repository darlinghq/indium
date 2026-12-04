project(indium-test-air-convert-pack-cube)

add_executable(indium-test-air-convert-pack-cube
	main.cpp
	tests-convert-pack.cpp
	tests-cube.cpp
)
target_include_directories(indium-test-air-convert-pack-cube PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../air-memcpy" ${LLVM_INCLUDE_DIRS})
target_link_libraries(indium-test-air-convert-pack-cube PRIVATE indium_private iridium LLVM)
set_target_properties(indium-test-air-convert-pack-cube PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME air-convert-pack-cube COMMAND indium-test-air-convert-pack-cube "${SPIRV_VAL}")
