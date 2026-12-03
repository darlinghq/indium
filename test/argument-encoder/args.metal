#include <metal_stdlib>
using namespace metal;

struct Args {
	texture2d<float> tex [[id(0)]];
	sampler smp [[id(1)]];
	device float* out [[id(2)]];
	device const float* scale [[id(3)]];
};

kernel void sampleThrough(constant Args& args [[buffer(0)]], constant uint& width [[buffer(1)]], uint tid [[thread_position_in_grid]]) {
	float2 uv = float2((float(tid) + 0.5) / float(width), 0.5);
	float4 texel = args.tex.sample(args.smp, uv, level(0));
	args.out[tid] = texel.r * args.scale[0] + texel.g * args.scale[1];
}
