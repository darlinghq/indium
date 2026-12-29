// Copyright (C) 2026 Lubos Dolezel

#include <indium/library.private.hpp>
#include <indium/spirv-scan.private.hpp>

#include <algorithm>
#include <stdexcept>
#include <unordered_set>

void Indium::rewriteMetalLodQueries(std::vector<uint32_t>& words, PrivateLibrary::FunctionInfoMap& functions) {
	constexpr uint32_t entryPoint = 15, typeVoid = 19, function = 54, functionEnd = 56, functionCall = 57, variable = 59,
		load = 61, decorate = 71, sampledImage = 86, queryLod = 105;
	constexpr uint32_t bindingDecoration = 33, descriptorSetDecoration = 34, fragmentSet = 1;
	constexpr size_t headerWords = 5;
	if (words.size() < headerWords) return;

	struct SampledImage {
		uint32_t type, image, sampler;
	};
	std::unordered_map<uint32_t, SampledImage> sampled;
	std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> loads;
	std::unordered_map<uint32_t, uint32_t> globalTypes, bindings, sets;
	std::unordered_map<uint32_t, uint32_t> replacements;
	bool hasQueries = false;
	uint32_t nextBinding = 1;
	bool hasFunctions = false;
	for (size_t at = headerWords; at < words.size();) {
		auto count = words[at] >> 16;
		auto op = words[at] & 0xffff;
		if (count == 0 || count > words.size() - at) return;
		const auto* args = words.data() + at + 1;
		if (op == decorate && count == 4) {
			if (args[1] == bindingDecoration) {
				bindings[args[0]] = args[2];
				if (args[2] == UINT32_MAX) return;
				nextBinding = std::max(nextBinding, args[2] + 1);
			}
			if (args[1] == descriptorSetDecoration) sets[args[0]] = args[2];
		} else if (op == function) {
			hasFunctions = true;
		} else if (op == variable && count >= 4 && !hasFunctions) {
			globalTypes[args[1]] = args[0];
		} else if (op == load && count >= 4) {
			loads[args[1]] = { args[0], args[2] };
		} else if (op == sampledImage && count == 5) {
			sampled[args[1]] = { args[0], args[2], args[3] };
		} else if (op == queryLod && count == 5) {
			hasQueries = true;
		}
		at += count;
	}
	if (!hasQueries) return;

	std::vector<uint32_t> result(words.begin(), words.begin() + headerWords);
	std::map<uint32_t, uint32_t> newBindings;
	std::unordered_set<uint32_t> unsupportedFunctions;
	std::unordered_map<uint32_t, std::vector<uint32_t>> callees;
	uint32_t bound = words[3];
	// The sampler variables that an entry point uses without describing them as a scalar sampler
	std::unordered_set<uint32_t> unmatched;
	for (size_t at = headerWords; at < words.size();) {
		auto count = words[at] >> 16;
		if ((words[at] & 0xffff) == entryPoint && count >= 4) {
			std::string name;
			size_t firstInterface;
			if (!readSpirvLiteralString(words, at + 3, at + count, name, firstInterface)) return;
			auto info = functions.find(name);
			for (size_t i = firstInterface; info != functions.end() && i < at + count; ++i) {
				auto binding = bindings.find(words[i]);
				if (binding == bindings.end()) continue;
				const auto& descriptions = info->second.bindings;
				if (std::none_of(descriptions.begin(), descriptions.end(), [&](const auto& description) {
					return description.type == BindingType::Sampler && description.internalIndex == binding->second && description.arrayLength == 1;
				})) {
					unmatched.insert(words[i]);
				}
			}
		}
		at += count;
	}
	for (const auto& [id, combined]: sampled) {
		auto sampler = loads.find(combined.sampler);
		if (sampler == loads.end()) continue;
		auto resource = sampler->second.second;
		if (!globalTypes.count(resource) || !bindings.count(resource) || !sets.count(resource) || sets.at(resource) != fragmentSet) continue;
		// Defer assigning a new binding until an actual query uses this sampled image.
		if (!unmatched.count(resource)) replacements[id] = resource;
	}
	uint32_t currentFunction = 0;
	for (size_t at = headerWords; at < words.size();) {
		auto count = words[at] >> 16;
		auto opcode = words[at] & 0xffff;
		if (opcode == function && count == 5) {
			currentFunction = words[at + 2];
		} else if (opcode == functionEnd) {
			currentFunction = 0;
		} else if (opcode == functionCall && count >= 4) {
			callees[currentFunction].push_back(words[at + 3]);
		} else if (opcode == queryLod && count == 5) {
			auto found = replacements.find(words[at + 3]);
			if (found == replacements.end()) {
				unsupportedFunctions.insert(currentFunction);
			} else if (!newBindings.count(found->second)) {
				newBindings.emplace(found->second, bound++);
			}
		}
		at += count;
	}

	if (!unsupportedFunctions.empty()) {
		for (size_t at = headerWords; at < words.size(); at += words[at] >> 16) {
			auto count = words[at] >> 16;
			if ((words[at] & 0xffff) != entryPoint || count < 4) continue;
			std::string name;
			size_t firstInterface;
			if (!readSpirvLiteralString(words, at + 3, at + count, name, firstInterface)) return;
			auto info = functions.find(name);
			if (info == functions.end()) continue;
			std::unordered_set<uint32_t> visited;
			std::vector<uint32_t> pending { words[at + 2] };
			while (!pending.empty()) {
				auto id = pending.back();
				pending.pop_back();
				if (!visited.insert(id).second) continue;
				if (unsupportedFunctions.count(id)) {
					info->second.lodQuerySamplerUnavailable = true;
					break;
				}
				if (auto calls = callees.find(id); calls != callees.end()) {
					pending.insert(pending.end(), calls->second.begin(), calls->second.end());
				}
			}
		}
	}

	auto emit = [&](uint32_t op, std::initializer_list<uint32_t> operands) {
		result.push_back(((operands.size() + 1) << 16) | op);
		result.insert(result.end(), operands);
	};
	if (newBindings.empty()) return;
	std::map<uint32_t, uint32_t> queryBindingIndices;
	for (const auto& [original, _]: newBindings) {
		if (nextBinding == UINT32_MAX) throw std::runtime_error("No binding left for the Metal texture LOD sampler");
		queryBindingIndices.emplace(original, nextBinding++);
	}
	bool decorated = false;
	bool declared = false;
	for (size_t at = headerWords; at < words.size();) {
		auto count = words[at] >> 16;
		auto op = words[at] & 0xffff;
		const auto* args = words.data() + at + 1;
		if (!decorated && op >= typeVoid && op <= 39) {
			for (const auto& [original, replacement]: newBindings) {
				emit(decorate, { replacement, bindingDecoration, queryBindingIndices.at(original) });
				emit(decorate, { replacement, descriptorSetDecoration, fragmentSet });
			}
			decorated = true;
		}
		if (!declared && op == function) {
			for (const auto& [original, replacement]: newBindings) {
				emit(variable, { globalTypes.at(original), replacement, 0 }); // UniformConstant
			}
			declared = true;
		}
		if (op == entryPoint && count >= 4) {
			std::string name;
			size_t firstInterface;
			if (!readSpirvLiteralString(words, at + 3, at + count, name, firstInterface)) return;
			auto info = functions.find(name);
			std::vector<uint32_t> additional;
			for (size_t i = firstInterface; info != functions.end() && i < at + count; ++i) {
				auto replacement = newBindings.find(words[i]);
				if (replacement == newBindings.end()) continue;
				auto originalBinding = bindings.at(words[i]);
				auto& descriptions = info->second.bindings;
				auto original = std::find_if(descriptions.begin(), descriptions.end(), [&](const auto& binding) {
					return binding.type == BindingType::Sampler && binding.internalIndex == originalBinding && binding.arrayLength == 1;
				});
				if (original == descriptions.end()) {
					throw std::runtime_error("Metal texture LOD requires a scalar sampler descriptor");
				}
				auto copy = *original;
				copy.internalIndex = queryBindingIndices.at(words[i]);
				descriptions.push_back(copy);
				info->second.lodQuerySamplerBindings.insert(copy.internalIndex);
				additional.push_back(replacement->second);
			}
			result.push_back(((count + additional.size()) << 16) | op);
			result.insert(result.end(), args, args + count - 1);
			result.insert(result.end(), additional.begin(), additional.end());
		} else if (op == queryLod && count == 5 && replacements.count(args[2])) {
			const auto& combined = sampled.at(args[2]);
			auto original = replacements.at(args[2]);
			auto newSampler = bound++;
			auto newCombined = bound++;
			emit(load, { loads.at(combined.sampler).first, newSampler, newBindings.at(original) });
			emit(sampledImage, { combined.type, newCombined, combined.image, newSampler });
			emit(queryLod, { args[0], args[1], newCombined, args[3] });
		} else {
			result.insert(result.end(), words.begin() + at, words.begin() + at + count);
		}
		at += count;
	}
	result[3] = bound;
	words.swap(result);
}
