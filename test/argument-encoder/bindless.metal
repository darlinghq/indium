#include <metal_stdlib>
using namespace metal;

struct Bindless {
	array<texture2d<float>, 16384> textures [[id(0)]];
	array<sampler, 512> samplers [[id(16384)]];
};

kernel void pick(constant Bindless& bindless [[buffer(0)]], device float* out [[buffer(1)]], constant uint* picks [[buffer(2)]], uint tid [[thread_position_in_grid]]) {
	uint index = picks[tid];
	float4 texel = bindless.textures[index].sample(bindless.samplers[index & 1], float2(0.5, 0.5), level(0));
	// a constant index into the same arrays
	float4 first = bindless.textures[0].sample(bindless.samplers[0], float2(0.5, 0.5), level(0));
	out[tid] = texel.r + first.g * 100.0;
}
