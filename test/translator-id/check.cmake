# cmake/translator-id.cmake gives each translator its own id: the same sources and LLVM give the same id, and a
# changed source, a changed LLVM version or one more source gives another.
#   -DSCRIPT=<translator-id.cmake> -DWORKDIR=<scratch directory> -DREAL_HEADERS=<;-list of macro=header the build made>
file(REMOVE_RECURSE "${WORKDIR}")
file(MAKE_DIRECTORY "${WORKDIR}")
file(WRITE "${WORKDIR}/a.cpp" "int a;\n")
file(WRITE "${WORKDIR}/b.hpp" "int b;\n")

function(id_of out inputs llvm flags)
	file(REMOVE "${WORKDIR}/id.hpp")
	execute_process(COMMAND "${CMAKE_COMMAND}" "-DINPUTS=${inputs}" "-DLLVM_VERSION=${llvm}" "-DFLAGS=${flags}" -DMACRO=TEST_ID "-DOUTPUT=${WORKDIR}/id.hpp" -P "${SCRIPT}" RESULT_VARIABLE status)
	if (NOT status EQUAL 0)
		message(FATAL_ERROR "translator-id.cmake failed")
	endif()
	file(READ "${WORKDIR}/id.hpp" text)
	if (NOT text MATCHES "#define TEST_ID \"([0-9a-f]+)\"")
		message(FATAL_ERROR "no id in: ${text}")
	endif()
	set(${out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

set(inputs "${WORKDIR}/a.cpp;${WORKDIR}/b.hpp")
id_of(first "${inputs}" 23.1.5 "-O2")
string(LENGTH "${first}" length)
if (NOT length EQUAL 64)
	message(FATAL_ERROR "the id is not a SHA-256: ${first}")
endif()

id_of(again "${inputs}" 23.1.5 "-O2")
if (NOT first STREQUAL again)
	message(FATAL_ERROR "the same inputs gave two ids")
endif()

file(WRITE "${WORKDIR}/a.cpp" "int a2;\n")
id_of(edited "${inputs}" 23.1.5 "-O2")
if (first STREQUAL edited)
	message(FATAL_ERROR "a changed source kept the id")
endif()

id_of(llvm "${inputs}" 24.0.0 "-O2")
if (edited STREQUAL llvm)
	message(FATAL_ERROR "another LLVM version kept the id")
endif()

file(WRITE "${WORKDIR}/c.cpp" "int c;\n")
id_of(more "${inputs};${WORKDIR}/c.cpp" 24.0.0 "-O2")
if (llvm STREQUAL more)
	message(FATAL_ERROR "one more source kept the id")
endif()

id_of(flags "${inputs};${WORKDIR}/c.cpp" 24.0.0 "-O0")
if (more STREQUAL flags)
	message(FATAL_ERROR "other compiler flags kept the id")
endif()

# the macro is the one asked for
file(READ "${WORKDIR}/id.hpp" text)
if (NOT text MATCHES "#define TEST_ID ")
	message(FATAL_ERROR "the macro was not defined: ${text}")
endif()

# the build's own headers carry an id each
foreach(pair IN LISTS REAL_HEADERS)
	string(REPLACE "=" ";" parts "${pair}")
	list(GET parts 0 macro)
	list(GET parts 1 header)
	file(READ "${header}" real)
	if (NOT real MATCHES "#define ${macro} \"[0-9a-f]+\"")
		message(FATAL_ERROR "no ${macro} in ${header}")
	endif()
endforeach()
