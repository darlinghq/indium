# Writes a header that defines INDIUM_TRANSLATOR_ID, the identity of the AIR to SPIR-V translator: a SHA-256 of
# the sources that decide what Iridium returns (and of the code that stores it) and of the LLVM version it
# reads AIR with. The translation store keys what it keeps by it, so entries never outlive the translator that
# made them. Run at build time (cmake -P) so the id follows the sources, not the last configure.
#
#   -DINPUTS=<;-list of files> -DLLVM_VERSION=<version> -DOUTPUT=<header>
set(combined "LLVM ${LLVM_VERSION}\n")
foreach(input IN LISTS INPUTS)
	file(SHA256 "${input}" digest)
	get_filename_component(name "${input}" NAME)
	string(APPEND combined "${name} ${digest}\n")
endforeach()
string(SHA256 id "${combined}")
set(text "#pragma once\n#define INDIUM_TRANSLATOR_ID \"${id}\"\n")
if (EXISTS "${OUTPUT}")
	file(READ "${OUTPUT}" existing)
endif()
# an unchanged id leaves the header alone, so nothing that includes it is rebuilt
if (NOT "${existing}" STREQUAL "${text}")
	file(WRITE "${OUTPUT}" "${text}")
endif()
