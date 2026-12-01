project(indium-test-translation-record)

# Needs libLLVM at run time (Iridium translates the libraries) but no Vulkan device.
add_executable(indium-test-translation-record translation-record.cpp)
target_link_libraries(indium-test-translation-record PRIVATE indium indium_private iridium)
set_target_properties(indium-test-translation-record PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# the libraries are the metallibs of other tests: a compute kernel, function constants, and vertex and fragment functions
add_test(NAME translation-record COMMAND indium-test-translation-record
	"${CMAKE_CURRENT_SOURCE_DIR}/../basic-compute/add.metallib"
	"${CMAKE_CURRENT_SOURCE_DIR}/../function-constants/function-constants.metallib"
	"${CMAKE_CURRENT_SOURCE_DIR}/../sampler/AAPLShaders.metallib"
	"${CMAKE_CURRENT_SOURCE_DIR}/../texturing/shaders.metallib"
	"${CMAKE_CURRENT_SOURCE_DIR}/../lighting/shaders.metallib"
	"${CMAKE_CURRENT_SOURCE_DIR}/../triangle/AAPLShaders.metallib")
