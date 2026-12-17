// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;

// result[0] says whether nothing is bound at the texture index of `in`; `out` is written with a fixed colour, which a
// texture that is sRGB receives encoded
kernel void flags(texture2d<float> in [[texture(0)]], texture2d<float, access::write> out [[texture(1)]], device uint* result [[buffer(0)]]) {
	result[0] = is_null_texture(in) ? 1u : 0u;
	out.write(float4(0.5, 0.25, 0.1, 0.75), uint2(0, 0));
}
