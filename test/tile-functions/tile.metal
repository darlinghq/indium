// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;

struct VertexOut { float4 position [[position]]; float4 color; };

vertex VertexOut quadVertex(uint id [[vertex_id]], constant float4* rects [[buffer(0)]], constant float4* colors [[buffer(1)]],
	uint instance [[instance_id]]) {
	float4 r = rects[instance];
	float2 corner = float2(id & 1, id >> 1);
	return { float4(mix(r.xy, r.zw, corner), 0.5, 1), colors[instance] };
}

fragment half4 plainFragment(VertexOut in [[stage_in]]) { return half4(in.color); }

// One attachment, implicit imageblock: read, change, write.
struct OneColor { half4 color [[color(0)]]; };

kernel void invertTile(imageblock<OneColor, imageblock_layout_implicit> block, ushort2 at [[thread_position_in_threadgroup]]) {
	OneColor c = block.read(at);
	c.color.rgb = 1 - c.color.rgb;
	block.write(c, at);
}

// The average of each tile, with threadgroup memory and a barrier, written to all its pixels and to a buffer.
kernel void averageTile(imageblock<OneColor, imageblock_layout_implicit> block, threadgroup float4* sums [[threadgroup(0)]],
	device float4* averages [[buffer(0)]], constant uint& tilesPerRow [[buffer(1)]],
	ushort2 at [[thread_position_in_threadgroup]], ushort index [[thread_index_in_threadgroup]],
	uint2 tile [[threadgroup_position_in_grid]], ushort2 size [[threads_per_threadgroup]]) {
	sums[index] = float4(block.read(at).color);
	threadgroup_barrier(mem_flags::mem_threadgroup);
	float4 sum = 0;
	for (ushort i = 0; i < size.x * size.y; ++i) sum += sums[i];
	sum /= size.x * size.y;
	if (index == 0) averages[tile.y * tilesPerRow + tile.x] = sum;
	threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
	block.write({ half4(sum) }, at);
}

// Several attachments of different formats: a lighting pass over a G-buffer.
struct GBuffer {
	half4 lit [[color(0)]];
	half4 albedo [[color(1)]];
	float depth [[color(2)]];
	uint4 material [[color(3)]];
};
struct GBufferOut {
	half4 lit [[color(0)]];
	half4 albedo [[color(1)]];
	float depth [[color(2)]];
	uint4 material [[color(3)]];
};

fragment GBufferOut gbufferFragment(VertexOut in [[stage_in]]) {
	return { half4(0, 0, 0, 1), half4(in.color), in.position.z, uint4(uint(in.color.r * 4), 2, 3, 4) };
}

kernel void lightTile(imageblock<GBuffer, imageblock_layout_implicit> block, constant float4& light [[buffer(0)]],
	texture2d<float> ramp [[texture(0)]], sampler smp [[sampler(0)]], ushort2 at [[thread_position_in_threadgroup]],
	uint2 pixel [[thread_position_in_grid]]) {
	GBuffer g = block.read(at);
	float4 shade = ramp.sample(smp, float2(g.depth, 0.5), level(0));
	g.lit = g.albedo * half4(light * shade) * half(g.material.y) + half4(half(pixel.x & 1) * 0.25h);
	block.write(g, at);
}

// An explicit imageblock written by fragments, resolved by a tile function, all in one pass.
struct Accumulated { rg11b10f<half3> sum [[raster_order_group(0)]]; rgba8unorm<half4> last [[raster_order_group(0)]]; float count [[raster_order_group(0)]]; };
struct AccumulatedOut { Accumulated data [[imageblock_data]]; };

kernel void clearAccumulation(imageblock<Accumulated, imageblock_layout_explicit> block, ushort2 at [[thread_position_in_threadgroup]]) {
	threadgroup_imageblock Accumulated* a = block.data(at);
	a->sum = half3(0);
	a->last = half4(0);
	a->count = 0;
}

fragment AccumulatedOut accumulateFragment(VertexOut in [[stage_in]], Accumulated before [[imageblock_data]]) {
	AccumulatedOut out;
	out.data.sum = half3(before.sum) + half3(in.color.rgb);
	out.data.last = half4(in.color);
	out.data.count = before.count + 1;
	return out;
}

fragment half4 resolveFragment(VertexOut in [[stage_in]], Accumulated data [[imageblock_data]]) {
	return half4(half3(data.sum) / half(max(data.count, 1.0f)), half4(data.last).a);
}

// Per-sample access for multisampled attachments.
kernel void resolveSamples(imageblock<OneColor, imageblock_layout_implicit> block, ushort2 at [[thread_position_in_threadgroup]]) {
	half4 sum = 0;
	ushort colors = block.get_num_colors(at);
	for (ushort i = 0; i < colors; ++i) {
		sum += block.read(at, i, imageblock_data_rate::color).color * half(popcount(block.get_color_coverage_mask(at, i)));
	}
	block.write({ sum / half(block.get_num_samples()) }, at);
}
