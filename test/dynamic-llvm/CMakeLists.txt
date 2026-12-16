project(indium-test-dynamic-llvm)

add_library(indium-test-fake-llvm-ok SHARED fake-llvm-ok.c)
set_target_properties(indium-test-fake-llvm-ok PROPERTIES
	PREFIX ""
	OUTPUT_NAME "libLLVM.so.99998.1"
	SUFFIX ""
	LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fallback-ok"
)

add_library(indium-test-fake-llvm-bad SHARED fake-llvm-bad.c)
set_target_properties(indium-test-fake-llvm-bad PROPERTIES
	PREFIX ""
	OUTPUT_NAME "libLLVM.so.99998.1"
	SUFFIX ""
	LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fallback-bad"
)

add_executable(indium-test-dynamic-llvm
	dynamic-llvm-test.cpp
	"${INDIUM_ROOT}/src/iridium/dynamic-llvm.cpp"
)
add_dependencies(indium-test-dynamic-llvm indium-test-fake-llvm-ok indium-test-fake-llvm-bad)
# Override only llvm/Config/llvm-config.h so dynamic-llvm.cpp compiles against a synthetic major
# that cannot collide with any real libLLVM installed on the host.
target_include_directories(indium-test-dynamic-llvm BEFORE PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}/override-include"
)
target_include_directories(indium-test-dynamic-llvm PRIVATE
	"${INDIUM_ROOT}/include"
	"${INDIUM_ROOT}/private-include"
	${LLVM_INCLUDE_DIRS}
)
target_compile_definitions(indium-test-dynamic-llvm PRIVATE
	"HOST_LLVM_LIBNAME=\"libLLVM-99998.so\""
)
target_link_libraries(indium-test-dynamic-llvm PRIVATE ${CMAKE_DL_LIBS})
set_target_properties(indium-test-dynamic-llvm PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME dynamic-llvm-missing
	COMMAND indium-test-dynamic-llvm missing)
add_test(NAME dynamic-llvm-fallback-ok
	COMMAND "${CMAKE_COMMAND}" -E env "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:indium-test-fake-llvm-ok>"
		"$<TARGET_FILE:indium-test-dynamic-llvm>" fallback-ok)
add_test(NAME dynamic-llvm-fallback-bad
	COMMAND "${CMAKE_COMMAND}" -E env "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:indium-test-fake-llvm-bad>"
		"$<TARGET_FILE:indium-test-dynamic-llvm>" fallback-bad)
