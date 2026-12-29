#include <indium/library.private.hpp>

#include <unordered_map>

namespace {
	constexpr size_t headerWords = 5;
	constexpr uint32_t version1_4 = 0x00010400;

	constexpr uint32_t opExtension = 10, opEntryPoint = 15, opExecutionMode = 16, opCapability = 17, opTypePointer = 32,
		opFunction = 54, opFunctionEnd = 56, opVariable = 59, opLoad = 61, opStore = 62,
		opCopyMemory = 63, opCopyMemorySized = 64,
		opDecorate = 71, opMemberDecorate = 72;
	constexpr uint32_t decorationBuiltIn = 11, storageClassInput = 1, storageClassOutput = 3, storageClassPrivate = 6;

	struct FeatureDescription {
		uint32_t capability;
		const char* extension;
		std::unordered_set<uint32_t> builtins;
		std::unordered_set<uint32_t> executionModes;
		std::unordered_set<uint32_t> decorations;
		std::unordered_set<uint32_t> opcodes;
	};

	FeatureDescription describe(Indium::StageIOFeature feature) {
		switch (feature) {
			case Indium::StageIOFeature::StencilExport:
				return { 5013, "SPV_EXT_shader_stencil_export", { 5014 }, { 5027 }, {}, {} };
			case Indium::StageIOFeature::Layer:
				return { 69, nullptr, { 9 }, {}, {}, {} };
			case Indium::StageIOFeature::ViewportIndex:
				return { 70, nullptr, { 10 }, {}, {}, {} };
			case Indium::StageIOFeature::ClipDistance:
				return { 32, nullptr, { 3 }, {}, {}, {} };
			case Indium::StageIOFeature::SampleRateShading:
				return { 35, nullptr, { 18 }, {}, { 17 }, {} };
			case Indium::StageIOFeature::PrimitiveId:
				return { 2, nullptr, { 7 }, {}, {}, {} };
			case Indium::StageIOFeature::DrawParameters:
				return { 4427, nullptr, { 4424, 4425 }, {}, {}, {} };
			case Indium::StageIOFeature::PostDepthCoverage:
				return { 4447, "SPV_KHR_post_depth_coverage", {}, { 4446 }, {}, {} };
			case Indium::StageIOFeature::Barycentric:
				return { 5284, "SPV_KHR_fragment_shader_barycentric", { 5286, 5287 }, {}, {}, {} };
			case Indium::StageIOFeature::PixelInterlock:
				return { 5378, "SPV_EXT_fragment_shader_interlock", {}, { 5366 }, {}, { 5364, 5365 } };
			case Indium::StageIOFeature::SampleInterlock:
				return { 5363, "SPV_EXT_fragment_shader_interlock", {}, { 5368 }, {}, { 5364, 5365 } };
		}
		return {};
	}

	// The literal string operand that starts at `first`, and where the words after it start.
	std::string literalString(const uint32_t* words, size_t first, size_t limit, size_t& end) {
		std::string text;
		size_t at = first;
		for (; at < limit; ++at) {
			bool terminated = false;
			for (int byte = 0; byte < 4; ++byte) {
				char c = static_cast<char>((words[at] >> (8 * byte)) & 0xff);
				if (c == 0) {
					terminated = true;
					break;
				}
				text.push_back(c);
			}
			if (terminated) {
				++at;
				break;
			}
		}
		end = at;
		return text;
	}
};

namespace {
	struct FeatureAnalysis {
		FeatureDescription description;
		std::unordered_set<uint32_t> privateVariables;
		std::unordered_set<uint32_t> decoratedVariables;
		std::unordered_set<uint32_t> decoratedStructs;
		std::unordered_set<uint32_t> interfaceVariables;
		std::unordered_set<uint32_t> entryFunctions;
		std::unordered_map<uint32_t, uint32_t> interfacePointees;
		std::unordered_map<uint32_t, uint32_t> variableTypes;
		std::unordered_set<std::string> functions;
	};

	bool analyze(const uint32_t* words, size_t wordCount, Indium::StageIOFeature feature, FeatureAnalysis& analysis) {
		if (wordCount < headerWords) return false;
		analysis.description = describe(feature);
		bool declared = false;
		for (size_t at = headerWords; at < wordCount;) {
			uint32_t count = words[at] >> 16;
			uint32_t opcode = words[at] & 0xffff;
			if (count == 0 || at + count > wordCount) return false;
			if (opcode == opCapability && count == 2 && words[at + 1] == analysis.description.capability) {
				declared = true;
			} else if (opcode == opDecorate && count >= 3) {
				if (count == 4 && words[at + 2] == decorationBuiltIn
					&& analysis.description.builtins.count(words[at + 3])) {
					analysis.privateVariables.insert(words[at + 1]);
				}
				if (analysis.description.decorations.count(words[at + 2])) {
					analysis.decoratedVariables.insert(words[at + 1]);
				}
			} else if (opcode == opMemberDecorate && count >= 4) {
				if (count == 5 && words[at + 3] == decorationBuiltIn
					&& analysis.description.builtins.count(words[at + 4])) {
					return false;
				}
				if (analysis.description.decorations.count(words[at + 3])) {
					analysis.decoratedStructs.insert(words[at + 1]);
				}
			}
			at += count;
		}
		if (!declared) return false;

		for (size_t at = headerWords; at < wordCount;) {
			uint32_t count = words[at] >> 16;
			uint32_t opcode = words[at] & 0xffff;
			if (opcode == opTypePointer && count == 4
				&& (words[at + 2] == storageClassInput || words[at + 2] == storageClassOutput)) {
				analysis.interfacePointees[words[at + 1]] = words[at + 3];
			} else if (opcode == opVariable && count >= 4
				&& (words[at + 3] == storageClassInput || words[at + 3] == storageClassOutput)) {
				uint32_t variable = words[at + 2];
				uint32_t type = words[at + 1];
				if (analysis.privateVariables.count(variable)) analysis.variableTypes[variable] = type;
				auto pointee = analysis.interfacePointees.find(type);
				if (analysis.privateVariables.count(variable) || analysis.decoratedVariables.count(variable)
					|| (pointee != analysis.interfacePointees.end() && analysis.decoratedStructs.count(pointee->second))) {
					analysis.interfaceVariables.insert(variable);
				}
			}
			at += count;
		}
		for (uint32_t variable: analysis.privateVariables) {
			auto type = analysis.variableTypes.find(variable);
			if (type == analysis.variableTypes.end() || analysis.interfacePointees.count(type->second) == 0) return false;
		}

		std::unordered_map<uint32_t, std::string> entryNames;
		bool relevantMode = false;
		bool inFunctions = false;
		for (size_t at = headerWords; at < wordCount;) {
			uint32_t count = words[at] >> 16;
			uint32_t opcode = words[at] & 0xffff;
			inFunctions = inFunctions || opcode == opFunction;
			if (opcode == opEntryPoint && count >= 4) {
				size_t interface = 0;
				auto name = literalString(words, at + 3, at + count, interface);
				entryNames[words[at + 2]] = name;
				if (feature == Indium::StageIOFeature::PrimitiveId && words[at + 1] == 3) return false;
				for (size_t i = interface; i < at + count; ++i) {
					if (analysis.interfaceVariables.count(words[i])) analysis.functions.insert(name);
				}
			} else if (opcode == opExecutionMode && count >= 3
				&& analysis.description.executionModes.count(words[at + 2])) {
				relevantMode = true;
				analysis.entryFunctions.insert(words[at + 1]);
				auto entry = entryNames.find(words[at + 1]);
				if (entry != entryNames.end()) analysis.functions.insert(entry->second);
			} else if (inFunctions && opcode != opLoad && opcode != opStore
				&& opcode != opCopyMemory && opcode != opCopyMemorySized) {
				for (size_t i = at + 1; i < at + count; ++i) {
					if (analysis.privateVariables.count(words[i])) return false;
				}
			}
			at += count;
		}
		return !analysis.interfaceVariables.empty() || relevantMode;
	}
}

uint32_t Indium::spirvDeclaredStageIOFeatures(const uint32_t* words, size_t wordCount) {
	if (wordCount < headerWords) return 0;
	uint32_t result = 0;
	for (size_t at = headerWords; at < wordCount;) {
		uint32_t count = words[at] >> 16;
		uint32_t opcode = words[at] & 0xffff;
		if (count == 0 || at + count > wordCount) return 0;
		if (opcode == opCapability && count == 2) {
			for (StageIOFeature feature: { StageIOFeature::StencilExport, StageIOFeature::Layer,
				StageIOFeature::ViewportIndex, StageIOFeature::ClipDistance, StageIOFeature::SampleRateShading,
				StageIOFeature::PrimitiveId, StageIOFeature::DrawParameters, StageIOFeature::PostDepthCoverage,
				StageIOFeature::Barycentric, StageIOFeature::PixelInterlock, StageIOFeature::SampleInterlock }) {
				if (words[at + 1] == describe(feature).capability) result |= stageIOFeatureBit(feature);
			}
		}
		at += count;
	}
	return result;
}

bool Indium::spirvStageIOFeatureFunctions(const uint32_t* words, size_t wordCount, StageIOFeature feature,
		std::unordered_set<std::string>& functions) {
	FeatureAnalysis analysis;
	if (!analyze(words, wordCount, feature, analysis)) return false;
	functions.insert(analysis.functions.begin(), analysis.functions.end());
	return true;
}

bool Indium::spirvWithoutStageIOFeature(std::vector<uint32_t>& words, StageIOFeature feature,
		std::unordered_set<std::string>& functions) {
	FeatureAnalysis analysis;
	if (!analyze(words.data(), words.size(), feature, analysis)) return false;

	const bool listsPrivate = words[1] >= version1_4;
	bool keepSharedExtension = false;
	if (feature == StageIOFeature::PixelInterlock || feature == StageIOFeature::SampleInterlock) {
		const uint32_t otherCapability = feature == StageIOFeature::PixelInterlock ? 5363 : 5378;
		for (size_t at = headerWords; at < words.size();) {
			const uint32_t count = words[at] >> 16;
			const uint32_t opcode = words[at] & 0xffff;
			if (opcode == opCapability && count == 2 && words[at + 1] == otherCapability) {
				keepSharedExtension = true;
				break;
			}
			at += count;
		}
	}
	uint32_t bound = words[3];
	std::unordered_map<uint32_t, uint32_t> privatePointers;
	std::vector<uint32_t> result(words.begin(), words.begin() + headerWords);
	result.reserve(words.size() + 4 * analysis.privateVariables.size());
	bool inFeatureEntry = false;
	for (size_t at = headerWords; at < words.size();) {
		uint32_t count = words[at] >> 16;
		uint32_t opcode = words[at] & 0xffff;
		auto first = words.begin() + at;
		at += count;

		if (opcode == opCapability && count == 2 && first[1] == analysis.description.capability) continue;
		if (analysis.description.extension && opcode == opExtension && !keepSharedExtension) {
			size_t end = 0;
			if (literalString(words.data(), at - count + 1, at, end) == analysis.description.extension) continue;
		}
		if (opcode == opExecutionMode && count >= 3 && analysis.description.executionModes.count(first[2])) continue;
		if (opcode == opFunction && count >= 3) inFeatureEntry = analysis.entryFunctions.count(first[2]);
		if (analysis.description.opcodes.count(opcode) && inFeatureEntry) continue;
		if (opcode == opFunctionEnd) inFeatureEntry = false;
		if (opcode == opDecorate && count >= 3) {
			if (analysis.privateVariables.count(first[1])) continue;
			if (analysis.decoratedVariables.count(first[1]) && analysis.description.decorations.count(first[2])) continue;
		}
		if (opcode == opMemberDecorate && count >= 4 && analysis.decoratedStructs.count(first[1])
			&& analysis.description.decorations.count(first[3])) continue;
		if (opcode == opTypePointer && count == 4 && first[2] == storageClassPrivate) {
			privatePointers.emplace(first[3], first[1]);
		}
		if (opcode == opEntryPoint && !listsPrivate && !analysis.privateVariables.empty()) {
			size_t interface = 0;
			literalString(words.data(), at - count + 3, at, interface);
			size_t start = result.size();
			result.insert(result.end(), first, words.begin() + interface);
			for (size_t i = interface; i < at; ++i) {
				if (!analysis.privateVariables.count(words[i])) result.push_back(words[i]);
			}
			result[start] = static_cast<uint32_t>(result.size() - start) << 16 | opcode;
			continue;
		}
		if (opcode == opVariable && count >= 4 && analysis.privateVariables.count(first[2])) {
			uint32_t pointee = analysis.interfacePointees[first[1]];
			auto pointer = privatePointers.find(pointee);
			if (pointer == privatePointers.end()) {
				uint32_t id = bound++;
				result.insert(result.end(), { 4u << 16 | opTypePointer, id, storageClassPrivate, pointee });
				pointer = privatePointers.emplace(pointee, id).first;
			}
			size_t start = result.size();
			result.insert(result.end(), first, first + count);
			result[start + 1] = pointer->second;
			result[start + 3] = storageClassPrivate;
			continue;
		}
		result.insert(result.end(), first, first + count);
	}
	result[3] = bound;
	words.swap(result);
	functions.insert(analysis.functions.begin(), analysis.functions.end());
	return true;
}

bool Indium::spirvWithoutStencilExport(std::vector<uint32_t>& words, std::unordered_set<std::string>& writers) {
	return spirvWithoutStageIOFeature(words, StageIOFeature::StencilExport, writers);
}
