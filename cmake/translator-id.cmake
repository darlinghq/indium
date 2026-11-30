# Writes a header that defines a macro (INDIUM_TRANSLATOR_ID for libiridium, INDIUM_RECORD_ID for libindium's
# record encoder) as a SHA-256 of the files that decide what the library produces, of the LLVM version it was
# built against and of the flags it was built with. The translation store keys what it keeps by them, so entries
# never outlive the code that made them. Run at build time (cmake -P) so the id follows the sources, not the
# last configure.
#
#   -DINPUTS=<;-list of files> -DLLVM_VERSION=<version> -DFLAGS=<text> -DMACRO=<name> -DOUTPUT=<header>
set(combined "LLVM ${LLVM_VERSION}\nflags ${FLAGS}\n")
foreach(input IN LISTS INPUTS)
	file(SHA256 "${input}" digest)
	get_filename_component(name "${input}" NAME)
	string(APPEND combined "${name} ${digest}\n")
endforeach()
string(SHA256 id "${combined}")
set(text "#pragma once\n#define ${MACRO} \"${id}\"\n")
if (EXISTS "${OUTPUT}")
	file(READ "${OUTPUT}" existing)
endif()
# an unchanged id leaves the header alone, so nothing that includes it is rebuilt
if (NOT "${existing}" STREQUAL "${text}")
	file(WRITE "${OUTPUT}" "${text}")
endif()
