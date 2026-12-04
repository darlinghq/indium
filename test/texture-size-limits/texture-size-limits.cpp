// Copyright (C) 2026 Lubos Dolezel
//
// A texture whose width, height, depth or array length is beyond what the device can make is refused with an
// exception (which -[MTLDevice newTextureWithDescriptor:] turns into nil), and the device is still usable
// afterwards. The sizes are far beyond any Vulkan device's limits (2^30 and 2^32-1, where the limits are
// at most 2^31 for one dimension and 2^16 layers or less): the check is against what the device reports,
// not a number of ours. A texture of an ordinary size is still made. Needs a Vulkan device.
#include <indium/indium.hpp>
#include <cstdint>
#include <cstdio>
#include <stdexcept>

namespace {
unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

Indium::TextureDescriptor shape(Indium::TextureType type, uint32_t width, uint32_t height, uint32_t depth, uint32_t layers) {
	Indium::TextureDescriptor descriptor {};
	descriptor.textureType = type;
	descriptor.pixelFormat = Indium::PixelFormat::R8Unorm;
	descriptor.width = width;
	descriptor.height = height;
	descriptor.depth = depth;
	descriptor.arrayLength = layers;
	descriptor.mipmapLevelCount = 1;
	descriptor.sampleCount = 1;
	descriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
	descriptor.usage = Indium::TextureUsage::ShaderRead;
	return descriptor;
}

bool refused(const std::shared_ptr<Indium::Device>& device, const Indium::TextureDescriptor& descriptor) {
	try {
		return device->newTexture(descriptor) == nullptr;
	} catch (const std::exception&) {
		return true;
	}
}
}

int main() {
	Indium::init(nullptr, 0, false);
	auto device = Indium::createSystemDefaultDevice();
	if (!device) {
		std::printf("SKIP no device\n");
		Indium::finit();
		return 0;
	}

	report(!refused(device, shape(Indium::TextureType::e2D, 64, 64, 1, 1)), "an ordinary texture is made");
	for (uint32_t n : { 1u << 30, 0xFFFFFFFFu }) {
		report(refused(device, shape(Indium::TextureType::e1D, n, 1, 1, 1)), "1D width");
		report(refused(device, shape(Indium::TextureType::e2D, n, 1, 1, 1)), "2D width");
		report(refused(device, shape(Indium::TextureType::e2D, 1, n, 1, 1)), "2D height");
		report(refused(device, shape(Indium::TextureType::e3D, 1, 1, n, 1)), "3D depth");
		report(refused(device, shape(Indium::TextureType::e2DArray, 1, 1, 1, n)), "2D array length");
		report(refused(device, shape(Indium::TextureType::eCube, n, n, 1, 1)), "cube edge");
	}
	report(!refused(device, shape(Indium::TextureType::e2D, 64, 64, 1, 1)), "an ordinary texture is still made");

	device.reset();
	Indium::finit();
	std::printf("RESULT failures=%u\n", failures);
	return failures ? 1 : 0;
}
