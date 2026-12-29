// Copyright (C) 2026 Lubos Dolezel

#include <indium/spirv-scan.private.hpp>
#include <indium/library.private.hpp>

#include <algorithm>
#include <stdexcept>
#include <unordered_set>

namespace {

using Words = std::vector<uint32_t>;
constexpr uint16_t opImport = 11, opExtInst = 12, opEntry = 15, opTypeVoid = 19,
	opTypeInt = 21, opTypeFloat = 22, opTypeVector = 23, opTypePointer = 32, opConstant = 43,
	opFunction = 54, opFunctionEnd = 56, opVariable = 59, opLoad = 61, opStore = 62,
	opAccessChain = 65, opDecorate = 71, opMemberDecorate = 72, opConstruct = 80,
	opExtract = 81, opFDiv = 136, opReturn = 253;
constexpr uint32_t input = 1, output = 3, builtin = 11, position = 0, noPerspective = 13, location = 30;

struct Stage {
	struct Variable {
		uint32_t pointer;
		uint32_t storage;
	};

	const Words& words;
	uint32_t entry = 0;
	uint32_t floatType = 0;
	uint32_t uintType = 0;
	uint32_t bound;
	size_t entryOffset = 0;
	std::unordered_set<uint32_t> glslImports, interface, noPerspectiveVariables;
	std::unordered_map<uint32_t, uint32_t> locations, pointees, vectors, positionMembers;
	std::map<std::pair<uint32_t, uint32_t>, uint32_t> pointers;
	std::unordered_map<uint32_t, Variable> variables;
	std::unordered_set<uint32_t> positionVariables;

	Stage(const Words& code, const std::string& entryName): words(code), bound(code.at(3)) {
		for (size_t at = 5; at < words.size();) {
			auto size = words[at] >> 16;
			auto opcode = words[at] & 0xffff;
			if (!size || size > words.size() - at) fail("invalid shader module");
			const auto* args = words.data() + at + 1;
			if (opcode == opImport && size >= 3) {
				std::string name;
				size_t end = 0;
				if (Indium::readSpirvLiteralString(words, at + 2, at + size, name, end) && name == "GLSL.std.450") {
					glslImports.insert(args[0]);
				}
			} else if (opcode == opEntry && size >= 4) {
				std::string name;
				size_t first = 0;
				if (Indium::readSpirvLiteralString(words, at + 3, at + size, name, first) && name == entryName) {
					entry = args[1];
					entryOffset = at;
					interface.insert(words.begin() + first, words.begin() + at + size);
				}
			} else if (opcode == opTypeFloat && size == 3 && args[1] == 32) {
				floatType = args[0];
			} else if (opcode == opTypeInt && size == 4 && args[1] == 32 && args[2] == 0) {
				uintType = args[0];
			} else if (opcode == opTypeVector && size == 4) {
				vectors[args[0]] = args[2];
			} else if (opcode == opTypePointer && size == 4) {
				pointees[args[0]] = args[2];
				pointers[{ args[1], args[2] }] = args[0];
			} else if (opcode == opVariable && size >= 4) {
				variables.emplace(args[1], Variable { args[0], args[2] });
			} else if (opcode == opDecorate && size >= 3) {
				if (args[1] == noPerspective) noPerspectiveVariables.insert(args[0]);
				if (size == 4 && args[1] == location) locations[args[0]] = args[2];
				if (size == 4 && args[1] == builtin && args[2] == position) positionVariables.insert(args[0]);
			} else if (opcode == opMemberDecorate && size == 5 && args[2] == builtin && args[3] == position) {
				positionMembers[args[0]] = args[1];
			}
			at += size;
		}
		if (!entry) fail("shader entry point is missing");
	}

	static void fail(const char* reason) {
		throw std::runtime_error(std::string("Perspective pull interpolation: ") + reason);
	}

	bool isInterpolation(uint32_t op, uint32_t size, const uint32_t* args) const {
		return op == opExtInst && size >= 6 && glslImports.count(args[2]) && args[3] >= 76 && args[3] <= 78;
	}

	uint32_t type(uint32_t variable) const { return pointees.at(variables.at(variable).pointer); }

	static void emit(Words& words, uint32_t opcode, std::initializer_list<uint32_t> args) {
		words.push_back(((args.size() + 1) << 16) | opcode);
		words.insert(words.end(), args);
	}

	uint32_t pointer(Words& declarations, uint32_t storage, uint32_t type) {
		auto [found, inserted] = pointers.try_emplace({ storage, type }, bound);
		if (inserted) {
			emit(declarations, opTypePointer, { bound++, storage, type });
		}
		return found->second;
	}

	void divide(Words& code, uint32_t type, uint32_t result, uint32_t numerator, uint32_t denominator) {
		if (auto vector = vectors.find(type); vector != vectors.end()) {
			auto splat = bound++;
			code.insert(code.end(), { ((3 + vector->second) << 16) | opConstruct, type, splat });
			code.insert(code.end(), vector->second, denominator);
			denominator = splat;
		}
		emit(code, opFDiv, { type, result, numerator, denominator });
	}

	template<typename Rewrite>
	Words rewrite(uint32_t extra, const Words& decorations, const Words& declarations, Rewrite instruction) {
		Words result(words.begin(), words.begin() + 5);
		bool annotated = false, declared = false, inEntry = false;
		for (size_t at = 5; at < words.size();) {
			auto size = words[at] >> 16;
			auto op = words[at] & 0xffff;
			const auto* args = words.data() + at + 1;
			if (!annotated && op >= opTypeVoid && op <= 39) {
				result.insert(result.end(), decorations.begin(), decorations.end());
				annotated = true;
			}
			if (op == opFunction) {
				inEntry = args[1] == entry;
				if (!declared) {
					result.insert(result.end(), declarations.begin(), declarations.end());
					declared = true;
				}
			} else if (op == opFunctionEnd) {
				inEntry = false;
			}
			if (at == entryOffset) {
				result.push_back(((size + 1) << 16) | op);
				result.insert(result.end(), args, args + size - 1);
				result.push_back(extra);
			} else if (!inEntry || !instruction(result, op, size, args)) {
				result.insert(result.end(), args - 1, args + size - 1);
			}
			at += size;
		}
		result[3] = bound;
		return result;
	}
};

}

bool Indium::rewritePerspectivePullInterpolation(std::vector<uint32_t>& vertexWords, const std::string& vertexEntry,
	std::vector<uint32_t>& fragmentWords, const std::string& fragmentEntry, uint32_t maxLocations) {
	// Perspective interpolation is the quotient of two screen-linear interpolants.
	// Carry the numerator and reciprocal W separately so both are evaluated at the requested position.
	Stage fragment(fragmentWords, fragmentEntry);
	std::unordered_set<uint32_t> inputs;
	for (size_t at = 5; at < fragmentWords.size();) {
		auto size = fragmentWords[at] >> 16;
		const auto* args = fragmentWords.data() + at + 1;
		if (fragment.isInterpolation(fragmentWords[at] & 0xffff, size, args)
			&& fragment.interface.count(args[4]) && fragment.locations.count(args[4])
			&& !fragment.noPerspectiveVariables.count(args[4])) {
			inputs.insert(args[4]);
		}
		at += size;
	}
	if (inputs.empty()) return false;
	if (vertexWords.empty()) Stage::fail("the driver workaround requires an ordinary vertex stage");
	Stage vertex(vertexWords, vertexEntry);

	std::unordered_set<uint32_t> occupied;
	std::unordered_map<uint32_t, uint32_t> vertexOutputs;
	for (auto id: vertex.interface) {
		if (auto loc = vertex.locations.find(id); loc != vertex.locations.end() && vertex.variables.at(id).storage == output) {
			vertexOutputs.emplace(loc->second, id);
			occupied.insert(loc->second);
		}
	}
	for (auto id: fragment.interface) {
		if (auto loc = fragment.locations.find(id); loc != fragment.locations.end() && fragment.variables.at(id).storage == input) {
			occupied.insert(loc->second);
		}
	}
	uint32_t extraLocation = 0;
	while (occupied.count(extraLocation)) ++extraLocation;
	if (extraLocation >= maxLocations) Stage::fail("no location for reciprocal clip W");

	std::vector<uint32_t> adjustedOutputs;
	for (auto id: inputs) {
		auto partner = vertexOutputs.find(fragment.locations.at(id));
		if (partner == vertexOutputs.end()) Stage::fail("missing vertex output");
		adjustedOutputs.push_back(partner->second);
	}

	uint32_t clip = 0, clipType = 0, clipMember = UINT32_MAX;
	for (auto id: vertex.interface) {
		auto var = vertex.variables.at(id);
		if (var.storage != output) continue;
		auto type = vertex.type(id);
		if (vertex.positionVariables.count(id)) {
			clip = id;
			clipType = type;
			break;
		}
		if (auto member = vertex.positionMembers.find(type); member != vertex.positionMembers.end()) {
			clip = id;
			clipMember = member->second;
			break;
		}
	}
	if (!clip || !vertex.floatType || !fragment.floatType) Stage::fail("missing clip position or float type");

	Words vd, vt, fd, ft;
	auto vPointer = vertex.pointer(vt, output, vertex.floatType);
	auto vAux = vertex.bound++, vOne = vertex.bound++, vInt = vertex.uintType;
	Stage::emit(vd, opDecorate, { vAux, location, extraLocation });
	Stage::emit(vt, opConstant, { vertex.floatType, vOne, 0x3f800000 });
	uint32_t clipPointer = 0, memberIndex = 0;
	if (clipMember != UINT32_MAX) {
		for (const auto& [id, width]: vertex.vectors) {
			if (width != 4) continue;
			for (size_t at = 5; at < vertexWords.size(); at += vertexWords[at] >> 16) {
				if ((vertexWords[at] & 0xffff) == opTypeVector && vertexWords[at + 1] == id
					&& vertexWords[at + 2] == vertex.floatType) clipType = id;
			}
		}
		if (!clipType) Stage::fail("missing float4 clip position");
		if (!vInt) {
			vInt = vertex.bound++;
			Stage::emit(vt, opTypeInt, { vInt, 32, 0 });
		}
		clipPointer = vertex.pointer(vt, output, clipType);
		memberIndex = vertex.bound++;
		Stage::emit(vt, opConstant, { vInt, memberIndex, clipMember });
	}
	Stage::emit(vt, opVariable, { vPointer, vAux, output });

	auto fPointer = fragment.pointer(ft, input, fragment.floatType);
	auto fAux = fragment.bound++;
	Stage::emit(fd, opDecorate, { fAux, location, extraLocation });
	Stage::emit(fd, opDecorate, { fAux, noPerspective });
	for (auto id: inputs) Stage::emit(fd, opDecorate, { id, noPerspective });
	Stage::emit(ft, opVariable, { fPointer, fAux, input });

	auto newVertex = vertex.rewrite(vAux, vd, vt, [&](Words& code, uint32_t op, uint32_t, const uint32_t*) {
		if (op != opReturn) return false;
		auto pointer = clip;
		if (clipPointer) {
			pointer = vertex.bound++;
			Stage::emit(code, opAccessChain, { clipPointer, pointer, clip, memberIndex });
		}
		auto positionValue = vertex.bound++, w = vertex.bound++, inverseW = vertex.bound++;
		Stage::emit(code, opLoad, { clipType, positionValue, pointer });
		Stage::emit(code, opExtract, { vertex.floatType, w, positionValue, 3 });
		Stage::emit(code, opFDiv, { vertex.floatType, inverseW, vOne, w });
		Stage::emit(code, opStore, { vAux, inverseW });
		for (auto id: adjustedOutputs) {
			auto type = vertex.type(id);
			auto value = vertex.bound++, numerator = vertex.bound++;
			Stage::emit(code, opLoad, { type, value, id });
			vertex.divide(code, type, numerator, value, w);
			Stage::emit(code, opStore, { id, numerator });
		}
		Stage::emit(code, opReturn, {});
		return true;
	});
	auto newFragment = fragment.rewrite(fAux, fd, ft, [&](Words& code, uint32_t op, uint32_t size, const uint32_t* args) {
		bool interpolate = fragment.isInterpolation(op, size, args);
		bool load = op == opLoad && size >= 4;
		if ((!interpolate && !load) || !inputs.count(args[interpolate ? 4 : 2])) return false;
		auto numerator = fragment.bound++, inverseW = fragment.bound++;
		code.push_back((size << 16) | op);
		code.insert(code.end(), { args[0], numerator });
		code.insert(code.end(), args + 2, args + size - 1);
		if (interpolate) {
			code.push_back((size << 16) | op);
			code.insert(code.end(), { fragment.floatType, inverseW, args[2], args[3], fAux });
			code.insert(code.end(), args + 5, args + size - 1);
		} else {
			Stage::emit(code, opLoad, { fragment.floatType, inverseW, fAux });
		}
		fragment.divide(code, args[0], args[1], numerator, inverseW);
		return true;
	});
	vertexWords.swap(newVertex);
	fragmentWords.swap(newFragment);
	return true;
}
