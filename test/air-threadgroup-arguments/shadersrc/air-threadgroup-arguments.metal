// SPDX-FileCopyrightText: 2026 Lubos Dolezel
// SPDX-License-Identifier: MPL-2.0
//
// Kernels with threadgroup memory arguments. In each of them a buffer has the index of a threadgroup argument, which
// is an index of another table.
#include <metal_stdlib>
using namespace metal;

// the threadgroup's elements of x, in reverse order
kernel void reverse(device float* x [[buffer(0)]], threadgroup float* tmp [[threadgroup(0)]],
	uint i [[thread_position_in_threadgroup]], uint n [[threads_per_threadgroup]], uint g [[thread_position_in_grid]]) {
	tmp[i] = x[g];
	threadgroup_barrier(mem_flags::mem_threadgroup);
	x[g] = tmp[n - 1 - i];
}

// two arguments with elements of different sizes, declared out of index order: out[i] = 11 * (n - 1 - i)
kernel void pair(device uint* out [[buffer(0)]], threadgroup uint4* wide [[threadgroup(1)]],
	threadgroup uint* narrow [[threadgroup(0)]], uint i [[thread_position_in_threadgroup]],
	uint n [[threads_per_threadgroup]]) {
	wide[n - 1 - i] = uint4(i, i, i, i * 10);
	narrow[i] = i;
	threadgroup_barrier(mem_flags::mem_threadgroup);
	out[i] = wide[i].w + narrow[n - 1 - i];
}

struct Parameters {
	uint count;
	uint scale;
};

struct Sum {
	float total;
	uint2 range;
	float3 colour;
};

// a tree reduction over structures; the parameters are the buffer at the index of the threadgroup memory
kernel void reduce(constant Parameters& parameters [[buffer(0)]], device const float* in [[buffer(1)]],
	device float* out [[buffer(2)]], threadgroup Sum* sums [[threadgroup(0)]],
	uint i [[thread_position_in_threadgroup]], uint n [[threads_per_threadgroup]]) {
	float value = i < parameters.count ? in[i] * parameters.scale : 0;
	sums[i] = Sum { value, uint2(i, i + 1), float3(value, 2 * value, 3 * value) };
	for (uint step = 1; step < n; step *= 2) {
		threadgroup_barrier(mem_flags::mem_threadgroup);
		if (i % (2 * step) == 0 && i + step < n) {
			sums[i].total += sums[i + step].total;
			sums[i].range.y = sums[i + step].range.y;
			sums[i].colour += sums[i + step].colour;
		}
	}
	threadgroup_barrier(mem_flags::mem_threadgroup);
	if (i == 0) {
		out[0] = sums[0].total;
		out[1] = sums[0].range.x;
		out[2] = sums[0].range.y;
		out[3] = sums[0].colour.x;
		out[4] = sums[0].colour.y;
		out[5] = sums[0].colour.z;
	}
}

// bytes and shorts that the threads store next to each other, read back as words
kernel void bytes(device uint* out [[buffer(0)]], threadgroup uchar* memory [[threadgroup(0)]],
	uint i [[thread_position_in_threadgroup]], uint n [[threads_per_threadgroup]]) {
	memory[i] = uchar(i * 7 + 1);
	threadgroup_barrier(mem_flags::mem_threadgroup);
	if (i < n / 4) {
		out[i] = reinterpret_cast<threadgroup const uint*>(memory)[i];
	}
}

// vectors that are also read as an array of their components
kernel void components(device float* out [[buffer(0)]], threadgroup float4* memory [[threadgroup(0)]],
	uint i [[thread_position_in_threadgroup]], uint n [[threads_per_threadgroup]]) {
	if (i % 4 == 0) {
		memory[i / 4] = float4(i, i + 1, i + 2, i + 3);
	}
	threadgroup_barrier(mem_flags::mem_threadgroup);
	out[i] = reinterpret_cast<threadgroup const float*>(memory)[n - 1 - i];
}

// atomic functions on an argument, one with another index as well
kernel void count(device uint* out [[buffer(0)]], threadgroup atomic_uint* counters [[threadgroup(3)]],
	uint i [[thread_position_in_threadgroup]]) {
	if (i < 2) {
		atomic_store_explicit(&counters[i], 0, memory_order_relaxed);
	}
	threadgroup_barrier(mem_flags::mem_threadgroup);
	atomic_fetch_add_explicit(&counters[0], 1, memory_order_relaxed);
	atomic_fetch_max_explicit(&counters[1], i, memory_order_relaxed);
	threadgroup_barrier(mem_flags::mem_threadgroup);
	if (i < 2) {
		out[i] = atomic_load_explicit(&counters[i], memory_order_relaxed);
	}
}

static uint sumOf(threadgroup const uint* values, uint count) {
	uint sum = 0;
	for (uint i = 0; i < count; i++) {
		sum += values[i];
	}
	return sum;
}

// one of two arguments, chosen at run time and passed to a function
kernel void choose(device uint* out [[buffer(0)]], constant uint& which [[buffer(1)]],
	threadgroup uint* first [[threadgroup(0)]], threadgroup uint* second [[threadgroup(1)]],
	uint i [[thread_position_in_threadgroup]], uint n [[threads_per_threadgroup]]) {
	first[i] = i;
	second[i] = 100 + i;
	threadgroup_barrier(mem_flags::mem_threadgroup);
	out[i] = sumOf(which ? second : first, i + 1);
}
