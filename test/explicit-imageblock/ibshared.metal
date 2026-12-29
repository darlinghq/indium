// Copyright (C) 2026 Lubos Dolezel
// One data() pointer for the pixel's own value and for the slice: the first is the thread's cell, the second the whole block.
#include <metal_stdlib>
using namespace metal;
struct Px { half4 colour; float depth; };
kernel void sharedPointer(imageblock<Px> block, texture2d<half, access::write> t [[texture(0)]], device float4* o [[buffer(0)]],
    ushort2 local [[thread_position_in_threadgroup]], ushort2 group [[threadgroup_position_in_grid]], uint2 grid [[thread_position_in_grid]]) {
    threadgroup_imageblock Px* p = block.data(local);
    p->colour = half4(half(grid.x) / 16, half(grid.y) / 16, 0.5h, 1);
    p->depth = grid.x + 100 * grid.y;
    threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
    o[grid.y * 16 + grid.x] = float4(float3(p->colour.xyz), p->depth);
    if (all(local == 0)) t.write(block.slice(p->colour), uint2(group) * uint2(block.get_width(), block.get_height()));
}
