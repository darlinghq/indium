// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
kernel void unpack(device float4* o [[buffer(0)]], const device uint* a [[buffer(1)]], uint id [[thread_position_in_grid]]) { o[id*4]=unpack_unorm10a2_to_float(a[id]); o[id*4+1]=float4(unpack_unorm10a2_to_half(a[id])); o[id*4+2]=float4(unpack_unorm565_to_float(ushort(a[id])),1); o[id*4+3]=float4(float3(unpack_unorm565_to_half(ushort(a[id]))),1); }
kernel void pack(device uint* o [[buffer(0)]], const device float4* a [[buffer(1)]], uint id [[thread_position_in_grid]]) { o[id*4]=pack_float_to_unorm10a2(a[id]); o[id*4+1]=pack_half_to_unorm10a2(half4(a[id])); o[id*4+2]=pack_float_to_unorm565(a[id].xyz); o[id*4+3]=pack_half_to_unorm565(half3(a[id].xyz)); }
