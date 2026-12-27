// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;

struct Plain { float4 position [[position]]; float4 color; };
struct DepthAny { float4 color [[color(0)]]; float depth [[depth(any)]]; };
struct DepthLess { float4 color [[color(0)]]; float depth [[depth(less)]]; };
struct DepthGreater { float depth [[depth(greater)]]; float4 color [[color(0)]]; };
struct StencilOut { float4 color [[color(0)]]; uint stencil [[stencil]]; };
struct MaskOut { float4 color [[color(0)]]; uint mask [[sample_mask]]; };
struct AllOut { uint mask [[sample_mask]]; float4 c1 [[color(1)]]; float depth [[depth(any)]]; float4 c0 [[color(0)]]; uint stencil [[stencil]]; };
struct LayerOut { float4 position [[position]]; uint layer [[render_target_array_index]]; float4 color; };
struct LayerUShort { float4 position [[position]]; ushort layer [[render_target_array_index]]; };
struct ViewportOut { float4 position [[position]]; float4 color; uint viewport [[viewport_array_index]]; };
struct ClipOne { float4 position [[position]]; float clip [[clip_distance]]; float4 color; };
struct ClipThree { float4 position [[position]]; float clip [[clip_distance]] [3]; float4 color; };
struct InvariantPos { float4 position [[position, invariant]]; };
struct LayerIn { float4 position [[position]]; uint layer [[render_target_array_index]]; uint viewport [[viewport_array_index]]; };

static float2 corner(uint v) { return float2(v == 1 ? 3 : -1, v == 2 ? 3 : -1); }

vertex Plain vsPlain(uint v [[vertex_id]], constant float4 &c [[buffer(0)]]) { return { float4(corner(v), 0.5, 1), c }; }
vertex LayerOut vsLayer(uint v [[vertex_id]], uint i [[instance_id]]) { return { float4(corner(v), 0.5, 1), i, float4(i == 0, i == 1, i == 2, 1) }; }
vertex LayerUShort vsLayerUShort(uint v [[vertex_id]], ushort i [[instance_id]]) { return { float4(corner(v), 0.5, 1), i }; }
vertex ViewportOut vsViewport(uint v [[vertex_id]], uint i [[instance_id]]) { return { float4(corner(v), 0.5, 1), float4(i == 0, i == 1, i == 2, 1), i }; }
vertex ClipOne vsClipOne(uint v [[vertex_id]], constant float4 &c [[buffer(0)]]) { float2 p = corner(v); return { float4(p, 0.5, 1), p.x, c }; }
vertex ClipThree vsClipThree(uint v [[vertex_id]], constant float4 &c [[buffer(0)]]) { float2 p = corner(v); ClipThree o; o.position = float4(p, 0.5, 1); o.clip[0] = p.x; o.clip[1] = p.y; o.clip[2] = 1; o.color = c; return o; }
vertex InvariantPos vsInvariant(uint v [[vertex_id]]) { return { float4(corner(v), 0.25, 1) }; }
vertex Plain vsBase(uint v [[vertex_id]], uint i [[instance_id]], uint bv [[base_vertex]], uint bi [[base_instance]]) { return { float4(corner(v - bv), 0.5, 1), float4(bv, bi, v, i) / 255.0 }; }
vertex Plain vsBaseUShort(ushort v [[vertex_id]], ushort bv [[base_vertex]], ushort bi [[base_instance]]) { return { float4(corner(v - bv), 0.5, 1), float4(bv, bi, v, 0) / 255.0 }; }
vertex void vsVoid(uint v [[vertex_id]], device uint *out [[buffer(0)]]) { out[v] = v; }

fragment float4 fsColor(Plain in [[stage_in]]) { return in.color; }
fragment DepthAny fsDepthAny(Plain in [[stage_in]], constant float &d [[buffer(0)]]) { return { in.color, d }; }
fragment DepthLess fsDepthLess(Plain in [[stage_in]], constant float &d [[buffer(0)]]) { return { in.color, d }; }
fragment DepthGreater fsDepthGreater(Plain in [[stage_in]], constant float &d [[buffer(0)]]) { return { d, in.color }; }
struct OnlyDepth { float depth [[depth(any)]]; };
fragment OnlyDepth fsOnlyDepth(Plain in [[stage_in]]) { return { in.color.x }; }
fragment StencilOut fsStencil(Plain in [[stage_in]], constant uint &s [[buffer(0)]]) { return { in.color, s }; }
fragment MaskOut fsMaskOut(Plain in [[stage_in]], constant uint &m [[buffer(0)]]) { return { in.color, m }; }
fragment AllOut fsAllOut(Plain in [[stage_in]]) { return { 0x5, in.color.yxzw, 0.75, in.color, 7 }; }
fragment float4 fsPrimitive(Plain in [[stage_in]], uint p [[primitive_id]]) { return float4(p == 0, p == 1, p == 2, 1); }
fragment float4 fsSample(Plain in [[stage_in]], uint s [[sample_id]]) { return float4(s / 3.0, 0, 0, 1); }
fragment float4 fsMaskIn(Plain in [[stage_in]], uint m [[sample_mask]]) { return float4(m / 15.0, 0, 0, 1); }
[[early_fragment_tests]] fragment float4 fsMaskPost(Plain in [[stage_in]], uint m [[sample_mask, post_depth_coverage]]) { return float4(m / 15.0, 0, 0, 1); }
fragment float4 fsLayerIn(LayerIn in [[stage_in]]) { return float4(in.layer / 255.0, in.viewport / 255.0, 0, 1); }
fragment float4 fsLayerArg(float4 p [[position]], uint l [[render_target_array_index]]) { return float4(l / 255.0, 0, 0, 1); }
[[early_fragment_tests]] fragment float4 fsEarly(Plain in [[stage_in]]) { return in.color; }
