#include <metal_stdlib>
using namespace metal;

struct Vertex {
	float4 position [[position]];
};

vertex Vertex triangleVertex(uint vid [[vertex_id]]) {
	Vertex o;
	float x = (vid == 1) ? 3.0 : -1.0;
	float y = (vid == 2) ? 3.0 : -1.0;
	o.position = (vid < 3) ? float4(x, y, 0.0, 1.0) : float4(0.0, 0.0, 0.0, 1.0);
	return o;
}

fragment float4 sampleFragment(texture2d<float> tex [[texture(0)]], sampler samp [[sampler(0)]]) {
	return tex.sample(samp, float2(0.5, 0.5));
}
