# Copyright (C) 2026 Lubos Dolezel

add_executable(indium-test-mesh-pipeline mesh-pipeline.cpp shader-validation.cpp)
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/mesh-metallib.h"
	COMMAND xxd -i -n mesh_metallib "${CMAKE_CURRENT_SOURCE_DIR}/mesh.metallib" "${CMAKE_CURRENT_BINARY_DIR}/mesh-metallib.h"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mesh.metallib"
)
target_sources(indium-test-mesh-pipeline PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/mesh-metallib.h")
foreach(stage task mesh frag)
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/payload-${stage}.spv" "${CMAKE_CURRENT_BINARY_DIR}/payload-${stage}-spv.h"
		COMMAND glslangValidator --target-env vulkan1.3 -V "${CMAKE_CURRENT_SOURCE_DIR}/payload.${stage}" -o "${CMAKE_CURRENT_BINARY_DIR}/payload-${stage}.spv"
		COMMAND xxd -i -n "payload_${stage}_spv" "${CMAKE_CURRENT_BINARY_DIR}/payload-${stage}.spv" "${CMAKE_CURRENT_BINARY_DIR}/payload-${stage}-spv.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/payload.${stage}"
	)
	target_sources(indium-test-mesh-pipeline PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/payload-${stage}-spv.h")
endforeach()
foreach(stage vert frag)
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ordinary-${stage}.spv" "${CMAKE_CURRENT_BINARY_DIR}/ordinary-${stage}-spv.h"
		COMMAND glslangValidator --target-env vulkan1.3 -V "${CMAKE_CURRENT_SOURCE_DIR}/ordinary.${stage}" -o "${CMAKE_CURRENT_BINARY_DIR}/ordinary-${stage}.spv"
		COMMAND xxd -i -n "ordinary_${stage}_spv" "${CMAKE_CURRENT_BINARY_DIR}/ordinary-${stage}.spv" "${CMAKE_CURRENT_BINARY_DIR}/ordinary-${stage}-spv.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ordinary.${stage}"
	)
	target_sources(indium-test-mesh-pipeline PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ordinary-${stage}-spv.h")
endforeach()
set(INDIUM_MSLC_EXECUTABLE "" CACHE FILEPATH "mslc executable for source mesh pipeline tests")
if(INDIUM_MSLC_EXECUTABLE)
	foreach(entry obj meshFromPayload meshOnly meshLines meshPoints shade)
		add_custom_command(
			OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/source-${entry}.spv" "${CMAKE_CURRENT_BINARY_DIR}/source-${entry}-spv.h"
			COMMAND "${INDIUM_MSLC_EXECUTABLE}" -V --entry-point "${entry}" -o "${CMAKE_CURRENT_BINARY_DIR}/source-${entry}.spv" "${CMAKE_CURRENT_SOURCE_DIR}/mesh-source.metal"
			COMMAND xxd -i -n "source_${entry}_spv" "${CMAKE_CURRENT_BINARY_DIR}/source-${entry}.spv" "${CMAKE_CURRENT_BINARY_DIR}/source-${entry}-spv.h"
			DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mesh-source.metal" "${INDIUM_MSLC_EXECUTABLE}"
		)
		target_sources(indium-test-mesh-pipeline PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/source-${entry}-spv.h")
	endforeach()
	add_custom_command(
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/large-meshOnly.spv" "${CMAKE_CURRENT_BINARY_DIR}/large-meshOnly-spv.h"
		COMMAND "${INDIUM_MSLC_EXECUTABLE}" -V -D TRIANGLE_CAPACITY=64 --entry-point meshOnly -o "${CMAKE_CURRENT_BINARY_DIR}/large-meshOnly.spv" "${CMAKE_CURRENT_SOURCE_DIR}/mesh-source.metal"
		COMMAND xxd -i -n large_meshOnly_spv "${CMAKE_CURRENT_BINARY_DIR}/large-meshOnly.spv" "${CMAKE_CURRENT_BINARY_DIR}/large-meshOnly-spv.h"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mesh-source.metal" "${INDIUM_MSLC_EXECUTABLE}"
	)
	target_sources(indium-test-mesh-pipeline PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/large-meshOnly-spv.h")
	foreach(entry simpleTriangle lateCount layerViewport noGrid objectMemory meshPayload objectConstants meshConstants meshThreadSizes objectResources meshResources shadeColor shadeLayer shadeDual shadeImageblock)
		add_custom_command(
			OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/more-${entry}.spv" "${CMAKE_CURRENT_BINARY_DIR}/more-${entry}-spv.h"
			COMMAND "${INDIUM_MSLC_EXECUTABLE}" -V --entry-point "${entry}" -o "${CMAKE_CURRENT_BINARY_DIR}/more-${entry}.spv" "${CMAKE_CURRENT_SOURCE_DIR}/more.metal"
			COMMAND xxd -i -n "more_${entry}_spv" "${CMAKE_CURRENT_BINARY_DIR}/more-${entry}.spv" "${CMAKE_CURRENT_BINARY_DIR}/more-${entry}-spv.h"
			DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/more.metal" "${INDIUM_MSLC_EXECUTABLE}"
		)
		target_sources(indium-test-mesh-pipeline PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/more-${entry}-spv.h")
	endforeach()
	target_compile_definitions(indium-test-mesh-pipeline PRIVATE INDIUM_TEST_MSLC_SOURCE=1)
endif()
target_include_directories(indium-test-mesh-pipeline PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(indium-test-mesh-pipeline PRIVATE indium indium_private)
set_target_properties(indium-test-mesh-pipeline PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME mesh-pipeline COMMAND indium-test-mesh-pipeline "${SPIRV_VAL}")
