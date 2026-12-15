project(indium-test-dynamic-vk)

add_library(indium-test-fake-vk-no-gipa SHARED fake-vk-no-gipa.c)
set_target_properties(indium-test-fake-vk-no-gipa PROPERTIES
	PREFIX ""
	OUTPUT_NAME "libvulkan.so.1"
	SUFFIX ""
	LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/vk-no-gipa"
)

add_library(indium-test-fake-vk-no-create SHARED fake-vk-no-create.c)
set_target_properties(indium-test-fake-vk-no-create PROPERTIES
	PREFIX ""
	OUTPUT_NAME "libvulkan.so.1"
	SUFFIX ""
	LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/vk-no-create"
)

add_library(indium-test-fake-vk-ok SHARED fake-vk-ok.c)
set_target_properties(indium-test-fake-vk-ok PROPERTIES
	PREFIX ""
	OUTPUT_NAME "libvulkan.so.1"
	SUFFIX ""
	LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/vk-ok"
)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/vk-bad-elf")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/vk-bad-elf/libvulkan.so.1" "not-an-elf\n")

add_executable(indium-test-dynamic-vk
	dynamic-vk-test.cpp
	"${INDIUM_ROOT}/src/indium/dynamic-vk.cpp"
)
add_dependencies(indium-test-dynamic-vk
	indium-test-fake-vk-no-gipa
	indium-test-fake-vk-no-create
	indium-test-fake-vk-ok
)
target_include_directories(indium-test-dynamic-vk PRIVATE
	"${INDIUM_ROOT}/include"
	"${INDIUM_ROOT}/private-include"
	${Vulkan_INCLUDE_DIRS}
)
target_link_libraries(indium-test-dynamic-vk PRIVATE ${CMAKE_DL_LIBS})
set_target_properties(indium-test-dynamic-vk PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_test(NAME dynamic-vk-bad-elf
	COMMAND "${CMAKE_COMMAND}" -E env "LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/vk-bad-elf"
		"$<TARGET_FILE:indium-test-dynamic-vk>" bad-elf)
add_test(NAME dynamic-vk-no-gipa
	COMMAND "${CMAKE_COMMAND}" -E env "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:indium-test-fake-vk-no-gipa>"
		"$<TARGET_FILE:indium-test-dynamic-vk>" no-gipa)
add_test(NAME dynamic-vk-no-create
	COMMAND "${CMAKE_COMMAND}" -E env "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:indium-test-fake-vk-no-create>"
		"$<TARGET_FILE:indium-test-dynamic-vk>" no-create)
add_test(NAME dynamic-vk-ok
	COMMAND "${CMAKE_COMMAND}" -E env "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:indium-test-fake-vk-ok>"
		"$<TARGET_FILE:indium-test-dynamic-vk>" ok)
