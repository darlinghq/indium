// Copyright (C) 2026 Lubos Dolezel

#include <indium/indium.hpp>
#include <indium/argument-encoder.private.hpp>
#include <indium/device.private.hpp>

#include "mslc-reflection.hpp"
#include "argbuf_3_0_metallib.h"
#include "argbuf_3_2_metallib.h"
#include "argbuf_partial_metallib.h"
#include "argbuf-source-reflection.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

bool sameLayout(const Indium::ArgumentBufferInfo& source, const Indium::ArgumentBufferInfo& air) {
	if (source.encodedLength != air.encodedLength || source.alignment != air.alignment
		|| source.members.size() != air.members.size()) {
		return false;
	}
	for (size_t i = 0; i < source.members.size(); ++i) {
		const auto& a = source.members[i];
		const auto& b = air.members[i];
		if (a.name != b.name || a.kind != b.kind || a.id != b.id || a.arrayLength != b.arrayLength
			|| a.offset != b.offset || a.byteSize != b.byteSize || a.textureAccessType != b.textureAccessType
			|| a.writable != b.writable || static_cast<bool>(a.nestedArgumentBuffer) != static_cast<bool>(b.nestedArgumentBuffer)) {
			return false;
		}
		if (a.nestedArgumentBuffer && !sameLayout(*a.nestedArgumentBuffer, *b.nestedArgumentBuffer)) {
			return false;
		}
	}
	return true;
}

bool sameEncoding(const std::shared_ptr<Indium::PrivateDevice>& device,
	const Indium::ArgumentBufferInfo& source, const Indium::ArgumentBufferInfo& air) {
	auto sourceBytes = device->newBuffer(source.encodedLength, Indium::ResourceOptions::StorageModeShared);
	auto airBytes = device->newBuffer(air.encodedLength, Indium::ResourceOptions::StorageModeShared);
	std::memset(sourceBytes->contents(), 0, sourceBytes->length());
	std::memset(airBytes->contents(), 0, airBytes->length());
	auto sourceEncoder = std::make_shared<Indium::PrivateArgumentEncoder>(device, source);
	auto airEncoder = std::make_shared<Indium::PrivateArgumentEncoder>(device, air);
	sourceEncoder->setArgumentBuffer(sourceBytes, 0);
	airEncoder->setArgumentBuffer(airBytes, 0);

	auto pointer = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
	auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 1, 1, false);
	textureDescriptor.usage = Indium::TextureUsage::ShaderRead;
	auto texture = device->newTexture(textureDescriptor);
	auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});
	for (const auto& member: source.members) {
		for (size_t element = 0; element < member.arrayLength; ++element) {
			const size_t id = member.id + element;
			if (member.kind == Indium::ArgumentBufferMemberKind::Data) {
				auto a = static_cast<uint8_t*>(sourceEncoder->constantData(id));
				auto b = static_cast<uint8_t*>(airEncoder->constantData(id));
				for (size_t byte = 0; byte < member.byteSize; ++byte) {
					a[byte] = b[byte] = static_cast<uint8_t>(id * 17 + byte);
				}
			} else if (member.kind == Indium::ArgumentBufferMemberKind::Pointer) {
				sourceEncoder->setBuffer(pointer, 8, id);
				airEncoder->setBuffer(pointer, 8, id);
			} else if (member.kind == Indium::ArgumentBufferMemberKind::Texture) {
				sourceEncoder->setTexture(texture, id);
				airEncoder->setTexture(texture, id);
			} else {
				sourceEncoder->setSamplerState(sampler, id);
				airEncoder->setSamplerState(sampler, id);
			}
		}
	}
	if (std::memcmp(sourceBytes->contents(), airBytes->contents(), source.encodedLength) != 0) {
		return false;
	}
	for (size_t i = 0; i < source.members.size(); ++i) {
		if (source.members[i].nestedArgumentBuffer
			&& !sameEncoding(device, *source.members[i].nestedArgumentBuffer, *air.members[i].nestedArgumentBuffer)) {
			return false;
		}
	}
	return true;
}

void checkLibrary(const std::shared_ptr<Indium::PrivateDevice>& device, const Indium::LibraryReflection& source,
	const void* bytes, size_t length, const char* version) {
	std::string error;
	auto library = device->newLibrary(bytes, length, &error);
	report(library != nullptr, std::string("the ") + version + " metallib loads" + (error.empty() ? "" : ": " + error));
	if (!library) return;
	for (const auto& [name, sourceFunction]: source.functions) {
		auto function = library->newFunction(name);
		report(function != nullptr, std::string(version) + " has function " + name);
		if (!function) continue;
		const auto& airBuffers = function->argumentBuffers();
		report(sourceFunction.argumentBuffers.size() == airBuffers.size(), std::string(version) + " " + name + " has the source argument-buffer count");
		for (size_t i = 0; i < std::min(sourceFunction.argumentBuffers.size(), airBuffers.size()); ++i) {
			const auto& a = sourceFunction.argumentBuffers[i];
			const auto& b = airBuffers[i];
			const std::string label = std::string(version) + " " + name + " buffer " + std::to_string(a.index);
			report(a.index == b.index && a.name == b.name && sameLayout(a, b), label + " layout equals mslc");
			report(sameEncoding(device, a, b), label + " encoders write equal bytes");
		}
	}
}

// Functions that take textures they do not read, or members without a layout for an encoder: they run all the same.
void checkPartialUse(const std::shared_ptr<Indium::PrivateDevice>& device) {
	std::string error;
	auto library = device->newLibrary(argbuf_partial_metallib, argbuf_partial_metallib_len, &error);
	report(library != nullptr, "the partial-use metallib loads" + (error.empty() ? "" : ": " + error));
	if (!library) return;

	auto arguments = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
	auto values = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
	auto out = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
	auto run = [&](const char* name) {
		auto function = library->newFunction(name);
		report(function != nullptr, std::string("function ") + name);
		if (!function) return 0u;
		auto pipeline = device->newComputePipelineState(function);
		report(pipeline != nullptr, std::string("pipeline of ") + name);
		if (!pipeline) return 0u;
		auto commands = device->newCommandQueue()->commandBuffer();
		auto encoder = commands->computeCommandEncoder();
		encoder->setComputePipelineState(pipeline);
		encoder->setBuffer(arguments, 0, 0);
		encoder->setBuffer(out, 0, 1);
		encoder->useResource(values, Indium::ResourceUsage::Read);
		encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
		encoder->endEncoding();
		commands->commit();
		commands->waitUntilCompleted();
		return *static_cast<uint32_t*>(out->contents());
	};

	auto mixed = library->newFunction("readsOnlyData");
	if (mixed && mixed->argumentBuffers().size() == 1) {
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 1, 1, false);
		descriptor.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
		auto texture = device->newTexture(descriptor);
		static_cast<uint32_t*>(values->contents())[1] = 7;
		Indium::PrivateArgumentEncoder encoder(device, mixed->argumentBuffers()[0]);
		std::memset(arguments->contents(), 0, arguments->length());
		encoder.setArgumentBuffer(arguments, 0);
		encoder.setTexture(texture, 0);
		encoder.setTexture(texture, 1);
		encoder.setSamplerState(device->newSamplerState(Indium::SamplerDescriptor {}), 2);
		encoder.setBuffer(values, 0, 3);
		*static_cast<uint32_t*>(encoder.constantData(4)) = 6;
		report(run("readsOnlyData") == 42, "a function that reads only the data of a mixed argument buffer");
	} else {
		report(false, "readsOnlyData has one argument buffer");
	}

	std::memset(arguments->contents(), 0, arguments->length());
	static_cast<uint32_t*>(arguments->contents())[4] = 41;
	report(run("ignoresCommands") == 42, "a function with a command buffer and a function table it does not use");
}

}

int main() {
	Indium::init(nullptr, 0, false);
	auto device = std::dynamic_pointer_cast<Indium::PrivateDevice>(Indium::createSystemDefaultDevice());
	if (!device) {
		std::puts("SKIP no device");
		Indium::finit();
		return 0;
	}
	try {
		auto source = MslcReflection::read(std::string(
			argbuf_source_reflect_json, sizeof(argbuf_source_reflect_json) - 1));
		checkLibrary(device, source, argbuf_3_0_metallib, argbuf_3_0_metallib_len, "MSL 3.0");
		checkLibrary(device, source, argbuf_3_2_metallib, argbuf_3_2_metallib_len, "MSL 3.2");
		std::atomic<bool> polling { true };
		std::thread events([&]() {
			while (polling) device->pollEvents(UINT64_MAX);
		});
		checkPartialUse(device);
		polling = false;
		device->wakeupEventLoop();
		events.join();
	} catch (const std::exception& e) {
		report(false, e.what());
	}
	Indium::finit();
	return failures ? 1 : 0;
}
