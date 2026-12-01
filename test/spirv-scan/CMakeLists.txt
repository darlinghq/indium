project(indium-test-spirv-scan)

# The scanner is compiled into the test, so that it can be built with AddressSanitizer where the compiler has it: the
# inputs of the test are the ones that make a careless reader read or write past the end of its buffer.
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "-fsanitize=address,undefined")
check_cxx_source_compiles("int main() { return 0; }" INDIUM_TEST_HAS_SANITIZERS)
unset(CMAKE_REQUIRED_FLAGS)

add_executable(indium-test-spirv-scan spirv-scan.cpp "${CMAKE_CURRENT_SOURCE_DIR}/../../src/indium/spirv-scan.cpp")
target_include_directories(indium-test-spirv-scan PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../private-include")
if (INDIUM_TEST_HAS_SANITIZERS)
	target_compile_options(indium-test-spirv-scan PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all)
	target_link_options(indium-test-spirv-scan PRIVATE -fsanitize=address,undefined)
endif()
set_target_properties(indium-test-spirv-scan PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME spirv-scan COMMAND indium-test-spirv-scan)
