// Copyright (C) 2026 Lubos Dolezel

#include <iridium/iridium.hpp>
#include <iridium/spirv.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

bool checkShape(const std::vector<uint32_t>& words, Iridium::FunctionType type, bool earlyReturn) {
	size_t setOutputs = 0, emitTasks = 0, returns = 0;
	size_t firstSet = words.size(), firstStore = words.size();
	std::unordered_set<uint32_t> outputPointers;
	for (size_t i = 5; i < words.size();) {
		const uint16_t opcode = words[i] & 0xffff;
		const uint16_t count = words[i] >> 16;
		if (count == 0 || i + count > words.size()) return false;
		if (opcode == static_cast<uint16_t>(Iridium::SPIRV::Opcode::Variable) && count >= 4
			&& words[i + 3] == static_cast<uint32_t>(Iridium::SPIRV::StorageClass::Output)) {
			outputPointers.insert(words[i + 2]);
		} else if (opcode == static_cast<uint16_t>(Iridium::SPIRV::Opcode::AccessChain)
			&& count >= 4 && outputPointers.count(words[i + 3])) {
			outputPointers.insert(words[i + 2]);
		} else if (opcode == static_cast<uint16_t>(Iridium::SPIRV::Opcode::SetMeshOutputsEXT)) {
			++setOutputs;
			firstSet = std::min(firstSet, i);
		} else if (opcode == static_cast<uint16_t>(Iridium::SPIRV::Opcode::EmitMeshTasksEXT)) {
			++emitTasks;
		} else if (opcode == static_cast<uint16_t>(Iridium::SPIRV::Opcode::Return)) {
			++returns;
		} else if (opcode == static_cast<uint16_t>(Iridium::SPIRV::Opcode::Store) && count >= 3
			&& outputPointers.count(words[i + 1])) {
			firstStore = std::min(firstStore, i);
		}
		i += count;
	}
	if (type == Iridium::FunctionType::Object) return emitTasks == 1 && returns == 0;
	return setOutputs == 1 && firstSet < firstStore && returns == 1 && (!earlyReturn || returns == 1);
}

bool translate(const std::vector<char>& data, const char* entry, const std::filesystem::path& outputDirectory,
	Iridium::FunctionType expected, bool earlyReturn = false) {
	Iridium::OutputInfo info;
	size_t size = 0;
	std::string error;
	void* output = Iridium::translateLinked(data.data(), data.size(), entry, {}, size, info, &error);
	if (!output) {
		std::cerr << entry << ": " << error << '\n';
		return false;
	}
	const auto found = info.functionInfos.find(entry);
	std::vector<uint32_t> words(static_cast<uint32_t*>(output), static_cast<uint32_t*>(output) + size / sizeof(uint32_t));
	const bool valid = found != info.functionInfos.end() && found->second.type == expected
		&& checkShape(words, expected, earlyReturn);
	std::ofstream file(outputDirectory / (std::string(entry) + ".spv"), std::ios::binary);
	file.write(static_cast<const char*>(output), size);
	std::free(output);
	return valid;
}

std::vector<char> read(const char* path) {
	std::ifstream input(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(input), {} };
}

}

int main(int argc, char** argv) {
	if (argc != 4 || !Iridium::init()) return 2;
	auto data = read(argv[1]);
	for (const char* entry: { "obj", "meshFromPayload", "meshOnly", "meshLines", "meshPoints" }) {
		const auto expected = std::string(entry) == "obj" ? Iridium::FunctionType::Object : Iridium::FunctionType::Mesh;
		if (!translate(data, entry, argv[3], expected)) return 1;
	}
	auto extra = read(argv[2]);
	if (!translate(extra, "extra", argv[3], Iridium::FunctionType::Mesh)) return 1;
	if (!translate(extra, "earlyReturn", argv[3], Iridium::FunctionType::Mesh, true)) return 1;
}
