// Copyright (C) 2026 Lubos Dolezel
//
// Distributed under the terms in the LICENSE file at the root of this repository.
#include <metal_stdlib>
using namespace metal;

union Block {
	uint4 words;
	ushort halves[8];
	uchar bytes[16];
	float4 numbers;
	ulong longs[2];
};

// Reads the storage of a vector as smaller elements, whose index is only known at run time.
kernel void read_parts(device uint4* out [[buffer(0)]], constant uint4* in [[buffer(1)]],
	constant uint* index [[buffer(2)]], uint tid [[thread_position_in_grid]]) {
	Block block;
	block.words = in[tid];
	out[tid] = uint4(block.bytes[index[tid]], block.halves[index[tid] / 2], as_type<uint>(block.numbers[index[tid] / 4]),
		block.bytes[15 - index[tid]]);
}

// Swaps two 64-bit parts, one read and one written through a variable index.
kernel void swap_longs(device uint4* out [[buffer(0)]], constant uint4* in [[buffer(1)]],
	constant uint* index [[buffer(2)]], uint tid [[thread_position_in_grid]]) {
	Block block;
	block.words = in[tid];
	uint i = index[tid] % 2;
	ulong taken = block.longs[i];
	block.longs[i] = block.longs[1 - i] + 1;
	block.bytes[(1 - i) * 8] = uchar(taken);
	out[tid] = block.words;
}

// Replaces one byte and one half of a vector, and must leave the bytes around them alone.
kernel void write_parts(device uint4* out [[buffer(0)]], constant uint4* in [[buffer(1)]],
	constant uint* index [[buffer(2)]], uint tid [[thread_position_in_grid]]) {
	Block block;
	block.words = in[tid];
	block.bytes[index[tid]] = uchar(0xa0 + tid);
	block.halves[(index[tid] / 2 + 3) % 8] = ushort(0xbe00 + tid);
	out[tid] = block.words;
}

// Tables with rows that are not filled: the compiler gives their contents the type of a structure.
constant uchar byteTable[4][8] = { { 1, 2, 3 }, { 4, 5, 6, 7, 8, 9, 10, 11 }, { 0 }, { 200, 201 } };
constant float numberTable[3][4] = { { 0.5f }, { 1.5f, -2.5f, 3.5f, 1e20f }, { 0.25f, 0.125f } };
constant short shortTable[3][4] = { { -1 }, { 2, -3, 4, -5 }, { 30000, -30000 } };

kernel void read_tables(device float4* out [[buffer(0)]], constant uint* index [[buffer(2)]],
	uint tid [[thread_position_in_grid]]) {
	uint i = index[tid];
	out[tid] = float4(byteTable[i % 4][tid % 8], numberTable[i % 3][tid % 4], shortTable[i % 3][tid % 4], 1.0f);
}

// Reads bytes in front of an element whose index is only known at run time: the offsets from it are negative.
kernel void read_before(device uint4* out [[buffer(0)]], constant uint4* in [[buffer(1)]],
	constant uint* index [[buffer(2)]], uint tid [[thread_position_in_grid]]) {
	uint words[4] = { in[tid].x, in[tid].y, in[tid].z, in[tid].w };
	thread uchar* next = reinterpret_cast<thread uchar*>(&words[1 + index[tid] % 3]);
	out[tid] = uint4(next[-1], next[-3], *reinterpret_cast<thread ushort*>(next - 2), *reinterpret_cast<thread uint*>(next - 4));
}
