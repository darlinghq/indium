#include <metal_stdlib>
using namespace metal;

struct VertexIn {
	float4 pos [[attribute(0)]];
	uint2 uv [[attribute(2)]];
};

struct VertexOut {
	float4 position [[position]];
	float2 uv;
	float4 tint;
};

struct VertexParams {
	float4 tint;
};

struct FragParams {
	float4 scale;
};

vertex VertexOut vertexMain(VertexIn in [[stage_in]], constant VertexParams& params [[buffer(0)]]) {
	VertexOut out;
	out.position = in.pos;
	out.uv = float2(in.uv) / 255.0;
	out.tint = params.tint;
	return out;
}

fragment float4 fragmentMain(
	VertexOut in [[stage_in]],
	texture2d<float, access::sample> colorTex [[texture(0)]],
	depth2d<float, access::sample> depthTex [[texture(1)]],
	sampler samp [[sampler(0)]],
	constant FragParams& params [[buffer(0)]]
) {
	float4 color = colorTex.sample(samp, in.uv);
	float depth = depthTex.sample(samp, in.uv);
	return float4(color.rgb * in.tint.rgb * params.scale.rgb + float3(0.0, depth * 0.25, 0.0), 1.0);
}
