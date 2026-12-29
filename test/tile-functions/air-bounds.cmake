# Copyright (C) 2026 Lubos Dolezel
execute_process(COMMAND "${TRANSLATE}" "${INPUT}" "${OUTPUT}" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${VALIDATE}" --target-env vulkan1.3 "${OUTPUT}" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${DISASSEMBLE}" "${OUTPUT}" OUTPUT_VARIABLE assembly COMMAND_ERROR_IS_FATAL ANY)

# Every image access must be in a block entered through an attachment-size check.
string(REGEX MATCHALL "OpImage(Read|Write) [^\n]*" accesses "${assembly}")
string(CONCAT guard_pattern
	"OpImageQuerySize[^\n]*\n"
	"[^\n]*OpCompositeExtract[^\n]*\n[^\n]*OpCompositeExtract[^\n]*\n[^\n]*OpULessThan[^\n]*\n"
	"[^\n]*OpCompositeExtract[^\n]*\n[^\n]*OpCompositeExtract[^\n]*\n[^\n]*OpULessThan[^\n]*\n"
	"[^\n]*OpLogicalAnd[^\n]*\n[^\n]*OpSelectionMerge[^\n]*\n[^\n]*OpBranchConditional[^\n]*\n"
	"[^\n]*OpLabel[^\n]*\n[^\n]*OpImage(Read|Write) ")
string(REGEX MATCHALL "${guard_pattern}" guards "${assembly}")
list(LENGTH accesses access_count)
list(LENGTH guards guard_count)
if(NOT access_count OR NOT guard_count EQUAL access_count)
	message(FATAL_ERROR "Tile image accesses must check the attachment size")
endif()
foreach(guard IN LISTS guards)
	if(NOT guard MATCHES "OpBranchConditional [^ ]+ ([^ ]+) [^\n]+\n[ \t]*([^ ]+) = OpLabel"
		OR NOT CMAKE_MATCH_1 STREQUAL CMAKE_MATCH_2)
		message(FATAL_ERROR "A tile image access is outside the in-bounds branch")
	endif()
endforeach()
