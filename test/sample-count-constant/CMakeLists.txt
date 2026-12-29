add_executable(indium-test-sample-count-constant sample-count-constant.cpp)
target_link_libraries(indium-test-sample-count-constant PRIVATE indium indium_private)
set_target_properties(indium-test-sample-count-constant PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
foreach(stage vertex fragment)
    if(stage STREQUAL "vertex")
        set(shader_source fullscreen.vert)
        set(patch_command)
    else()
        set(shader_source samples.frag)
        set(patch_command COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/patch-spec-id.py"
            "${CMAKE_CURRENT_BINARY_DIR}/${stage}.spv" 1024 262147)
    endif()
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${stage}-shader.h"
        COMMAND "${GLSLANG_VALIDATOR}" -V "${CMAKE_CURRENT_SOURCE_DIR}/${shader_source}" -o "${CMAKE_CURRENT_BINARY_DIR}/${stage}.spv"
        ${patch_command}
        COMMAND xxd -i -n "${stage}_shader" "${CMAKE_CURRENT_BINARY_DIR}/${stage}.spv" "${CMAKE_CURRENT_BINARY_DIR}/${stage}-shader.h"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${shader_source}" "${CMAKE_CURRENT_SOURCE_DIR}/patch-spec-id.py")
    target_sources(indium-test-sample-count-constant PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${stage}-shader.h")
endforeach()
target_include_directories(indium-test-sample-count-constant PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
