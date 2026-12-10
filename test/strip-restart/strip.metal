// SPDX-License-Identifier: 0BSD
#include <metal_stdlib>
using namespace metal;

struct VertexOutput {
	float4 position [[position]];
};

// Vertex 4q+c is corner c of quad q, in strip order: bottom-left, bottom-right, top-left, top-right. Quad 0 covers
// x in [-0.9, -0.3], quad 1 covers x in [0.2, 0.8], both y in [-0.45, 0.55] (pixel centers of a 20-row target).
// Any larger index, such as an all-ones index that is not taken as a restart, is a corner of quad 2, just right of
// the target (x in [1.3, 1.9]), so the triangles and lines that reach it cross the gap between the quads.
vertex VertexOutput stripVertex(uint index [[vertex_id]]) {
	VertexOutput output;
	float quad = float(min(index / 4u, 2u));
	uint corner = index % 4u;
	float left = -0.9 + quad * 1.1;
	output.position = float4((corner & 1u) ? left + 0.6 : left, (corner & 2u) ? 0.55 : -0.45, 0.5, 1.0);
	return output;
}

fragment float4 stripFragment() {
	return float4(1.0, 0.0, 0.0, 1.0);
}
