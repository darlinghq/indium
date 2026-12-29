// Copyright (C) 2026 Lubos Dolezel

#include <indium/indium.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

enum class Encoding { Unorm, Snorm, Srgb, UnsignedFloat, SharedExponent };

struct Format {
	const char* name;
	Encoding encoding;
	std::array<unsigned, 4> widths;
};

// Same order as the AIR fixture. The reference uses the field definitions in MSL chapter 8.
constexpr Format formats[] {
	{ "unorm1x8", Encoding::Unorm, { 8 } }, { "snorm1x8", Encoding::Snorm, { 8 } },
	{ "unorm1x16", Encoding::Unorm, { 16 } }, { "snorm1x16", Encoding::Snorm, { 16 } },
	{ "unorm2x8", Encoding::Unorm, { 8, 8 } }, { "snorm2x8", Encoding::Snorm, { 8, 8 } },
	{ "unorm2x16", Encoding::Unorm, { 16, 16 } }, { "snorm2x16", Encoding::Snorm, { 16, 16 } },
	{ "unorm4x8", Encoding::Unorm, { 8, 8, 8, 8 } }, { "snorm4x8", Encoding::Snorm, { 8, 8, 8, 8 } },
	{ "unorm4x16", Encoding::Unorm, { 16, 16, 16, 16 } }, { "snorm4x16", Encoding::Snorm, { 16, 16, 16, 16 } },
	{ "unorm4x8.srgb", Encoding::Srgb, { 8, 8, 8, 8 } }, { "rgb10a2", Encoding::Unorm, { 10, 10, 10, 2 } },
	{ "rg11b10f", Encoding::UnsignedFloat, { 11, 11, 10 } }, { "rgb9e5", Encoding::SharedExponent, { 9, 9, 9 } },
};

struct Input {
	uint64_t word;
	std::array<float, 4> samples;
	std::array<uint32_t, 4> halfBits {};
};

struct Result {
	uint32_t lo, hi;
	std::array<float, 4> samples;
};

static_assert(sizeof(Input) == 40 && sizeof(Result) == 24);

constexpr Input cases[] {
	{ 0, { 0, 0, 0, 0 } },
	{ UINT64_MAX, { 1, -1, 0.25f, 0 } },
	// Exact ties in the normalized fields, including positive and negative SNORM.
	{ 0x80007fff80808080, { 0.5f, -0.5f, 0.5f, 0.5f } },
	{ 0x7fff80007f7f7f7f, { 2, -2, 0.75f, 1 } },
	{ 0xe0e0e0e04000c000, { -0.25f, 0.5f, -0.25f, -0.25f } },
	{ 0xdeadbeef40200b0a, { 0.003f, 0.004f, 0.2f, 0.25f } },
	{ 0x0102030400000001, { 0x1p-21f, 0x3p-21f, 0x3p-20f, 0x1p-24f } },
	// Both parities of the retained significand and a shared-exponent carry.
	{ 0x1234567880200801, { 1 + 0x1p-7f, 1 + 0x3p-7f, 1 + 0x1p-6f, 0.25f } },
	{ 0x00ff00ff41ffffff, { 511.5f / 512, 0.25f, 0.5f, 0 } },
	{ 0x123456787c3e07c0, { 65408, 65024, 64512, 0 } },
	{ 0x159c0f4aff00ff00, { INFINITY, -INFINITY, 0.125f, 1 } },
};

float half(float value) {
	return static_cast<float>(static_cast<_Float16>(value));
}

uint32_t packUnsignedFloat(float value, unsigned width) {
	const unsigned fractionBits = width - 5;
	const unsigned unit = 1u << fractionBits;
	const unsigned infinity = unit * 31;
	if (value <= 0) return 0;
	if (std::isinf(value)) return infinity;
	const int exponent = std::max(-14, std::ilogb(value));
	const float significand = std::ldexp(value, static_cast<int>(fractionBits) - exponent);
	const auto field = static_cast<unsigned>(std::nearbyint(significand)) + (exponent + 14) * unit;
	return std::min(field, infinity - 1);
}

float unpackUnsignedFloat(unsigned field, unsigned width) {
	const unsigned unit = 1u << (width - 5);
	const auto exponent = field / unit;
	const auto fraction = field % unit;
	if (exponent == 31) {
		return fraction ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
	}
	return std::ldexp(static_cast<float>(fraction + (exponent != 0 ? unit : 0)) / unit,
		std::max(1, static_cast<int>(exponent)) - 15);
}

uint64_t pack(const Format& format, std::array<float, 4> samples) {
	unsigned offset = 0;
	uint64_t word = 0;
	int exponent = 0;
	if (format.encoding == Encoding::SharedExponent) {
		for (auto& sample: samples) sample = std::clamp(sample, 0.0f, 65408.0f);
		const float largest = std::max({ samples[0], samples[1], samples[2] });
		if (largest > 0) {
			exponent = std::max(0, std::ilogb(largest) + 16);
			if (std::round(std::ldexp(largest, 24 - exponent)) == 512) ++exponent;
		}
		word = static_cast<uint64_t>(exponent) << 27;
	}
	for (unsigned i = 0; i < format.widths.size() && format.widths[i]; ++i) {
		const auto bits = format.widths[i];
		const unsigned mask = (1u << bits) - 1;
		unsigned field;
		switch (format.encoding) {
			case Encoding::UnsignedFloat:
				field = packUnsignedFloat(samples[i], bits);
				break;
			case Encoding::SharedExponent:
				field = static_cast<unsigned>(std::round(std::ldexp(samples[i], 24 - exponent)));
				break;
			case Encoding::Snorm:
				field = static_cast<int>(std::nearbyint(std::clamp(samples[i], -1.0f, 1.0f) * (mask >> 1))) & mask;
				break;
			case Encoding::Srgb:
				if (i < 3) {
					const double c = std::clamp(samples[i], 0.0f, 1.0f);
					const double nonlinear = c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
					field = static_cast<unsigned>(nonlinear * mask + 0.5);
					break;
				}
				[[fallthrough]];
			case Encoding::Unorm:
				field = static_cast<unsigned>(std::nearbyint(std::clamp(samples[i], 0.0f, 1.0f) * mask));
				break;
		}
		word |= static_cast<uint64_t>(field) << offset;
		offset += bits;
	}
	return word;
}

float decode(Encoding encoding, unsigned field, unsigned bits, unsigned exponent, unsigned lane) {
	const unsigned mask = (1u << bits) - 1;
	switch (encoding) {
		case Encoding::UnsignedFloat: return unpackUnsignedFloat(field, bits);
		case Encoding::SharedExponent: return std::ldexp(static_cast<float>(field), static_cast<int>(exponent) - 24);
		case Encoding::Snorm: {
			const auto signedField = field <= (mask >> 1) ? static_cast<int>(field)
				: static_cast<int>(field) - (1 << bits);
			return std::max(-1.0f, static_cast<float>(signedField) / (mask >> 1));
		}
		default: {
			const double c = static_cast<double>(field) / mask;
			return encoding != Encoding::Srgb || lane == 3 ? c
				: (c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
		}
	}
}

bool sameSample(float actual, float want, bool narrow) {
	if (std::isnan(want)) return std::isnan(actual);
	if (std::isinf(want)) return actual == want;
	if (!narrow) return std::abs(actual - want) <= 1e-6f;

	// An immediate widening may keep excess precision on lavapipe. Allow half
	// a binary16 ULP on the side of the rounded value on which the exact value lies.
	const float expected = half(want);
	if (std::isinf(expected)) return actual == expected;
	const float smaller = std::min(std::abs(want), std::abs(expected));
	const int exponent = smaller == 0 ? -14 : std::max(-14, std::ilogb(smaller));
	return std::abs(actual - expected) <= std::ldexp(0.5f, exponent - 10);
}

void run(Indium::Device& device, const char* path) {
	std::ifstream input(path, std::ios::binary);
	const std::vector<char> code((std::istreambuf_iterator<char>(input)), {});
	std::string error;
	auto library = device.newLibrary(code.data(), code.size(), &error);
	if (!library) throw std::runtime_error(error);
	auto pipeline = device.newComputePipelineState(library->newFunction("convert"));
	std::vector<Input> inputs(std::begin(cases), std::end(cases));
	for (auto& row: inputs) {
		for (size_t i = 0; i < row.samples.size(); ++i) {
			const auto sample = static_cast<_Float16>(row.samples[i]);
			uint16_t bits;
			std::memcpy(&bits, &sample, sizeof(bits));
			row.halfBits[i] = bits;
		}
	}
	auto in = device.newBuffer(inputs.data(), sizeof(cases), Indium::ResourceOptions::StorageModeShared);
	std::vector<Result> poison(std::size(cases) * std::size(formats) * 2);
	auto out = device.newBuffer(poison.data(), poison.size() * sizeof(Result), Indium::ResourceOptions::StorageModeShared);
	auto commands = device.newCommandQueue()->commandBuffer();
	auto encoder = commands->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setBuffer(out, 0, 0);
	encoder->setBuffer(in, 0, 1);
	encoder->dispatchThreadgroups({ std::size(cases), 1, 1 }, { 1, 1, 1 });
	encoder->endEncoding();
	commands->commit();
	commands->waitUntilCompleted();

	const auto* output = static_cast<const Result*>(out->contents());
	unsigned failures = 0;
	for (size_t row = 0; row < std::size(cases); ++row) {
		for (const auto& format: formats) {
			for (bool narrow: { false, true }) {
				auto samples = cases[row].samples;
				if (narrow) for (auto& sample: samples) sample = half(sample);
				const auto& result = *output++;
				const auto actual = (static_cast<uint64_t>(result.hi) << 32) | result.lo;
				const auto want = pack(format, samples);
				if (actual != want) {
					std::fprintf(stderr, "%s pack %s case %zu: %#llx != %#llx\n", format.name, narrow ? "half" : "float",
						row, static_cast<unsigned long long>(actual), static_cast<unsigned long long>(want));
					++failures;
				}
				unsigned offset = 0;
				for (unsigned i = 0; i < format.widths.size() && format.widths[i]; ++i) {
					const auto bits = format.widths[i];
					const auto field = (cases[row].word >> offset) & ((1u << bits) - 1);
					const float expected = decode(format.encoding, field, bits, (cases[row].word >> 27) & 31, i);
					if (!sameSample(result.samples[i], expected, narrow)) {
						std::fprintf(stderr, "%s unpack %s case %zu lane %u: %.9g != %.9g\n", format.name,
							narrow ? "half" : "float", row, i, result.samples[i], narrow ? half(expected) : expected);
						++failures;
					}
					offset += bits;
				}
			}
		}
	}
	if (failures) throw std::runtime_error("packed conversion mismatch");
	std::printf("PASS packed conversions for %zu formats, %zu cases and both precisions\n", std::size(formats), std::size(cases));
}

}

int main(int argc, char** argv) {
	if (argc != 2) return 2;
	Indium::init(nullptr, 0, false);
	int status = 0;
	{
		auto device = Indium::createSystemDefaultDevice();
		if (!device) {
			std::fprintf(stderr, "No Vulkan device\n");
			status = 1;
		} else {
			std::atomic<bool> polling { true };
			std::thread events([&] { while (polling) device->pollEvents(100000000); });
			try {
				run(*device, argv[1]);
			} catch (const std::exception& failure) {
				std::fprintf(stderr, "FAIL %s\n", failure.what());
				status = 1;
			}
			polling = false;
			events.join();
		}
	}
	Indium::finit();
	return status;
}
