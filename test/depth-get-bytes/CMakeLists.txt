add_executable(indium-test-depth-get-bytes depth-get-bytes.cpp)
target_link_libraries(indium-test-depth-get-bytes PRIVATE indium indium_private)
set_target_properties(indium-test-depth-get-bytes PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/cover-shader.h"
    COMMAND "${GLSLANG_VALIDATOR}" -V "${CMAKE_CURRENT_SOURCE_DIR}/cover.vert" -o "${CMAKE_CURRENT_BINARY_DIR}/cover.spv"
    COMMAND xxd -i -n "cover_shader" "${CMAKE_CURRENT_BINARY_DIR}/cover.spv" "${CMAKE_CURRENT_BINARY_DIR}/cover-shader.h"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cover.vert")
target_sources(indium-test-depth-get-bytes PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/cover-shader.h")
target_include_directories(indium-test-depth-get-bytes PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
