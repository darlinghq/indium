// Copyright (C) 2026 Lubos Dolezel

#include <iridium/iridium.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

const std::vector<Iridium::LinkedFunction> noLinked;

std::vector<uint8_t> readFile(const char* path) {
	std::ifstream stream(path, std::ios::binary);
	if (!stream) {
		std::fprintf(stderr, "could not open %s\n", path);
		std::exit(1);
	}
	return std::vector<uint8_t>((std::istreambuf_iterator<char>(stream)), {});
}

void check(bool value, const char* message) {
	if (!value) {
		std::fprintf(stderr, "%s\n", message);
		std::exit(1);
	}
}

void refused(const std::vector<uint8_t>& input, size_t size, Iridium::TranslationLimits limits,
	const char* expected = nullptr) {
	size_t outputSize = 1;
	Iridium::OutputInfo info;
	std::string error;
	void* output = Iridium::translateLinked(input.data(), size, "add_arrays", noLinked,
		outputSize, info, &error, &limits);
	check(output == nullptr && outputSize == 0 && !error.empty(),
		"limited or malformed translation returned a partial result");
	if (expected) {
		check(error.find(expected) != std::string::npos, error.c_str());
	}
}

// Translates one entry function, or with no name the whole library.
bool translates(const std::vector<uint8_t>& input, const std::string& entry,
	const Iridium::TranslationLimits& limits, Iridium::OutputInfo* outputInfo = nullptr) {
	size_t outputSize = 0;
	Iridium::OutputInfo info;
	std::string error;
	void* output = entry.empty()
		? Iridium::translate(input.data(), input.size(), outputSize, info, &error, &limits)
		: Iridium::translateLinked(input.data(), input.size(), entry, noLinked, outputSize, info, &error, &limits);
	check((output != nullptr) == error.empty(), "translation did not give either a module or an error");
	if (output && outputInfo) {
		*outputInfo = info;
	}
	std::free(output);
	return output != nullptr;
}

// The least instruction budget a translation succeeds with.
uint64_t instructionsNeeded(const std::vector<uint8_t>& input, const std::string& entry) {
	Iridium::TranslationLimits limits;
	uint64_t low = 0, high = limits.instructions;
	while (low + 1 < high) {
		limits.instructions = low + (high - low) / 2;
		(translates(input, entry, limits) ? high : low) = limits.instructions;
	}
	return high;
}

// Each function has a budget of its own: a library passes with less than its functions need together.
void budgetIsPerFunction(const std::vector<uint8_t>& library) {
	Iridium::OutputInfo info;
	check(translates(library, "", Iridium::TranslationLimits(), &info), "the library of many functions did not translate");
	check(info.functionInfos.size() > 2, "the library has too few functions for this check");
	uint64_t largest = 0, sum = 0;
	for (const auto& [name, function]: info.functionInfos) {
		const uint64_t needed = instructionsNeeded(library, name);
		largest = std::max(largest, needed);
		sum += needed;
	}
	const uint64_t whole = instructionsNeeded(library, "");
	std::fprintf(stderr, "instructions: largest function %llu, library %llu, sum of functions %llu\n",
		static_cast<unsigned long long>(largest), static_cast<unsigned long long>(whole),
		static_cast<unsigned long long>(sum));
	check(whole < sum / 2, "the functions of a library share one budget");
}

}

int main(int argc, char** argv) {
	check(argc == 4, "usage: translation-limits input.metallib output.spv many-functions.metallib");
	const auto input = readFile(argv[1]);
	check(input.size() >= 88, "could not read the Metal library fixture");
	check(Iridium::init(), "could not initialize Iridium");

	Iridium::TranslationLimits defaults;
	auto limits = defaults;
	limits.steps = 0;
	refused(input, input.size(), limits, "translation limit exceeded: steps at Metal library function table");

	limits = defaults;
	limits.nestingDepth = 0;
	refused(input, input.size(), limits, "translation limit exceeded: nesting depth at AIR call graph");

	limits = defaults;
	limits.types = 0;
	refused(input, input.size(), limits, "translation limit exceeded: types at SPIR-V type declaration");

	limits = defaults;
	limits.instructions = 0;
	refused(input, input.size(), limits, "translation limit exceeded: instructions at AIR instructions");

	limits = defaults;
	limits.totalBytes = 0;
	refused(input, input.size(), limits, "translation limit exceeded: total bytes at Metal library input");

	limits = defaults;
	limits.outputBytes = 4;
	refused(input, input.size(), limits, "translation limit exceeded: output bytes at SPIR-V output");

	uint32_t cancelled = 1;
	limits = defaults;
	limits.cancelFlag = &cancelled;
	refused(input, input.size(), limits, "translation cancelled at Metal library input");

	for (size_t i = 0; i < 64; ++i) {
		// a copy of the exact size, so that AddressSanitizer sees a read past the end
		const std::vector<uint8_t> truncated(input.begin(), input.begin() + input.size() * i / 64);
		refused(truncated, truncated.size(), defaults);
	}

	// bytes after the size the header gives are not part of the library
	auto padded = input;
	padded.resize(input.size() + 4096, 0xa5);
	check(translates(padded, "add_arrays", defaults), "a library followed by other data was refused");
	refused(input, input.size() - 1, defaults, "shorter than the size in its header");

	// Random changes to what Iridium itself reads, all but the bitcode, end in an error or in a translation. LLVM's
	// bitcode reader can still crash on damaged bitcode, so that part is left as it is.
	uint64_t bitcodeOffset = 0, bitcodeSize = 0;
	std::memcpy(&bitcodeOffset, &input[72], sizeof(bitcodeOffset));
	std::memcpy(&bitcodeSize, &input[80], sizeof(bitcodeSize));
	uint32_t random = 0x6d2b79f5;
	for (size_t i = 0; i < 2000; ++i) {
		size_t position;
		do {
			random = random * 1664525u + 1013904223u;
			position = (random >> 8) % input.size();
		} while (position >= bitcodeOffset && position - bitcodeOffset < bitcodeSize);
		auto corrupted = input;
		corrupted[position] ^= static_cast<uint8_t>(random >> 24) | 1;
		translates(corrupted, "add_arrays", defaults);
	}

	// an error LLVM reports about the bitcode comes back; by default LLVM would end the process
	auto damaged = input;
	std::fill(damaged.begin() + bitcodeOffset + bitcodeSize / 2, damaged.begin() + bitcodeOffset + bitcodeSize, 0xff);
	refused(damaged, damaged.size(), defaults, "Failed to parse LLVM bitcode");

	budgetIsPerFunction(readFile(argv[3]));

	size_t outputSize = 0;
	Iridium::OutputInfo info;
	std::string error;
	void* output = Iridium::translateLinked(input.data(), input.size(), "add_arrays", noLinked,
		outputSize, info, &error);
	check(output && outputSize >= 20 && error.empty(), "translation after failures did not succeed");
	std::ofstream outputStream(argv[2], std::ios::binary);
	outputStream.write(static_cast<const char*>(output), outputSize);
	check(outputStream.good(), "could not write translated SPIR-V");
	std::free(output);
	Iridium::finit();
	return 0;
}
