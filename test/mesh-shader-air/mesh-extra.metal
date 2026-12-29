// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;

struct VertexOut { float4 position [[position]]; };
struct PrimitiveOut {
	uint layer [[render_target_array_index]];
	uint viewport [[viewport_array_index]];
	uint primitive [[primitive_id]];
};

[[mesh, max_total_threads_per_threadgroup(32)]]
void extra(mesh<VertexOut, PrimitiveOut, 4, 2, topology::triangle> output,
	uint index [[thread_index_in_threadgroup]]) {
	if (index < 4) output.set_vertex(index, { float4(float(index), 0.0, 0.0, 1.0) });
	if (index == 0) {
		output.set_indices(0, uchar4(0, 1, 2, 2));
		output.set_indices(4, uchar2(1, 3));
		output.set_primitive(0, { 2, 3, 4 });
		output.set_primitive(1, { 2, 3, 5 });
		output.set_primitive_count(2);
	}
}

// Leaves early in some threads, and sets the count after the vertices.
[[mesh, max_total_threads_per_threadgroup(32)]]
void earlyReturn(mesh<VertexOut, void, 3, 4, topology::triangle> output,
	uint index [[thread_index_in_threadgroup]]) {
	if (index >= 3) return;
	output.set_vertex(index, { float4(float(index), 0.0, 0.0, 1.0) });
	if (index != 0) return;
	for (uint i = 0; i < 3; ++i) output.set_index(i, uchar(i));
	output.set_primitive_count(1);
}
