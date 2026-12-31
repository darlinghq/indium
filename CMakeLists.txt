project(indium)
cmake_minimum_required(VERSION 3.20)

find_package(Vulkan REQUIRED)

# Iridium compiles against these LLVM headers and loads the shared libLLVM of the same major at run time, so the LLVM
# found here needs an llvm-config that reports a shared library. find_package also looks in <prefix>/llvm/lib/cmake/llvm
# for every PATH entry, so with /opt/rocm/bin on PATH it picks ROCm's private LLVM ahead of the system one, and a cached
# LLVM_DIR can name an LLVM that was removed since. Unless LLVM_DIR names a usable LLVM, use the llvm-config on PATH.
function(indium_llvm_config_works tool result)
	set(${result} FALSE PARENT_SCOPE)
	execute_process(COMMAND "${tool}" --link-shared --libnames
		OUTPUT_VARIABLE libname RESULT_VARIABLE status ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
	if (status EQUAL 0 AND libname)
		set(${result} TRUE PARENT_SCOPE)
	endif()
endfunction()

set(indium_llvm_usable FALSE)
if (LLVM_DIR)
	# <prefix>/lib/cmake/llvm or <prefix>/lib64/cmake/llvm. Resolve symlinks first: a distro cmake dir is often a
	# symlink into <prefix>/lib/llvm-N, and CMake collapses ".." lexically before it follows a link.
	get_filename_component(indium_llvm_real_dir "${LLVM_DIR}" REALPATH)
	get_filename_component(indium_llvm_prefix "${indium_llvm_real_dir}/../../.." ABSOLUTE)
	indium_llvm_config_works("${indium_llvm_prefix}/bin/llvm-config" indium_llvm_usable)
endif()
if (NOT indium_llvm_usable)
	find_program(INDIUM_PATH_LLVM_CONFIG llvm-config)
	if (INDIUM_PATH_LLVM_CONFIG)
		indium_llvm_config_works("${INDIUM_PATH_LLVM_CONFIG}" indium_path_llvm_usable)
		execute_process(COMMAND "${INDIUM_PATH_LLVM_CONFIG}" --cmakedir
			OUTPUT_VARIABLE indium_path_llvm_dir RESULT_VARIABLE indium_status ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
		if (indium_path_llvm_usable AND indium_status EQUAL 0 AND EXISTS "${indium_path_llvm_dir}")
			if (LLVM_DIR)
				message(WARNING "LLVM_DIR=${LLVM_DIR} has no llvm-config with a shared library; using ${indium_path_llvm_dir}")
			endif()
			set(LLVM_DIR "${indium_path_llvm_dir}" CACHE PATH "The directory containing a CMake configuration file for LLVM." FORCE)
		endif()
	endif()
endif()

find_package(LLVM REQUIRED CONFIG)

if (DARLING)
	set(INDIUM_TARGETS indium indium_kit indium_private indium_kit_private iridium)
else()
	set(INDIUM_TARGETS indium indium_kit indium_private indium_kit_private iridium mtl2spv)
endif()

set(indium_sources
	src/indium/argument-encoder.cpp
	src/indium/blit-command-encoder.cpp
	src/indium/buffer.cpp
	src/indium/cache-files.cpp
	src/indium/command-buffer.cpp
	src/indium/command-timestamps.cpp
	src/indium/command-encoder.cpp
	src/indium/command-queue.cpp
	src/indium/compute-command-encoder.cpp
	src/indium/compute-pipeline.cpp
	src/indium/function-table.cpp
	src/indium/function-stitching.cpp
	src/indium/counter.cpp
	src/indium/depth-stencil.cpp
	src/indium/device.cpp
	src/indium/drawable.cpp
	src/indium/dmabuf-export.cpp
	src/indium/dynamic-vk.cpp
	src/indium/event.cpp
	src/indium/hazard-tracker.cpp
	src/indium/heap.cpp
	src/indium/indium.cpp
	src/indium/library.cpp
	src/indium/memory-pool.cpp
	src/indium/parallel-render-command-encoder.cpp
	src/indium/pipeline-cache.cpp
	src/indium/pipeline-timing.cpp
	src/indium/render-command-encoder.cpp
	src/indium/render-pipeline.cpp
	src/indium/tile-render-pipeline.cpp
	src/indium/spirv-stencil-export.cpp
	src/indium/spirv-float-controls.cpp
	src/indium/resource.cpp
	src/indium/resource-heap.cpp
	src/indium/sampler.cpp
	src/indium/spirv-scan.cpp
	src/indium/spirv-texture-lod.cpp
	src/indium/spirv-pull-interpolation.cpp
	src/indium/extended-range-kernel.cpp
	src/indium/multisample-readback-kernel.cpp
	src/indium/timestamp-convert-kernel.cpp
	src/indium/sha256.cpp
	src/indium/texture.cpp
	src/indium/visibility-results.cpp
	src/indium/texture-upload.cpp
	src/indium/tessellation.cpp
	src/indium/translation-cache.cpp
	src/indium/translation-record.cpp
	src/indium/translation-store.cpp
)

set(iridium_sources
	src/iridium/air.cpp
	src/iridium/dynamic-llvm.cpp
	src/iridium/function-stitching.cpp
	src/iridium/iridium.cpp
	src/iridium/spirv.cpp
)

# What a translation depends on, for the translation store (cmake/translator-id.cmake): the id of libiridium, which
# libiridium reports itself so that a rebuilt libiridium changes it whatever libindium is, and the id of the
# record encoder in libindium.
function(indium_generate_id target macro header)
	set(inputs ${ARGN})
	set(flags "${CMAKE_CXX_FLAGS}|${CMAKE_CXX_FLAGS_DEBUG}|${CMAKE_CXX_FLAGS_RELEASE}|${CMAKE_CXX_FLAGS_RELWITHDEBINFO}|${CMAKE_CXX_FLAGS_MINSIZEREL}|$<CONFIG>|$<JOIN:$<TARGET_PROPERTY:${target},COMPILE_OPTIONS>,|>|$<JOIN:$<TARGET_PROPERTY:${target},COMPILE_DEFINITIONS>,|>")
	add_custom_command(
		OUTPUT "${header}"
		COMMAND "${CMAKE_COMMAND}" "-DINPUTS=${inputs}" "-DLLVM_VERSION=${LLVM_PACKAGE_VERSION}" "-DFLAGS=${flags}" "-DMACRO=${macro}" "-DOUTPUT=${header}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/translator-id.cmake"
		DEPENDS ${inputs} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/translator-id.cmake"
		VERBATIM
	)
endfunction()

file(GLOB indium_iridium_inputs CONFIGURE_DEPENDS
	"${CMAKE_CURRENT_SOURCE_DIR}/src/iridium/*.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/private-include/iridium/*.hpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/include/iridium/*.hpp"
)
set(indium_iridium_id_header "${CMAKE_CURRENT_BINARY_DIR}/generated/iridium/iridium-id.hpp")
indium_generate_id(iridium INDIUM_TRANSLATOR_ID "${indium_iridium_id_header}" ${indium_iridium_inputs})
list(APPEND iridium_sources "${indium_iridium_id_header}")

set(indium_record_id_header "${CMAKE_CURRENT_BINARY_DIR}/generated/indium/record-id.hpp")
indium_generate_id(indium INDIUM_RECORD_ID "${indium_record_id_header}"
	"${CMAKE_CURRENT_SOURCE_DIR}/src/indium/translation-record.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/private-include/indium/translation-record.private.hpp")
list(APPEND indium_sources "${indium_record_id_header}")

if (DARLING)
	set(DYLIB_INSTALL_NAME "/usr/lib/darling/libindium.dylib")
	add_darling_library(indium ${indium_sources})
	make_fat(indium)
else()
	add_library(indium SHARED ${indium_sources})
endif()

add_library(indium_private INTERFACE)

# Presents to native windows through Vulkan swapchains. Darling's QuartzCore presents
# CAMetalLayer this way, so it is built there as well.
if (DARLING)
	set(DYLIB_INSTALL_NAME "/usr/lib/darling/libindium_kit.dylib")
	add_darling_library(indium_kit src/indium-kit/layer.cpp)
	make_fat(indium_kit)
else()
	add_library(indium_kit SHARED
		src/indium-kit/layer.cpp
	)
endif()

add_library(indium_kit_private INTERFACE)

if (DARLING)
	set(DYLIB_INSTALL_NAME "/usr/lib/darling/libiridium.dylib")
	add_darling_library(iridium ${iridium_sources})
	make_fat(iridium)
else()
	add_library(iridium SHARED ${iridium_sources})
endif()

if (NOT DARLING)
	add_executable(mtl2spv
		src/mtl2spv/mtl2spv.cpp
	)
endif()

set_target_properties(${INDIUM_TARGETS}
	PROPERTIES
		CXX_STANDARD 17
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
)

target_include_directories(indium PUBLIC
	include
)

target_include_directories(indium_kit PUBLIC
	${Vulkan_INCLUDE_DIRS}
	include
)

target_include_directories(iridium PUBLIC
	include
)

target_include_directories(indium_private INTERFACE
	${Vulkan_INCLUDE_DIRS}
	private-include
)

target_include_directories(indium_kit_private INTERFACE
	private-include
)

target_include_directories(indium PRIVATE
	${Vulkan_INCLUDE_DIRS}
	private-include
	"${CMAKE_CURRENT_BINARY_DIR}/generated/indium"
)

target_include_directories(indium_kit PRIVATE
	private-include
)

target_include_directories(iridium PRIVATE
	private-include
	${LLVM_INCLUDE_DIRS}
	"${CMAKE_CURRENT_BINARY_DIR}/generated/iridium"
)

separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
target_compile_definitions(iridium PRIVATE ${LLVM_DEFINITIONS_LIST})

if (DARLING)
	target_link_libraries(indium PRIVATE
		iridium
		cxx
		system
	)

	target_link_libraries(indium_private INTERFACE
		indium
	)
else()
	target_link_libraries(indium PRIVATE
		iridium
	)

	target_link_libraries(indium_private INTERFACE
		indium
	)
endif()

target_link_libraries(indium_kit PUBLIC
	indium
)

target_link_libraries(indium_kit PRIVATE
	indium_private
)

if (DARLING)
	target_link_libraries(indium_kit PRIVATE
		cxx
		system
	)
endif()

target_link_libraries(indium_kit_private INTERFACE
	indium_kit
	indium_private
)

# Use an llvm-config of the same major as the headers found above. A stale cached LLVM_DIR can point at
# a removed LLVM whose llvm-config exists but whose library is gone, so fall back to the one on PATH.
set(HOST_LLVM_LIBNAME "")
foreach(candidate IN ITEMS "${LLVM_TOOLS_BINARY_DIR}/llvm-config" llvm-config)
	execute_process(
		COMMAND "${candidate}" --version
		OUTPUT_VARIABLE candidate_version
		RESULT_VARIABLE candidate_status
		ERROR_QUIET
		OUTPUT_STRIP_TRAILING_WHITESPACE
	)
	if (candidate_status EQUAL 0 AND candidate_version MATCHES "^${LLVM_VERSION_MAJOR}\\.")
		execute_process(
			COMMAND "${candidate}" --link-shared --libnames
			OUTPUT_VARIABLE HOST_LLVM_LIBNAME
			RESULT_VARIABLE candidate_status
			ERROR_QUIET
			OUTPUT_STRIP_TRAILING_WHITESPACE
		)
		if (candidate_status EQUAL 0 AND HOST_LLVM_LIBNAME)
			set(HOST_LLVM_CONFIG "${candidate}")
			break()
		endif()
		set(HOST_LLVM_LIBNAME "")
	endif()
endforeach()
if (NOT HOST_LLVM_LIBNAME)
	message(FATAL_ERROR "No working llvm-config for LLVM ${LLVM_VERSION} (LLVM_DIR=${LLVM_DIR}). "
		"Install an LLVM with a shared libLLVM, or pass -DLLVM_DIR=<its lib/cmake/llvm directory>.")
endif()

target_compile_definitions(iridium PRIVATE
	"HOST_LLVM_LIBNAME=\"${HOST_LLVM_LIBNAME}\""
)

# Darling's packages take their host library dependencies from sonames recorded in the Mach-O files. llvm-config only
# knows the development name (libLLVM-21.so), so read the soname (libLLVM.so.21.1) from the library.
if (DARLING)
	execute_process(
		COMMAND "${HOST_LLVM_CONFIG}" --link-shared --libfiles
		OUTPUT_VARIABLE HOST_LLVM_LIBFILE
		OUTPUT_STRIP_TRAILING_WHITESPACE
	)
	execute_process(
		COMMAND "${CMAKE_READELF}" -d "${HOST_LLVM_LIBFILE}"
		OUTPUT_VARIABLE HOST_LLVM_DYNAMIC
		ERROR_QUIET
	)
	if (HOST_LLVM_DYNAMIC MATCHES "SONAME[^\n]*\\[([^]\n]+)\\]")
		target_compile_definitions(iridium PRIVATE "HOST_LLVM_SONAME=\"${CMAKE_MATCH_1}\"")
	else()
		message(WARNING "Cannot read the soname of ${HOST_LLVM_LIBFILE}; packages of this build will not recommend LLVM")
	endif()
endif()

if (DARLING)
	target_link_libraries(iridium PRIVATE
		cxx
		system
	)
endif()

if (NOT DARLING)
	target_link_libraries(mtl2spv PRIVATE
		iridium
	)
endif()

if (DARLING)
	install(TARGETS indium indium_kit iridium DESTINATION libexec/darling/usr/lib/darling)
else()
	install(TARGETS indium indium_kit iridium LIBRARY)
	install(TARGETS mtl2spv RUNTIME)
	install(DIRECTORY include/ DESTINATION include)

	option(ENABLE_TESTS "Whether or not to enable tests" OFF)

	if (ENABLE_TESTS)
		enable_testing()
		add_subdirectory(test)
	endif ()
endif()
