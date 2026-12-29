// Copyright (C) 2026 Lubos Dolezel

#include "../air-function-test.hpp"
#include "packed.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace {

using Color = std::array<float, 4>;
constexpr std::array<unsigned, 4> bits10 { 10, 10, 10, 2 };
constexpr std::array<unsigned, 4> bits565 { 5, 6, 5, 0 };

float half(float value) {
	return static_cast<float>(static_cast<_Float16>(value));
}

uint32_t mask(unsigned bits) {
	return (1u << bits) - 1;
}

Color unpack(uint32_t code, const std::array<unsigned, 4>& bits, bool narrow) {
	Color result { 0, 0, 0, 1 };
	unsigned offset = 0;
	for (size_t c = 0; c < bits.size() && bits[c]; ++c) {
		auto limit = mask(bits[c]);
		auto value = float((code >> offset) & limit) / limit;
		result[c] = narrow ? half(value) : value;
		offset += bits[c];
	}
	return result;
}

uint32_t pack(Color color, const std::array<unsigned, 4>& bits, bool narrow) {
	uint32_t code = 0;
	unsigned offset = 0;
	for (size_t c = 0; c < bits.size() && bits[c]; ++c) {
		auto value = narrow ? half(color[c]) : color[c];
		auto normalized = std::isnan(value) ? 0.0f : std::clamp(value, 0.0f, 1.0f);
		code |= uint32_t(std::nearbyint(normalized * mask(bits[c]))) << offset;
		offset += bits[c];
	}
	return code;
}

}

int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		auto library = gpu.library(packed_metallib, packed_metallib_len);
		// Exhaust 565 words and cover all codes in each of the four 10a2 fields.
		std::vector<uint32_t> codes(65536);
		for (uint32_t i = 0; i < codes.size(); ++i) codes[i] = i;
		for (uint32_t i = 0; i <= 1023; ++i) {
			codes.push_back(i);
			codes.push_back(i << 10);
			codes.push_back(i << 20);
			codes.push_back(i | (i << 10) | (i << 20) | ((i & 3) << 30));
		}
		auto unpacked = gpu.dispatch(library, "unpack", codes.data(), codes.size() * sizeof(uint32_t),
			codes.size() * 4 * sizeof(Color), codes.size(), 32);
		const auto* values = static_cast<const Color*>(unpacked->contents());
		std::vector<Color> colors(values, values + codes.size() * 4);
		for (size_t i = 0; i < codes.size(); ++i) {
			for (unsigned mode = 0; mode < 4; ++mode) {
				auto want = unpack(codes[i], mode < 2 ? bits10 : bits565, mode & 1);
				// A half result may keep more precision than a half has (NVIDIA's driver does not always round it).
				const float tolerance = mode & 1 ? 1.0f / 2048 : 0.000001f;
				for (size_t c = 0; c < want.size(); ++c) {
					if (!(std::abs(colors[i * 4 + mode][c] - want[c]) <= tolerance)) {
						std::fprintf(stderr, "unpack word %08x mode %u component %zu: got %g, expected %g\n",
							codes[i], mode, c, colors[i * 4 + mode][c], want[c]);
						throw std::runtime_error("packed color unpack readback differs");
					}
				}
			}
		}

		colors.push_back({ -3, 2, NAN, NAN });
		colors.push_back({ NAN, -1, 4, 2 });
		colors.push_back({ NAN, NAN, NAN, NAN });
		for (unsigned limit: { 3u, 31u, 63u, 1023u }) {
			for (unsigned i = 0; i < limit; ++i) {
				float midpoint = (i + 0.5f) / limit;
				colors.push_back({ midpoint, midpoint, midpoint, midpoint });
			}
		}
		auto packed = gpu.dispatch(library, "pack", colors.data(), colors.size() * sizeof(Color),
			colors.size() * 4 * sizeof(uint32_t), colors.size(), 32);
		const auto* words = static_cast<const uint32_t*>(packed->contents());
		for (size_t i = 0; i < colors.size(); ++i) {
			for (unsigned mode = 0; mode < 4; ++mode) {
				auto want = pack(colors[i], mode < 2 ? bits10 : bits565, mode & 1);
				if (i < codes.size() * 4 && mode == i % 4) {
					want = mode < 2 ? codes[i / 4] : codes[i / 4] & 0xffff;
				}
				if (words[i * 4 + mode] != want) {
					std::fprintf(stderr, "pack input %zu mode %u: got %08x, expected %08x\n", i, mode, words[i * 4 + mode], want);
					throw std::runtime_error("packed color pack readback differs");
				}
			}
		}
		std::puts("PASS 565 words, 10a2 channel codes, round trips, clamp, ties and NaN");
	});
}
