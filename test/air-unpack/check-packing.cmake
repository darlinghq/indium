# Copyright (C) 2026 Lubos Dolezel

execute_process(COMMAND "${TRANSLATE}" "${INPUT}" "${OUTPUT}" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${VALIDATE}" --target-env vulkan1.3 "${OUTPUT}" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${DISASSEMBLE}" "${OUTPUT}"
	OUTPUT_VARIABLE disassembly COMMAND_ERROR_IS_FATAL ANY)

foreach(format Unorm4x8 Snorm4x8 Unorm2x16 Snorm2x16)
	foreach(operation Pack Unpack)
		string(REGEX MATCHALL "OpExtInst [^\n]+ ${operation}${format} " conversions "${disassembly}")
		list(LENGTH conversions count)
		set(expected 2)
		if(operation STREQUAL "Unpack" AND format STREQUAL "Unorm4x8")
			# The same instruction also decodes the bytes before the sRGB transfer.
			set(expected 4)
		endif()
		if(NOT count EQUAL expected)
			message(FATAL_ERROR "Expected ${expected} GLSL.std.450 ${operation}${format} instructions, found ${count}")
		endif()
	endforeach()
endforeach()
