# Copyright (C) 2026 Lubos Dolezel

add_executable(indium-test-explicit-imageblock explicit-imageblock.cpp)
target_link_libraries(indium-test-explicit-imageblock PRIVATE indium indium_private)
set_target_properties(indium-test-explicit-imageblock PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

find_program(SPIRV_VAL spirv-val REQUIRED)
foreach(shader ibshared ibtypes)
	add_test(NAME explicit-imageblock-${shader}-translate COMMAND mtl2spv
		"${CMAKE_CURRENT_SOURCE_DIR}/${shader}.metallib" "${CMAKE_CURRENT_BINARY_DIR}/${shader}.spv")
	set_tests_properties(explicit-imageblock-${shader}-translate PROPERTIES FIXTURES_SETUP explicit-imageblock-${shader}-spv)
	add_test(NAME explicit-imageblock-${shader}-validate COMMAND "${SPIRV_VAL}" --target-env vulkan1.3
		"${CMAKE_CURRENT_BINARY_DIR}/${shader}.spv")
	set_tests_properties(explicit-imageblock-${shader}-validate PROPERTIES FIXTURES_REQUIRED explicit-imageblock-${shader}-spv)
	add_test(NAME explicit-imageblock-${shader} COMMAND indium-test-explicit-imageblock
		"${shader}" "${CMAKE_CURRENT_SOURCE_DIR}/${shader}.metallib")
	set_tests_properties(explicit-imageblock-${shader} PROPERTIES SKIP_RETURN_CODE 77)
endforeach()

add_test(NAME explicit-imageblock-missing-float16 COMMAND indium-test-explicit-imageblock
	--without-float16 "${CMAKE_CURRENT_SOURCE_DIR}/ibshared.metallib")
set_tests_properties(explicit-imageblock-missing-float16 PROPERTIES SKIP_RETURN_CODE 77)

add_test(NAME explicit-imageblock-missing-formatless-write COMMAND indium-test-explicit-imageblock
	--without-formatless-write "${CMAKE_CURRENT_SOURCE_DIR}/ibshared.metallib")
set_tests_properties(explicit-imageblock-missing-formatless-write PROPERTIES SKIP_RETURN_CODE 77)

find_program(MSLC_EXECUTABLE mslc)
find_program(IMAGEBLOCK_LLVM_AS llvm-as HINTS "${LLVM_TOOLS_BINARY_DIR}")
find_program(IMAGEBLOCK_PYTHON python3)
if(MSLC_EXECUTABLE AND IMAGEBLOCK_LLVM_AS AND IMAGEBLOCK_PYTHON)
	add_test(NAME explicit-imageblock-forms COMMAND "${IMAGEBLOCK_PYTHON}"
		"${CMAKE_CURRENT_SOURCE_DIR}/run-forms.py" "${CMAKE_CURRENT_BINARY_DIR}"
		"${MSLC_EXECUTABLE}" "${IMAGEBLOCK_LLVM_AS}" "$<TARGET_FILE:mtl2spv>"
		"${SPIRV_VAL}" "$<TARGET_FILE:indium-test-explicit-imageblock>")
endif()
