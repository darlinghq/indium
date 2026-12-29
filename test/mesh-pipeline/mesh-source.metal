// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
struct V { float4 pos [[position]]; float2 uv; };
struct P { float4 color [[flat]]; bool culled [[primitive_culled]]; };
struct Payload { float4 offsets[4]; uint n; };
#ifndef TRIANGLE_CAPACITY
#define TRIANGLE_CAPACITY 2
#endif
using TriMesh = metal::mesh<V, P, 4, TRIANGLE_CAPACITY, topology::triangle>;
using LineMesh = metal::mesh<V, void, 8, 4, topology::line>;
using PointMesh = metal::mesh<V, void, 4, 4, topology::point>;
[[object, max_total_threadgroups_per_mesh_grid(4)]] void obj(object_data Payload &pl [[payload]], mesh_grid_properties g,
    constant float4 *off [[buffer(0)]], uint id [[thread_index_in_threadgroup]], uint3 tg [[threadgroup_position_in_grid]]) {
    if (id == 0) { for (uint i = 0; i < 4; i++) pl.offsets[i] = off[tg.x * 4 + i]; pl.n = 4; g.set_threadgroups_per_grid(uint3(4, 1, 1)); }
}
static void quadShape(TriMesh m, float4 o, float4 c, bool culled) {
    for (uint i = 0; i < 4; i++) { float2 p = float2(i & 1, i >> 1); m.set_vertex(i, { float4(p * 0.5, 0, 1) + o, p }); }
    for (uint i = 0; i < 6; i++) m.set_index(i, uchar("\0\1\2\2\1\3"[i]));
    m.set_primitive(0, { c, false }); m.set_primitive(1, { c, culled }); m.set_primitive_count(2);
}
[[mesh]] void meshFromPayload(TriMesh m, const object_data Payload &pl [[payload]], uint id [[thread_index_in_threadgroup]], uint3 tg [[threadgroup_position_in_grid]]) {
    if (id == 0) quadShape(m, pl.offsets[tg.x], float4(tg.x / 4.0, 1, 0, 1), true);
}
[[mesh]] void meshOnly(TriMesh m, constant float4 *off [[buffer(0)]], uint id [[thread_index_in_threadgroup]], uint3 tg [[threadgroup_position_in_grid]]) {
    if (id == 0) quadShape(m, off[tg.x], float4(0, 0, 1, 1), false);
}
[[mesh]] void meshLines(LineMesh m, uint id [[thread_index_in_threadgroup]]) {
    if (id < 8) { m.set_vertex(id, { float4(id / 4.0 - 1, (id & 1) - 0.5, 0, 1), float2(0) }); m.set_index(id, id); }
    if (id == 0) m.set_primitive_count(4);
}
[[mesh]] void meshPoints(PointMesh m, uint id [[thread_index_in_threadgroup]]) {
    if (id < 4) { m.set_vertex(id, { float4(id / 4.0 - 0.5, 0, 0, 1), float2(0) }); m.set_index(id, id); }
    if (id == 0) m.set_primitive_count(4);
}
struct In { V v; P p; };
fragment float4 shade(In in [[stage_in]]) { return in.p.color + float4(in.v.uv * 0.1, 0, 0); }
