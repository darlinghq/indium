// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
struct P_float_perspective { float4 p [[position]]; interpolant<float,interpolation::perspective> v; };
fragment float4 p_float_perspective(P_float_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a,b,c,d); }
struct P_float_no_perspective { float4 p [[position]]; interpolant<float,interpolation::no_perspective> v; };
fragment float4 p_float_no_perspective(P_float_no_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a,b,c,d); }
struct P_float2_perspective { float4 p [[position]]; interpolant<float2,interpolation::perspective> v; };
fragment float4 p_float2_perspective(P_float2_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_float2_no_perspective { float4 p [[position]]; interpolant<float2,interpolation::no_perspective> v; };
fragment float4 p_float2_no_perspective(P_float2_no_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_float3_perspective { float4 p [[position]]; interpolant<float3,interpolation::perspective> v; };
fragment float4 p_float3_perspective(P_float3_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_float3_no_perspective { float4 p [[position]]; interpolant<float3,interpolation::no_perspective> v; };
fragment float4 p_float3_no_perspective(P_float3_no_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_float4_perspective { float4 p [[position]]; interpolant<float4,interpolation::perspective> v; };
fragment float4 p_float4_perspective(P_float4_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_float4_no_perspective { float4 p [[position]]; interpolant<float4,interpolation::no_perspective> v; };
fragment float4 p_float4_no_perspective(P_float4_no_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_half_perspective { float4 p [[position]]; interpolant<half,interpolation::perspective> v; };
fragment float4 p_half_perspective(P_half_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a,b,c,d); }
struct P_half_no_perspective { float4 p [[position]]; interpolant<half,interpolation::no_perspective> v; };
fragment float4 p_half_no_perspective(P_half_no_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a,b,c,d); }
struct P_half2_perspective { float4 p [[position]]; interpolant<half2,interpolation::perspective> v; };
fragment float4 p_half2_perspective(P_half2_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_half2_no_perspective { float4 p [[position]]; interpolant<half2,interpolation::no_perspective> v; };
fragment float4 p_half2_no_perspective(P_half2_no_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_half3_perspective { float4 p [[position]]; interpolant<half3,interpolation::perspective> v; };
fragment float4 p_half3_perspective(P_half3_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_half3_no_perspective { float4 p [[position]]; interpolant<half3,interpolation::no_perspective> v; };
fragment float4 p_half3_no_perspective(P_half3_no_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_half4_perspective { float4 p [[position]]; interpolant<half4,interpolation::perspective> v; };
fragment float4 p_half4_perspective(P_half4_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct P_half4_no_perspective { float4 p [[position]]; interpolant<half4,interpolation::no_perspective> v; };
fragment float4 p_half4_no_perspective(P_half4_no_perspective in [[stage_in]], uint sid [[sample_id]]) { auto a=in.v.interpolate_at_center(),b=in.v.interpolate_at_centroid(),c=in.v.interpolate_at_offset(float2(0.25,0.75)),d=in.v.interpolate_at_sample(sid); return float4(a.x,b.y,c.x,d.y); }
struct OV { float4 p [[position]]; float4 v; };
vertex OV vs(uint i [[vertex_id]]) { OV o; float2 q=float2(i&1,i>>1); o.p=float4(q*2.0f-1.0f,0,1)*(1.0f+float(i)); o.v=float4(q,q.x+q.y,1); return o; }
