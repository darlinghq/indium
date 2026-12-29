// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
struct I { float4 p [[position]]; float2 uv; };
fragment float4 l_texture2d_float(I in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.calculate_clamped_lod(s,in.uv),t.calculate_unclamped_lod(s,in.uv),0,1); }
fragment float4 l_texture2d_array_float(I in [[stage_in]], texture2d_array<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.calculate_clamped_lod(s,in.uv),t.calculate_unclamped_lod(s,in.uv),0,1); }
fragment float4 l_texture3d_float(I in [[stage_in]], texture3d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.calculate_clamped_lod(s,float3(in.uv,0)),t.calculate_unclamped_lod(s,float3(in.uv,0)),0,1); }
fragment float4 l_texturecube_float(I in [[stage_in]], texturecube<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.calculate_clamped_lod(s,float3(in.uv,1)),t.calculate_unclamped_lod(s,float3(in.uv,1)),0,1); }
fragment float4 l_texturecube_array_float(I in [[stage_in]], texturecube_array<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.calculate_clamped_lod(s,float3(in.uv,1)),t.calculate_unclamped_lod(s,float3(in.uv,1)),0,1); }
fragment float4 l_depth2d_float(I in [[stage_in]], depth2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.calculate_clamped_lod(s,in.uv),t.calculate_unclamped_lod(s,in.uv),0,1); }
fragment float4 l_depth2d_array_float(I in [[stage_in]], depth2d_array<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.calculate_clamped_lod(s,in.uv),t.calculate_unclamped_lod(s,in.uv),0,1); }
fragment float4 l_depthcube_float(I in [[stage_in]], depthcube<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.calculate_clamped_lod(s,float3(in.uv,1)),t.calculate_unclamped_lod(s,float3(in.uv,1)),0,1); }
fragment float4 l_depthcube_array_float(I in [[stage_in]], depthcube_array<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.calculate_clamped_lod(s,float3(in.uv,1)),t.calculate_unclamped_lod(s,float3(in.uv,1)),0,1); }
fragment float4 l_texture2d_half(I in [[stage_in]], texture2d<half> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.calculate_clamped_lod(s,in.uv),t.calculate_unclamped_lod(s,in.uv),0,1); }
