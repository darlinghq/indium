// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
struct V { float4 pos [[position]]; float3 color; float flatv [[flat]]; };
vertex V tri(uint v [[vertex_id]], constant float4 *p [[buffer(0)]]) { return { p[v], float3(v == 0, v == 1, v == 2), float(v) }; }
fragment float4 bary(float3 b [[barycentric_coord]]) { return float4(b, 1); }
struct NP { float4 pos [[position]]; float3 b [[barycentric_coord, center_no_perspective]]; };
fragment float4 baryNoPersp(NP in [[stage_in]]) { return float4(in.b, 1); }
fragment float4 bary2(V in [[stage_in]], float2 b [[barycentric_coord]], uint prim [[primitive_id]]) { return float4(b, in.color.x, prim); }
fragment void ordered(V in [[stage_in]], texture2d<float, access::read_write> t [[texture(0), raster_order_group(0)]]) {
    uint2 p = uint2(in.pos.xy); t.write(t.read(p) * 0.5 + float4(in.color, 1), p);
}
struct Px { float4 v; uint n; };
fragment void orderedBuffer(V in [[stage_in]], device Px *b [[buffer(0), raster_order_group(0)]], constant uint &w [[buffer(1)]]) {
    device Px &p = b[uint(in.pos.y) * w + uint(in.pos.x)]; p.v = p.v * 0.5 + float4(in.color, 1); p.n++;
}
struct Out { float4 a [[color(0), raster_order_group(0)]]; float4 b [[color(1), raster_order_group(1)]]; };
fragment Out orderedColor(V in [[stage_in]], float4 a [[color(0), raster_order_group(0)]]) { return { a * 0.5 + float4(in.color, 1), a }; }
