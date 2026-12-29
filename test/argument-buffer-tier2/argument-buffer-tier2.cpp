// Copyright (C) 2026 Lubos Dolezel

#include <indium/indium.hpp>
#include <indium/argument-encoder.private.hpp>
#include <indium/device.private.hpp>

#include "heap-residency-reflection.hpp"
#include "heap-residency-spv.hpp"
#include "mslc-reflection.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

namespace {

bool close(float value, float expected) {
	return !std::isnan(value) && std::fabs(value - expected) < 0.01f;
}

bool testHeapResidency(const std::shared_ptr<Indium::PrivateDevice>& device) {
	auto reflection = MslcReflection::read(std::string(heap_residency_reflection, sizeof(heap_residency_reflection) - 1));
	std::string error;
	auto library = device->newLibrary(heap_residency_spv, heap_residency_spv_len, reflection, &error);
	if (!library) {
		std::printf("FAIL heap library: %s\n", error.c_str());
		return false;
	}
	auto readFunction = library->newFunction("readTarget");
	auto writeFunction = library->newFunction("writeTexture");
	auto vertexFunction = library->newFunction("cover");
	auto fragmentFunction = library->newFunction("sampleTexture");
	if (!readFunction || !writeFunction || !vertexFunction || !fragmentFunction) return false;
	auto readPipeline = device->newComputePipelineState(readFunction);
	auto writePipeline = device->newComputePipelineState(writeFunction);
	Indium::RenderPipelineDescriptor pipelineDescriptor {};
	pipelineDescriptor.vertexFunction = vertexFunction;
	pipelineDescriptor.fragmentFunction = fragmentFunction;
	pipelineDescriptor.colorAttachments.emplace_back();
	pipelineDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
	auto renderPipeline = device->newRenderPipelineState(pipelineDescriptor);
	if (!readPipeline || !writePipeline || !renderPipeline) return false;

	auto renderTextureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 1, 1, false);
	renderTextureDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
	auto source = device->newTexture(renderTextureDescriptor);
	auto result = device->newTexture(renderTextureDescriptor);
	auto heapTextureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 1, 1, false);
	heapTextureDescriptor.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
	auto intermediate = device->newTexture(heapTextureDescriptor);
	auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});
	std::weak_ptr<Indium::Texture> sourceWeak = source;
	std::weak_ptr<Indium::Texture> intermediateWeak = intermediate;
	std::weak_ptr<Indium::SamplerState> samplerWeak = sampler;
	auto output = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
	std::memset(output->contents(), 0, output->length());

	auto readArguments = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
	auto readArgumentEncoder = readFunction->newArgumentEncoder(0);
	readArgumentEncoder->setArgumentBuffer(readArguments, 0);
	readArgumentEncoder->setTexture(source, 0);
	auto writeArguments = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
	auto writeArgumentEncoder = writeFunction->newArgumentEncoder(0);
	writeArgumentEncoder->setArgumentBuffer(writeArguments, 0);
	writeArgumentEncoder->setTexture(intermediate, 1);
	auto renderArguments = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
	auto renderArgumentEncoder = fragmentFunction->newArgumentEncoder(0);
	renderArgumentEncoder->setArgumentBuffer(renderArguments, 0);
	renderArgumentEncoder->setTexture(intermediate, 2);
	renderArgumentEncoder->setSamplerState(sampler, 3);

	auto queue = device->newCommandQueue();
	auto commands = queue->commandBuffer();
	Indium::RenderPassDescriptor clearPass {};
	clearPass.colorAttachments.emplace_back();
	clearPass.colorAttachments[0].texture = source;
	clearPass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	clearPass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
	clearPass.colorAttachments[0].clearColor = Indium::ClearColor(0.125, 0.25, 0.5, 1);
	auto clear = commands->renderCommandEncoder(clearPass);
	clear->endEncoding();
	clear.reset();
	clearPass.colorAttachments[0].texture.reset();

	auto read = commands->computeCommandEncoder();
	read->setComputePipelineState(readPipeline);
	read->setBuffer(readArguments, 0, 0);
	read->setBuffer(output, 0, 1);
	read->useResource(source, Indium::ResourceUsage::Read);
	read->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
	read->endEncoding();
	read.reset();

	auto write = commands->computeCommandEncoder();
	write->setComputePipelineState(writePipeline);
	write->setBuffer(writeArguments, 0, 0);
	write->useResource(intermediate, Indium::ResourceUsage::Write);
	write->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
	write->endEncoding();
	write.reset();

	Indium::RenderPassDescriptor samplePass {};
	samplePass.colorAttachments.emplace_back();
	samplePass.colorAttachments[0].texture = result;
	samplePass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	samplePass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
	auto render = commands->renderCommandEncoder(samplePass);
	render->setRenderPipelineState(renderPipeline);
	render->setFragmentBuffer(renderArguments, 0, 0);
	render->useResource(intermediate, Indium::ResourceUsage::Read, Indium::RenderStages::Fragment);
	render->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	render->endEncoding();
	render.reset();

	source.reset();
	intermediate.reset();
	sampler.reset();
	bool retainedBeforeCommit = !sourceWeak.expired() && !intermediateWeak.expired() && !samplerWeak.expired();
	commands->commit();
	commands->waitUntilCompleted();
	const float* readback = static_cast<const float*>(output->contents());
	bool renderToCompute = close(readback[0], 32.0f / 255.0f) && close(readback[1], 64.0f / 255.0f)
		&& close(readback[2], 128.0f / 255.0f) && close(readback[3], 1.0f);
	uint32_t pixel = 0;
	result->getBytes(Indium::Region::make2D(0, 0, 1, 1), 0, &pixel, 4);
	const auto* channels = reinterpret_cast<const uint8_t*>(&pixel);
	bool computeToRender = channels[0] >= 63 && channels[0] <= 65 && channels[1] >= 127 && channels[1] <= 129
		&& channels[2] >= 190 && channels[2] <= 192 && channels[3] == 255;
	commands.reset();
	bool releasedAfterCompletion = sourceWeak.expired() && intermediateWeak.expired() && samplerWeak.expired();
	std::printf("%s render target to heap compute read\n", renderToCompute ? "PASS" : "FAIL");
	std::printf("%s heap compute write to render read\n", computeToRender ? "PASS" : "FAIL");
	std::printf("%s declared texture and sampler lifetime\n", retainedBeforeCommit && releasedAfterCompletion ? "PASS" : "FAIL");
	return renderToCompute && computeToRender && retainedBeforeCommit && releasedAfterCompletion;
}

}

int main() {
	Indium::init(nullptr, 0, false);
	if (Indium::copyAllDevices().empty()) {
		std::puts("SKIP no device");
		Indium::finit();
		return 0;
	}
	auto device = std::dynamic_pointer_cast<Indium::PrivateDevice>(Indium::createSystemDefaultDevice());
	bool keepPolling = true;
	std::thread polling([&]() {
		while (keepPolling) device->pollEvents(UINT64_MAX);
	});
	bool capabilityDecision = !Indium::PrivateDevice::argumentBuffersTier2ForResourceHeap(false)
		&& Indium::PrivateDevice::argumentBuffersTier2ForResourceHeap(true);
	using Kind = Indium::ArgumentBufferMemberKind;
	auto data = device->newArgumentEncoder({ { 0, 1, Kind::Data, 16, 16 }, { 1, 2, Kind::Texture } });
	auto bytes = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
	data->setArgumentBuffer(bytes, 0);
	*static_cast<uint32_t*>(data->constantData(0)) = 0x12345678;
	bool ok = capabilityDecision
		&& data->alignment() == 16 && data->encodedLength() == 32
		&& *static_cast<uint32_t*>(bytes->contents()) == 0x12345678;

	auto leaf = std::make_shared<Indium::ArgumentBufferInfo>();
	leaf->name = "leaf";
	leaf->encodedLength = 8;
	leaf->members.push_back({ "texture", Kind::Texture, 0, 1 });
	Indium::ArgumentBufferInfo root;
	root.name = "root";
	root.encodedLength = 8;
	Indium::ArgumentBufferMember pointer;
	pointer.name = "leaf";
	pointer.kind = Kind::Pointer;
	pointer.nestedArgumentBuffer = leaf;
	root.members.push_back(pointer);
	auto nested = std::make_shared<Indium::PrivateArgumentEncoder>(device, root);
	ok = ok && nested->newArgumentEncoder(0) != nullptr && nested->newArgumentEncoder(1) == nullptr;
	if (device->supportsArgumentBuffersTier2()) {
		ok = testHeapResidency(device) && ok;
	} else {
		std::puts("SKIP resource heap unavailable");
	}
	keepPolling = false;
	device->wakeupEventLoop();
	polling.join();
	std::puts(ok ? "PASS" : "FAIL");
	Indium::finit();
	return ok ? 0 : 1;
}
