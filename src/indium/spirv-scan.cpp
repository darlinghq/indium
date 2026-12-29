#include <indium/spirv-scan.private.hpp>

#include <cstring>
#include <set>
#include <unordered_set>

namespace {
	constexpr uint32_t spirvMagic = 0x07230203;
	constexpr size_t spirvHeaderWords = 5;
	constexpr uint32_t opCapability = 17;
	constexpr uint32_t opEntryPoint = 15;
	constexpr uint32_t opTypeBool = 20;
	constexpr uint32_t opTypeInt = 21;
	constexpr uint32_t opTypeFloat = 22;
	constexpr uint32_t opTypeVector = 23;
	constexpr uint32_t opTypeMatrix = 24;
	constexpr uint32_t opTypeImage = 25;
	constexpr uint32_t opTypeSampledImage = 27;
	constexpr uint32_t opTypeArray = 28;
	constexpr uint32_t opTypePointer = 32;
	constexpr uint32_t opFunction = 54;
	constexpr uint32_t opFunctionEnd = 56;
	constexpr uint32_t opFunctionCall = 57;
	constexpr uint32_t opVariable = 59;
	constexpr uint32_t opDecorate = 71;
	constexpr uint32_t storageClassUniformConstant = 0;
	constexpr uint32_t storageClassInput = 1;
	constexpr uint32_t decorationLocation = 30;
	constexpr uint32_t decorationBinding = 33;

	// Vulkan assigns a feature bit to each family of core subgroup instructions.
	VkSubgroupFeatureFlags subgroupOperation(uint32_t opcode, uint32_t groupOperation) {
		if (opcode == 333) return VK_SUBGROUP_FEATURE_BASIC_BIT; // Elect
		if (opcode >= 334 && opcode <= 336) return VK_SUBGROUP_FEATURE_VOTE_BIT;
		if (opcode >= 337 && opcode <= 344) return VK_SUBGROUP_FEATURE_BALLOT_BIT;
		if (opcode == 345 || opcode == 346) return VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
		if (opcode == 347 || opcode == 348) return VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT;
		if (opcode >= 349 && opcode <= 364) {
			return VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | (groupOperation == 3 ? VK_SUBGROUP_FEATURE_CLUSTERED_BIT : 0);
		}
		if (opcode == 365 || opcode == 366) return VK_SUBGROUP_FEATURE_QUAD_BIT;
		return 0;
	}

	struct VectorType {
		uint32_t componentType;
		uint32_t componentCount;
	};

	struct MatrixType {
		uint32_t columnType;
		uint32_t columnCount;
	};

	struct RawImage {
		uint32_t sampledType;
		uint32_t dim;
		uint32_t depth;
		uint32_t arrayed;
		uint32_t multisampled;
		uint32_t sampled;
		uint32_t format;
	};

	struct Pointer {
		uint32_t storageClass;
		uint32_t pointee;
	};

	struct Variable {
		uint32_t type;
		uint32_t storageClass;
	};

	const char* intScalarName(uint32_t width, uint32_t signedness) {
		if (signedness > 1) {
			return nullptr;
		}
		switch (width) {
			case 8: return signedness ? "char" : "uchar";
			case 16: return signedness ? "short" : "ushort";
			case 32: return signedness ? "int" : "uint";
			case 64: return signedness ? "long" : "ulong";
			default: return nullptr;
		}
	}

	// The MSL name of a scalar, vector or matrix type, empty for any other.
	std::string valueTypeName(
		uint32_t typeId,
		const std::unordered_map<uint32_t, std::string>& scalars,
		const std::unordered_map<uint32_t, VectorType>& vectors,
		const std::unordered_map<uint32_t, MatrixType>& matrices
	) {
		if (auto scalar = scalars.find(typeId); scalar != scalars.end()) {
			return scalar->second;
		}
		if (auto vector = vectors.find(typeId); vector != vectors.end()) {
			auto scalar = scalars.find(vector->second.componentType);
			if (vector->second.componentCount < 2 || vector->second.componentCount > 4 || scalar == scalars.end()) {
				return {};
			}
			return scalar->second + std::to_string(vector->second.componentCount);
		}
		if (auto matrix = matrices.find(typeId); matrix != matrices.end()) {
			auto column = vectors.find(matrix->second.columnType);
			if (matrix->second.columnCount < 2 || matrix->second.columnCount > 4 || column == vectors.end() ||
				column->second.componentCount < 2 || column->second.componentCount > 4) {
				return {};
			}
			auto scalar = scalars.find(column->second.componentType);
			if (scalar == scalars.end() || (scalar->second != "float" && scalar->second != "half")) {
				return {};
			}
			return scalar->second + std::to_string(matrix->second.columnCount) + "x" + std::to_string(column->second.componentCount);
		}
		return {};
	}
}

bool Indium::readSpirvLiteralString(const std::vector<uint32_t>& words, size_t first, size_t limit, std::string& text, size_t& end) {
	text.clear();
	for (size_t at = first; at < limit; ++at) {
		for (int byte = 0; byte < 4; ++byte) {
			char c = static_cast<char>((words[at] >> (8 * byte)) & 0xff);
			if (c == '\0') {
				end = at + 1;
				return true;
			}
			text.push_back(c);
		}
	}
	end = limit;
	return false;
}

std::optional<Indium::SpirvScan> Indium::scanSpirv(const void* data, size_t length) {
	if (!data || length % sizeof(uint32_t) != 0 || length < spirvHeaderWords * sizeof(uint32_t)) {
		return std::nullopt;
	}
	const size_t wordCount = length / sizeof(uint32_t);
	std::vector<uint32_t> words(wordCount);
	std::memcpy(words.data(), data, wordCount * sizeof(uint32_t));
	if (words[0] != spirvMagic) {
		return std::nullopt;
	}

	SpirvScan scan;
	scan.version = words[1];

	std::unordered_map<uint32_t, std::string> scalars;
	std::unordered_map<uint32_t, VectorType> vectors;
	std::unordered_map<uint32_t, MatrixType> matrices;
	std::unordered_map<uint32_t, RawImage> images;
	std::unordered_map<uint32_t, uint32_t> imageOfSampledImage;
	std::unordered_map<uint32_t, uint32_t> elementOfArray;
	std::unordered_map<uint32_t, Pointer> pointers;
	std::unordered_map<uint32_t, Variable> variables;
	std::unordered_map<uint32_t, uint32_t> locations;
	std::unordered_map<uint32_t, uint32_t> bindings;
	std::map<std::pair<uint32_t, std::string>, std::vector<uint32_t>> interfaces;
	std::map<std::pair<uint32_t, std::string>, uint32_t> entryFunctions;
	std::unordered_map<uint32_t, VkSubgroupFeatureFlags> subgroupOperations;
	std::unordered_set<uint32_t> interpolationFunctions;
	std::unordered_set<uint32_t> glslImports;
	std::unordered_map<uint32_t, std::vector<uint32_t>> calls;
	bool hasSubgroupCapability = false;
	bool hasInterpolationCapability = false;
	uint32_t function = 0;

	for (size_t at = spirvHeaderWords; at < wordCount;) {
		const uint32_t count = words[at] >> 16;
		const uint32_t opcode = words[at] & 0xffff;
		if (count == 0 || at + count > wordCount) {
			return std::nullopt;
		}
		auto operation = function && hasSubgroupCapability ? subgroupOperation(opcode, count >= 5 ? words[at + 4] : 0) : 0;
		if (function && operation && count >= 3) {
			subgroupOperations[function] |= operation;
			auto type = words[at + 1];
			if (auto vector = vectors.find(type); vector != vectors.end()) {
				type = vector->second.componentType;
			}
			if (auto scalar = scalars.find(type); scalar != scalars.end()) {
				const auto& name = scalar->second;
				scan.usesSubgroupExtendedTypes |= name == "half" || name == "short" || name == "ushort"
					|| name == "char" || name == "uchar" || name == "long" || name == "ulong";
			}
		}
		switch (opcode) {
			case opCapability:
				if (count == 2) {
					auto capability = words[at + 1];
					scan.capabilities.insert(capability);
					hasSubgroupCapability |= capability >= 61 && capability <= 68;
					hasInterpolationCapability |= capability == 52;
				}
				break;
			case 11: // OpExtInstImport
				if (hasInterpolationCapability && count >= 3) {
					std::string name;
					size_t end;
					if (readSpirvLiteralString(words, at + 2, at + count, name, end) && name == "GLSL.std.450") {
						glslImports.insert(words[at + 1]);
					}
				}
				break;
			case 12: // OpExtInst
				if (function && count >= 6 && words[at + 4] >= 76 && words[at + 4] <= 78 && glslImports.count(words[at + 3])) {
					interpolationFunctions.insert(function);
				}
				break;
			case opEntryPoint: {
				if (count < 4) {
					return std::nullopt;
				}
				std::string name;
				size_t nameEnd = 0;
				if (!readSpirvLiteralString(words, at + 3, at + count, name, nameEnd)) {
					return std::nullopt;
				}
				auto key = std::make_pair(words[at + 1], std::move(name));
				if (hasSubgroupCapability || hasInterpolationCapability) entryFunctions[key] = words[at + 2];
				auto& ids = interfaces[key];
				ids.insert(ids.end(), words.begin() + nameEnd, words.begin() + at + count);
				break;
			}
			case opTypeBool:
				if (count == 2) {
					scalars[words[at + 1]] = "bool";
				}
				break;
			case opTypeInt:
				if (count == 4) {
					if (const char* name = intScalarName(words[at + 2], words[at + 3])) {
						scalars[words[at + 1]] = name;
					}
				}
				break;
			case opTypeFloat:
				if (count == 3 && words[at + 2] == 16) {
					scalars[words[at + 1]] = "half";
				} else if (count == 3 && words[at + 2] == 32) {
					scalars[words[at + 1]] = "float";
				}
				break;
			case opTypeVector:
				if (count == 4) {
					vectors[words[at + 1]] = { words[at + 2], words[at + 3] };
				}
				break;
			case opTypeMatrix:
				if (count == 4) {
					matrices[words[at + 1]] = { words[at + 2], words[at + 3] };
				}
				break;
			case opTypeImage:
				if (count >= 9) {
					images[words[at + 1]] = { words[at + 2], words[at + 3], words[at + 4], words[at + 5], words[at + 6], words[at + 7], words[at + 8] };
				}
				break;
			case opTypeArray:
				if (count == 4) {
					elementOfArray[words[at + 1]] = words[at + 2];
				}
				break;
			case opTypeSampledImage:
				if (count == 3) {
					imageOfSampledImage[words[at + 1]] = words[at + 2];
				}
				break;
			case opTypePointer:
				if (count == 4) {
					pointers[words[at + 1]] = { words[at + 2], words[at + 3] };
				}
				break;
			case opFunction:
				if ((hasSubgroupCapability || hasInterpolationCapability) && count >= 5) function = words[at + 2];
				break;
			case opFunctionEnd:
				function = 0;
				break;
			case opFunctionCall:
				if (function && count >= 4) calls[function].push_back(words[at + 3]);
				break;
			case opVariable:
				if (count >= 4) {
					variables[words[at + 2]] = { words[at + 1], words[at + 3] };
				}
				break;
			case opDecorate:
				if (count == 4 && words[at + 2] == decorationLocation) {
					locations[words[at + 1]] = words[at + 3];
				} else if (count == 4 && words[at + 2] == decorationBinding) {
					bindings[words[at + 1]] = words[at + 3];
				}
				break;
			default:
				break;
		}
		at += count;
	}

	// the image type of a variable with a Binding, by what it points to
	auto imageOf = [&](uint32_t variable) -> std::optional<SpirvImageType> {
		auto declared = variables.find(variable);
		if (declared == variables.end() || declared->second.storageClass != storageClassUniformConstant) {
			return std::nullopt;
		}
		auto pointer = pointers.find(declared->second.type);
		if (pointer == pointers.end()) {
			return std::nullopt;
		}
		uint32_t imageType = pointer->second.pointee;
		// an array of images (descriptor indexing) is declared by its element
		if (auto array = elementOfArray.find(imageType); array != elementOfArray.end()) {
			imageType = array->second;
		}
		if (auto sampled = imageOfSampledImage.find(imageType); sampled != imageOfSampledImage.end()) {
			imageType = sampled->second;
		}
		auto image = images.find(imageType);
		if (image == images.end()) {
			return std::nullopt;
		}
		SpirvImageType result;
		if (auto scalar = scalars.find(image->second.sampledType); scalar != scalars.end() &&
			(scalar->second == "float" || scalar->second == "half" || scalar->second == "int" || scalar->second == "uint")) {
			result.sampledType = scalar->second;
		}
		result.dim = image->second.dim;
		result.depth = image->second.depth;
		result.arrayed = image->second.arrayed == 1;
		result.multisampled = image->second.multisampled == 1;
		result.sampled = image->second.sampled;
		result.format = image->second.format;
		return result;
	};

	// adds the image of a binding to `table`; returns whether the binding already had another image there
	auto note = [](std::unordered_map<uint32_t, SpirvImageType>& table, uint32_t binding, const SpirvImageType& image) {
		auto [known, inserted] = table.emplace(binding, image);
		return !inserted && !(known->second == image);
	};

	for (const auto& [key, ids]: interfaces) {
		auto& entry = scan.entryPoints[key];
		if (!subgroupOperations.empty() || !interpolationFunctions.empty()) {
			std::unordered_set<uint32_t> visited;
			std::vector<uint32_t> pending { entryFunctions.at(key) };
			while (!pending.empty()) {
				auto function = pending.back();
				pending.pop_back();
				if (!visited.insert(function).second) continue;
				if (auto operations = subgroupOperations.find(function); operations != subgroupOperations.end()) {
					entry.subgroupOperations |= operations->second;
				}
				entry.usesExplicitInterpolation |= interpolationFunctions.count(function) != 0;
				if (auto callees = calls.find(function); callees != calls.end()) {
					pending.insert(pending.end(), callees->second.begin(), callees->second.end());
				}
			}
		}
		std::unordered_set<uint32_t> conflicting;
		for (uint32_t id: ids) {
			auto declared = variables.find(id);
			if (declared == variables.end()) {
				continue;
			}
			if (declared->second.storageClass == storageClassInput) {
				auto location = locations.find(id);
				auto pointer = pointers.find(declared->second.type);
				if (location == locations.end() || pointer == pointers.end() || pointer->second.storageClass != storageClassInput) {
					continue;
				}
				auto name = valueTypeName(pointer->second.pointee, scalars, vectors, matrices);
				if (!name.empty()) {
					entry.inputTypes[location->second] = std::move(name);
				}
			} else if (auto binding = bindings.find(id); binding != bindings.end()) {
				if (auto image = imageOf(id); image && note(entry.images, binding->second, *image)) {
					conflicting.insert(binding->second);
				}
			}
		}
		for (uint32_t binding: conflicting) {
			entry.images.erase(binding);
		}
	}

	std::unordered_set<uint32_t> conflicting;
	for (const auto& [id, binding]: bindings) {
		if (auto image = imageOf(id); image && note(scan.moduleImages, binding, *image)) {
			conflicting.insert(binding);
		}
	}
	for (uint32_t binding: conflicting) {
		scan.moduleImages.erase(binding);
	}
	return scan;
}
