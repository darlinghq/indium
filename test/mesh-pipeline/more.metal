// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;

struct V { float4 position [[position]]; };
struct P { float4 color [[flat]]; };
struct LP {
	uint layer [[render_target_array_index]];
	uint viewport [[viewport_array_index]];
	float4 color [[flat]];
};
struct Payload { float x; };
struct ResourcePayload { float4 value; };
using Mesh = metal::mesh<V, P, 3, 2, topology::triangle>;
using LayerMesh = metal::mesh<V, LP, 3, 1, topology::triangle>;

static void triangle(Mesh output, float x, float z, float4 color) {
	output.set_vertex(0, { float4(x - 0.4, -0.5, z, 1) });
	output.set_vertex(1, { float4(x + 0.4, -0.5, z, 1) });
	output.set_vertex(2, { float4(x, 0.5, z, 1) });
	output.set_indices(0, uchar3(0, 1, 2));
	output.set_primitive(0, { color });
	output.set_primitive_count(1);
}

[[mesh]] void simpleTriangle(Mesh output, uint index [[thread_index_in_threadgroup]]) {
	if (index == 0) triangle(output, 0, 0, float4(1, 0, 0, 1));
}

[[mesh]] void lateCount(Mesh output, uint index [[thread_index_in_threadgroup]]) {
	if (index != 0) return;
	output.set_vertex(0, { float4(-0.8, -0.8, 0, 1) });
	output.set_vertex(1, { float4(0.8, -0.8, 0, 1) });
	output.set_vertex(2, { float4(0, 0.8, 0, 1) });
	output.set_indices(0, uchar3(0, 1, 2));
	output.set_indices(3, uchar3(2, 1, 0));
	output.set_primitive(0, { float4(0, 1, 0, 1) });
	output.set_primitive(1, { float4(1, 0, 0, 1) });
	output.set_primitive_count(1);
}

[[mesh]] void layerViewport(LayerMesh output, uint index [[thread_index_in_threadgroup]]) {
	if (index != 0) return;
	output.set_vertex(0, { float4(-0.8, -0.8, 0, 1) });
	output.set_vertex(1, { float4(0.8, -0.8, 0, 1) });
	output.set_vertex(2, { float4(0, 0.8, 0, 1) });
	output.set_indices(0, uchar3(0, 1, 2));
	output.set_primitive(0, { 1, 1, float4(0, 0, 1, 1) });
	output.set_primitive_count(1);
}

[[object, max_total_threadgroups_per_mesh_grid(1)]] void noGrid(mesh_grid_properties grid) {
}

[[object, max_total_threadgroups_per_mesh_grid(1)]] void objectMemory(object_data Payload& payload [[payload]],
	mesh_grid_properties grid, threadgroup float* scratch [[threadgroup(0)]], uint index [[thread_index_in_threadgroup]]) {
	if (index == 0) {
		scratch[0] = 0.25;
		payload.x = scratch[0];
		grid.set_threadgroups_per_grid(uint3(1));
	}
}

[[mesh]] void meshPayload(Mesh output, const object_data Payload& payload [[payload]], uint index [[thread_index_in_threadgroup]]) {
	if (index == 0) triangle(output, payload.x, 0, float4(1, 1, 0, 1));
}

constant float objectShift [[function_constant(3)]];
constant float meshGreen [[function_constant(4)]];

[[object, max_total_threadgroups_per_mesh_grid(1)]] void objectConstants(object_data Payload& payload [[payload]],
	mesh_grid_properties grid, uint index [[thread_index_in_threadgroup]]) {
	if (index == 0) { payload.x = objectShift; grid.set_threadgroups_per_grid(uint3(1)); }
}

[[mesh]] void meshConstants(Mesh output, const object_data Payload& payload [[payload]], uint index [[thread_index_in_threadgroup]]) {
	if (index == 0) triangle(output, payload.x, 0, float4(0, meshGreen, 1, 1));
}

[[mesh]] void meshThreadSizes(Mesh output, uint index [[thread_index_in_threadgroup]], uint3 threads [[threads_per_threadgroup]]) {
	if (index == 0) triangle(output, threads.x == 1 ? -0.5 : 0.5, 0,
		threads.x == 1 ? float4(1, 0, 0, 1) : float4(0, 1, 0, 1));
}

[[object, max_total_threadgroups_per_mesh_grid(1)]] void objectResources(object_data ResourcePayload& payload [[payload]],
	mesh_grid_properties grid, constant float4* values [[buffer(0)]], texture2d<float> image [[texture(0)]],
	sampler sampleState [[sampler(0)]], uint index [[thread_index_in_threadgroup]]) {
	if (index == 0) {
		payload.value = values[0] + (is_null_texture(image)
			? float4(0, 0.6, 0, 0) : image.sample(sampleState, float2(0.5)));
		grid.set_threadgroups_per_grid(uint3(1));
	}
}

[[mesh]] void meshResources(Mesh output, const object_data ResourcePayload& payload [[payload]],
	constant float4* values [[buffer(0)]], texture2d<float> image [[texture(0)]], sampler sampleState [[sampler(0)]],
	uint index [[thread_index_in_threadgroup]]) {
	if (index == 0) triangle(output, 0, 0,
		payload.value + values[0] + (is_null_texture(image)
			? float4(0.2, 0, 0, 0) : image.sample(sampleState, float2(0.5))) + float4(0, 0, 0, 1));
}

struct In { V vertex; P primitive; };
fragment float4 shadeColor(In input [[stage_in]]) { return input.primitive.color; }
struct LayerIn { V vertex; LP primitive; };
fragment float4 shadeLayer(LayerIn input [[stage_in]]) { return input.primitive.color; }
struct Dual { float4 first [[color(0)]]; float4 second [[color(1)]]; };
fragment Dual shadeDual(In input [[stage_in]]) { return { input.primitive.color, float4(0, 1, 1, 1) }; }

struct TileColor { float4 color; };
fragment float4 shadeImageblock(TileColor data [[imageblock_data]]) { return data.color; }
