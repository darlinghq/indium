// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
kernel void votes(device uint* o [[buffer(0)]], const device int* a [[buffer(1)]], uint id [[thread_position_in_grid]], uint q [[quadgroup_index_in_threadgroup]], uint l [[thread_index_in_quadgroup]]) {
	o[id*8]=q; o[id*8+1]=l; o[id*8+2]=quad_all(a[id]>0); o[id*8+3]=quad_any(a[id]>0); o[id*8+4]=quad_is_first();
	o[id*8+5]=uint(quad_vote::vote_t(quad_active_threads_mask())); o[id*8+6]=uint(quad_vote::vote_t(quad_ballot(a[id]>0))); o[id*8+7]=77;
	if (a[id] & 1) { o[id*8+7]=uint(quad_vote::vote_t(quad_active_threads_mask())) | (quad_is_first()?256:0) | quad_broadcast_first(uint(l))<<16; }
}
struct V { float4 p [[position]]; };
vertex V vs(uint i [[vertex_id]]) { V v; v.p=float4(float2(i&1,i>>1)*2.0f-1.0f,0,1); return v; }
fragment float4 helpers(V in [[stage_in]], device atomic_uint* n [[buffer(0)]]) { bool h=simd_is_helper_thread(); bool g=quad_is_helper_thread(); atomic_fetch_add_explicit(n,h||g?1u:0u,memory_order_relaxed); float s=quad_sum(h?1.0f:0.0f); return float4(s/4,h,g,1); }
fragment float4 quadfrag(V in [[stage_in]]) { return float4(quad_sum(in.p.x),quad_max(in.p.y),quad_broadcast(in.p.x,ushort(0)),quad_min(in.p.y)); }
