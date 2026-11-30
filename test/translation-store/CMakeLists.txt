project(indium-test-translation-store)

# Needs libLLVM at run time (Iridium translates the libraries) but no Vulkan device.
add_executable(indium-test-translation-store translation-store.cpp)
target_link_libraries(indium-test-translation-store PRIVATE indium indium_private iridium)
set_target_properties(indium-test-translation-store PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the libraries are the metallibs of other tests
add_test(NAME translation-store COMMAND indium-test-translation-store "${CMAKE_CURRENT_BINARY_DIR}/work"
	"${CMAKE_CURRENT_SOURCE_DIR}/../basic-compute/add.metallib"
	"${CMAKE_CURRENT_SOURCE_DIR}/../function-constants/function-constants.metallib"
	"${CMAKE_CURRENT_SOURCE_DIR}/../sampler/AAPLShaders.metallib"
	"${CMAKE_CURRENT_SOURCE_DIR}/../texturing/shaders.metallib"
	"${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders.metallib"
	"${CMAKE_CURRENT_SOURCE_DIR}/../lighting/shaders.metallib")
