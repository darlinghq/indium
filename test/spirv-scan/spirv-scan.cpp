// scanSpirv() on modules built by hand, and on inputs that are not modules: sizes that are not whole words, headers
// that are not one, instructions that do not fit. Each input is in a buffer of exactly its size, so that a read or
// write past it is a fault under a sanitizer.

#include <indium/spirv-scan.private.hpp>

#include <cstdio>
#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

using Words = std::vector<uint32_t>;

constexpr uint32_t magic = 0x07230203;

uint32_t op(uint32_t opcode, uint32_t count) {
	return (count << 16) | opcode;
}

// "main" as the words of a literal string
const Words mainName { 0x6e69616d, 0 };

Words header(uint32_t version = 0x00010500) {
	return { magic, version, 0, 100, 0 };
}

void append(Words& words, std::initializer_list<uint32_t> more) {
	words.insert(words.end(), more.begin(), more.end());
}

// scans `words` as bytes in a buffer of exactly `length` bytes
std::optional<Indium::SpirvScan> scanBytes(const Words& words, size_t length) {
	std::vector<uint8_t> exact(length);
	if (length) {
		std::memcpy(exact.data(), words.data(), std::min(length, words.size() * sizeof(uint32_t)));
	}
	return Indium::scanSpirv(exact.data(), exact.size());
}

std::optional<Indium::SpirvScan> scan(const Words& words) {
	return scanBytes(words, words.size() * sizeof(uint32_t));
}

// A module with one fragment entry point "main" (id 6) that lists the variables `interface`. The ids are: 1 float,
// 2 an image of floats (2D, `depth`), 3 the sampled image of it, 4 a pointer to `3` (or to `2` with
// `sampledImage` false), 5 a variable of it with Binding `binding`, 7 a vec4 of floats, 8 a pointer to it for
// Input, 9 an Input variable at Location 2.
Words module(bool sampledImage, uint32_t depth, uint32_t binding, std::initializer_list<uint32_t> interface) {
	Words words = header();
	append(words, { op(22, 3), 1, 32 });
	append(words, { op(25, 9), 2, 1, 1, depth, 0, 0, 1, 0 });
	append(words, { op(27, 3), 3, 2 });
	append(words, { op(32, 4), 4, 0, sampledImage ? 3u : 2u });
	append(words, { op(59, 4), 4, 5, 0 });
	append(words, { op(23, 4), 7, 1, 4 });
	append(words, { op(32, 4), 8, 1, 7 });
	append(words, { op(59, 4), 8, 9, 1 });
	append(words, { op(71, 4), 5, 33, binding });
	append(words, { op(71, 4), 9, 30, 2 });
	append(words, { op(15, static_cast<uint32_t>(3 + mainName.size() + interface.size())), 4, 6 });
	words.insert(words.end(), mainName.begin(), mainName.end());
	words.insert(words.end(), interface.begin(), interface.end());
	return words;
}

} // namespace

int main() {
	// inputs that are not modules
	{
		auto good = module(true, 0, 3, { 5, 9 });
		const size_t length = good.size() * sizeof(uint32_t);
		report(scan(good).has_value(), "a module is scanned");
		report(!scanBytes(good, length + 1), "a size that is not a whole number of words is refused");
		report(!scanBytes(good, length - 3), "a size one word short, off by a byte, is refused");
		report(!scanBytes(good, 7), "7 bytes are refused");
		report(!scanBytes(good, 4), "4 bytes are refused");
		report(!scanBytes(good, 19), "19 bytes are refused");
		report(!scanBytes(good, 0), "no bytes are refused");
		report(!Indium::scanSpirv(nullptr, length), "no data is refused");
		auto wrongMagic = good;
		wrongMagic[0] = 0x03022307;
		report(!scan(wrongMagic), "the wrong magic number is refused");
		report(scan(header()).has_value(), "a module of just a header is scanned");
	}

	// instructions that do not fit
	{
		auto zero = header();
		append(zero, { 0 });
		report(!scan(zero), "an instruction of no words is refused");
		auto past = header();
		append(past, { op(59, 9), 1 });
		report(!scan(past), "an instruction that runs past the end is refused");
		auto short1 = header();
		append(short1, { op(15, 3), 4, 6 });
		report(!scan(short1), "an entry point with no name is refused");
		auto unterminated = header();
		append(unterminated, { op(15, 5), 4, 6, 0x41414141, 0x42424242 });
		report(!scan(unterminated), "an entry point name with no terminator is refused");
	}

	// what is read
	{
		auto result = scan(module(true, 0, 3, { 5, 9 }));
		auto entry = result ? result->entryPoints.find({ 4, "main" }) : decltype(result->entryPoints.end()) {};
		bool found = result && entry != result->entryPoints.end();
		report(found, "the entry point is found by execution model and name");
		if (found) {
			auto image = entry->second.images.find(3);
			report(image != entry->second.images.end() && image->second.sampledType == "float" && image->second.dim == 1 &&
					image->second.depth == 0 && !image->second.arrayed && !image->second.multisampled,
				"the image type behind a sampled image type is found by binding");
			auto input = entry->second.inputTypes.find(2);
			report(input != entry->second.inputTypes.end() && input->second == "float4", "an input type is found by location");
			report(result->version == 0x00010500 && result->moduleImages.count(3) == 1, "the version and the module's images are kept");
		}
	}
	{
		auto result = scan(module(false, 1, 3, { 5 }));
		auto entry = result ? result->entryPoints.find({ 4, "main" }) : decltype(result->entryPoints.end()) {};
		bool found = result && entry != result->entryPoints.end() && entry->second.images.count(3) == 1;
		report(found && entry->second.images.at(3).depth == 1, "a variable of an image type (no sampled image) is found, with its depth flag");
	}
	{
		// from SPIR-V 1.4 the interface lists the variable, before it does not
		auto result = scan(module(true, 0, 3, {}));
		auto entry = result ? result->entryPoints.find({ 4, "main" }) : decltype(result->entryPoints.end()) {};
		report(result && entry != result->entryPoints.end() && entry->second.images.empty() && result->moduleImages.count(3) == 1,
			"a variable that the interface does not list is in the module's images only");
	}
	{
		// two variables at one binding that are of different images: left out
		auto words = module(true, 0, 3, { 5, 10 });
		auto result = scan(words);
		report(result && result->moduleImages.count(3) == 1, "one variable at a binding is kept");
		Words conflict = module(true, 0, 3, { 5, 10 });
		// variable 10 of a pointer to a depth image, at the same binding
		append(conflict, { op(25, 9), 11, 1, 1, 1, 0, 0, 1, 0 });
		append(conflict, { op(32, 4), 12, 0, 11 });
		append(conflict, { op(59, 4), 12, 10, 0 });
		append(conflict, { op(71, 4), 10, 33, 3 });
		auto conflicted = scan(conflict);
		auto entry = conflicted ? conflicted->entryPoints.find({ 4, "main" }) : decltype(conflicted->entryPoints.end()) {};
		report(conflicted && conflicted->moduleImages.count(3) == 0 && entry != conflicted->entryPoints.end() && entry->second.images.count(3) == 0,
			"a binding of two different images is left out");
	}

	return failures ? 1 : 0;
}
