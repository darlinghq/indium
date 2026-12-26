// Copyright (C) 2026 Lubos Dolezel
//
// Distributed under the terms in the LICENSE file at the root of this repository.

// What the kernels of shadersrc/storage-as-words.metal compute, in C++ on the same bytes. Metal's memory is little-endian
// like the hosts this runs on.
#pragma once
#include <cstdint>
#include <cstring>

static constexpr size_t threadCount = 16;

struct Block {
	uint8_t bytes[16];
};

static Block inputOf(size_t thread) {
	Block block;
	for (size_t i = 0; i < 16; ++i)
		block.bytes[i] = static_cast<uint8_t>(thread * 37 + i * 11 + 5);
	return block;
}

static uint32_t indexOf(size_t thread) {
	return static_cast<uint32_t>(thread * 7 % 16);
}

static Block fromWords(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
	uint32_t words[4] = { a, b, c, d };
	Block block;
	std::memcpy(&block, words, 16);
	return block;
}

static Block expectedParts(size_t thread) {
	auto in = inputOf(thread);
	auto index = indexOf(thread);
	uint16_t half;
	uint32_t word;
	std::memcpy(&half, in.bytes + index / 2 * 2, 2);
	std::memcpy(&word, in.bytes + index / 4 * 4, 4);
	return fromWords(in.bytes[index], half, word, in.bytes[15 - index]);
}

static Block expectedWrites(size_t thread) {
	auto block = inputOf(thread);
	auto index = indexOf(thread);
	uint16_t half = static_cast<uint16_t>(0xbe00 + thread);
	block.bytes[index] = static_cast<uint8_t>(0xa0 + thread);
	std::memcpy(block.bytes + (index / 2 + 3) % 8 * 2, &half, 2);
	return block;
}

static Block expectedSwap(size_t thread) {
	auto block = inputOf(thread);
	auto i = indexOf(thread) % 2;
	uint64_t taken, other;
	std::memcpy(&taken, block.bytes + i * 8, 8);
	std::memcpy(&other, block.bytes + (1 - i) * 8, 8);
	other += 1;
	std::memcpy(block.bytes + i * 8, &other, 8);
	block.bytes[(1 - i) * 8] = static_cast<uint8_t>(taken);
	return block;
}

static Block expectedTables(size_t thread) {
	static const uint8_t bytes[4][8] = { { 1, 2, 3 }, { 4, 5, 6, 7, 8, 9, 10, 11 }, { 0 }, { 200, 201 } };
	static const float numbers[3][4] = { { 0.5f }, { 1.5f, -2.5f, 3.5f, 1e20f }, { 0.25f, 0.125f } };
	static const int16_t shorts[3][4] = { { -1 }, { 2, -3, 4, -5 }, { 30000, -30000 } };
	auto i = indexOf(thread);
	float values[4] = { static_cast<float>(bytes[i % 4][thread % 8]), numbers[i % 3][thread % 4],
		static_cast<float>(shorts[i % 3][thread % 4]), 1.0f };
	Block block;
	std::memcpy(&block, values, 16);
	return block;
}

static Block expectedBefore(size_t thread) {
	auto in = inputOf(thread);
	auto next = in.bytes + (1 + indexOf(thread) % 3) * 4;
	uint16_t half;
	uint32_t word;
	std::memcpy(&half, next - 2, 2);
	std::memcpy(&word, next - 4, 4);
	return fromWords(next[-1], next[-3], half, word);
}

struct Case {
	const char* kernel;
	Block (*expected)(size_t thread);
};

static const Case cases[] = {
	{ "read_parts", expectedParts },
	{ "write_parts", expectedWrites },
	{ "swap_longs", expectedSwap },
	{ "read_tables", expectedTables },
	{ "read_before", expectedBefore },
};
