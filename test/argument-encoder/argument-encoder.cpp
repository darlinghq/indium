// A function of a library made from mslc's output reports the argument buffers its reflection lists, makes an
// ArgumentEncoder for them, and the encoder records what is set at which id (and writes the pointer members'
// addresses into the buffer). A reflection that cannot describe the function is refused.

#include "args_reflect_json.h"
#include "args_spv.h"
#include "mslc-reflection.hpp"

#include <indium/indium.hpp>
#include <indium/argument-encoder.private.hpp>
#include <indium/buffer.private.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

template<typename Exception>
bool throws(const std::function<void()>& call) {
	try {
		call();
	} catch (const Exception&) {
		return true;
	} catch (...) {
	}
	return false;
}

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		bool keepPolling = true;
		std::thread pollingThread([&]() {
			while (keepPolling) {
				device->pollEvents(UINT64_MAX);
			}
		});

		Indium::LibraryReflection reflection = MslcReflection::read(std::string(reinterpret_cast<const char*>(args_reflect_json), args_reflect_json_len));

		std::string error;
		auto library = device->newLibrary(args_spv, args_spv_len, reflection, &error);
		report(library != nullptr, "the mslc module and its reflection load as a library");
		if (!library) {
			std::printf("newLibrary failed: %s\n", error.c_str());
		} else {
			auto function = library->newFunction("sampleThrough");
			report(function != nullptr, "sampleThrough resolves");

			const auto& argumentBuffers = function->argumentBuffers();
			report(argumentBuffers.size() == 1 && argumentBuffers[0].index == 0 && argumentBuffers[0].name == "args" && argumentBuffers[0].members.size() == 4,
				"the function reports one argument buffer, at buffer 0, with four members");

			if (argumentBuffers.size() == 1 && argumentBuffers[0].members.size() == 4) {
				using Kind = Indium::ArgumentBufferMemberKind;
				const auto& members = argumentBuffers[0].members;
				report(members[0].name == "tex" && members[0].kind == Kind::Texture && members[0].id == 0 && members[0].internalIndex == 1
					&& members[0].textureAccessType == Indium::TextureAccessType::Sample && !members[0].texelBuffer,
					"tex is a sampled texture at id 0, descriptor binding 1");
				report(members[1].name == "smp" && members[1].kind == Kind::Sampler && members[1].id == 1 && members[1].internalIndex == 2,
					"smp is a sampler at id 1, descriptor binding 2");
				report(members[2].name == "out" && members[2].kind == Kind::Pointer && members[2].id == 2 && members[2].addressBlockMember == 0 && members[2].writable,
					"out is a writable pointer at id 2, address block member 0");
				report(members[3].name == "scale" && members[3].kind == Kind::Pointer && members[3].id == 3 && members[3].addressBlockMember == 1 && !members[3].writable,
					"scale is a read-only pointer at id 3, address block member 1");
			}

			report(function->newArgumentEncoder(1) == nullptr && function->newArgumentEncoder(7) == nullptr,
				"there is no argument encoder for a buffer index that is not an argument buffer");

			auto encoder = function->newArgumentEncoder(0);
			report(encoder != nullptr, "newArgumentEncoder(0) makes an encoder");

			if (encoder) {
				report(encoder->encodedLength() == 32 && encoder->alignment() == 8, "the argument buffer takes 8 bytes per id: 32");

				Indium::TextureDescriptor textureDescriptor;
				textureDescriptor.textureType = Indium::TextureType::e2D;
				textureDescriptor.pixelFormat = Indium::PixelFormat::RGBA8Unorm;
				textureDescriptor.width = 2;
				textureDescriptor.height = 2;
				textureDescriptor.usage = Indium::TextureUsage::ShaderRead;
				auto texture = device->newTexture(textureDescriptor);
				auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});
				auto outBuffer = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
				auto scaleBuffer = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
				auto argumentBuffer = device->newBuffer(256, Indium::ResourceOptions::StorageModeShared);

				report(throws<std::invalid_argument>([&]() { encoder->setTexture(texture, 0); }),
					"setting a resource before setArgumentBuffer is refused");
				report(throws<std::invalid_argument>([&]() { encoder->setArgumentBuffer(device->newBuffer(16, Indium::ResourceOptions::StorageModeShared), 0); }),
					"a buffer too short for the argument buffer is refused");
				report(throws<std::invalid_argument>([&]() { encoder->setArgumentBuffer(argumentBuffer, 232); }),
					"an offset that leaves too little room is refused");

				// the argument buffer is at offset 64
				encoder->setArgumentBuffer(argumentBuffer, 64);
				std::memset(argumentBuffer->contents(), 0xcd, argumentBuffer->length());
				encoder->setTexture(texture, 0);
				encoder->setSamplerState(sampler, 1);
				encoder->setBuffer(outBuffer, 16, 2);
				encoder->setBuffers({ scaleBuffer }, { 32 }, { 3, 1 });

				auto privateBuffer = std::dynamic_pointer_cast<Indium::PrivateBuffer>(argumentBuffer);
				auto table = privateBuffer->existingArgumentTable(64);
				report(table && table->texture(0) == texture && table->sampler(1) == sampler
					&& table->buffer(2).buffer == outBuffer && table->buffer(2).offset == 16
					&& table->buffer(3).buffer == scaleBuffer && table->buffer(3).offset == 32,
					"what the encoder set is recorded for the buffer and offset");
				report(privateBuffer->existingArgumentTable(0) == nullptr, "no table exists for an offset nothing was encoded at");

				uint64_t outAddress = 0;
				uint64_t scaleAddress = 0;
				std::memcpy(&outAddress, static_cast<char*>(argumentBuffer->contents()) + 64 + 2 * 8, 8);
				std::memcpy(&scaleAddress, static_cast<char*>(argumentBuffer->contents()) + 64 + 3 * 8, 8);
				report(outAddress == outBuffer->gpuAddress() + 16 && scaleAddress == scaleBuffer->gpuAddress() + 32,
					"a pointer member's address (and offset) is written at id * 8 of the argument buffer");

				// another encoder for the same buffer and offset writes the same argument buffer
				auto second = function->newArgumentEncoder(0);
				second->setArgumentBuffer(argumentBuffer, 64);
				second->setTexture(nullptr, 0);
				report(table->texture(0) == nullptr, "a second encoder at the same buffer and offset shares the table");

				report(throws<std::invalid_argument>([&]() { encoder->setTexture(texture, 1); }), "a texture set at a sampler's id is refused");
				report(throws<std::invalid_argument>([&]() { encoder->setSamplerState(sampler, 2); }), "a sampler set at a pointer's id is refused");
				report(throws<std::invalid_argument>([&]() { encoder->setBuffer(outBuffer, 0, 0); }), "a buffer set at a texture's id is refused");
				report(throws<std::invalid_argument>([&]() { encoder->setTexture(texture, 4); }), "an id that no member has is refused");
				report(throws<std::invalid_argument>([&]() { encoder->setTextures({}, { 0, 1 }); }), "too few resources for a range are refused");
			}

			// a buffer that is its own argument buffer and the target of one of its pointers is not kept alive by the table
			{
				std::weak_ptr<Indium::Buffer> weak;
				{
					auto self = device->newBuffer(1024, Indium::ResourceOptions::StorageModeShared);
					weak = self;
					auto selfEncoder = function->newArgumentEncoder(0);
					selfEncoder->setArgumentBuffer(self, 0);
					selfEncoder->setBuffer(self, 512, 2);
				}
				report(weak.expired(), "an argument buffer that points into itself is released with the app's last reference");
			}

			// sparse ids name the slot, not the byte: the layout comes from the reflection
			{
				auto sparse = reflection;
				auto& members = sparse.functions.at("sampleThrough").argumentBuffers[0].members;
				members[2].id = 100;
				members[3].id = 200;
				auto sparseLibrary = device->newLibrary(args_spv, args_spv_len, sparse, &error);
				auto sparseEncoder = sparseLibrary ? sparseLibrary->newFunction("sampleThrough")->newArgumentEncoder(0) : nullptr;
				report(sparseEncoder && sparseEncoder->encodedLength() == 32 && sparseEncoder->alignment() == 8,
					"an argument buffer with sparse ids takes the encoded length of the reflection");
				if (sparseEncoder) {
					auto target = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
					auto pointee = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
					std::memset(target->contents(), 0, 64);
					sparseEncoder->setArgumentBuffer(target, 8);
					sparseEncoder->setBuffer(pointee, 4, 200);
					uint64_t written = 0;
					std::memcpy(&written, static_cast<char*>(target->contents()) + 8 + 24, 8);
					report(written == pointee->gpuAddress() + 4, "the address of the pointer at id 200 is written at the member's offset 24, not at id * 8");
				}
			}

			// a pointer member the function reads from the argument buffer's memory has no address block member; the
			// encoder writes the address into the memory as for any other pointer member
			{
				auto inMemory = reflection;
				auto& members = inMemory.functions.at("sampleThrough").argumentBuffers[0].members;
				members[2].addressBlockMember.reset();
				members[3].addressBlockMember.reset();
				auto inMemoryLibrary = device->newLibrary(args_spv, args_spv_len, inMemory, &error);
				auto inMemoryEncoder = inMemoryLibrary ? inMemoryLibrary->newFunction("sampleThrough")->newArgumentEncoder(0) : nullptr;
				report(inMemoryEncoder != nullptr, "pointer members without an address block member are accepted");
				if (!inMemoryEncoder) {
					std::printf("  message: '%s'\n", error.c_str());
				}
				if (inMemoryEncoder) {
					auto target = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
					auto pointee = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
					std::memset(target->contents(), 0, 64);
					inMemoryEncoder->setArgumentBuffer(target, 0);
					inMemoryEncoder->setBuffer(pointee, 8, 3);
					uint64_t written = 0;
					std::memcpy(&written, static_cast<char*>(target->contents()) + members[3].offset, 8);
					report(written == pointee->gpuAddress() + 8, "the address of a pointer member without an address block member is written to the memory");
				}
			}

			// an argument buffer whose memory the function reads shares its index with the buffer that is that memory
			{
				auto withMemory = reflection;
				auto& function = withMemory.functions.at("sampleThrough");
				function.argumentBuffers[0].index = 1;
				function.argumentBuffers[0].readsMemory = true;
				std::string message;
				auto withMemoryLibrary = device->newLibrary(args_spv, args_spv_len, withMemory, &message);
				report(withMemoryLibrary != nullptr, "an argument buffer that reads its memory is accepted at the index of its buffer");
				if (!withMemoryLibrary) {
					std::printf("  message: '%s'\n", message.c_str());
				}
			}

			// reflections that cannot describe the function are refused, each with a reason that names the problem
			auto refuses = [&](const char* what, const char* reason, const std::function<void(Indium::FunctionReflection&)>& change) {
				auto broken = reflection;
				change(broken.functions.at("sampleThrough"));
				std::string message;
				auto result = device->newLibrary(args_spv, args_spv_len, broken, &message);
				report(!result && message.find(reason) != std::string::npos, what);
				if (result || message.find(reason) == std::string::npos) {
					std::printf("  message: '%s'\n", message.c_str());
				}
			};
			refuses("an argument buffer at the index of a buffer is refused", "buffer index 1", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].index = 1;
			});
			refuses("an argument buffer that reads its memory without a buffer at its index is refused", "reads its memory, but the function has no buffer at its index", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].readsMemory = true;
			});
			refuses("two members with the same id are refused", "ids that another member has", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].members[1].id = 0;
			});
			refuses("an array member that covers the id of the next member is refused", "ids that another member has", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].members[0].arrayLength = 2;
			});
			refuses("a member with no elements is refused", "no elements", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].members[0].arrayLength = 0;
			});
			// the device's limits only matter to a pipeline: a library may have functions that are never used
			{
				auto large = reflection;
				auto& argumentBuffer = large.functions.at("sampleThrough").argumentBuffers[0];
				auto& members = argumentBuffer.members;
				members[0].arrayLength = 1u << 30;
				const size_t shift = (size_t(1) << 30) * 8 - 8;
				argumentBuffer.encodedLength += shift;
				for (size_t i = 1; i < members.size(); ++i) {
					members[i].id += (1u << 30);
					members[i].offset += shift;
				}
				std::string message;
				auto largeLibrary = device->newLibrary(args_spv, args_spv_len, large, &message);
				report(largeLibrary != nullptr, "a library with an array of more sampled images than the device has descriptors for is accepted");
				message.clear();
				if (largeLibrary) {
					try {
						device->newComputePipelineState(largeLibrary->newFunction("sampleThrough"));
					} catch (const std::exception& exception) {
						message = exception.what();
					}
				}
				report(message.find("maxPerStageDescriptorSampledImages") != std::string::npos, "a pipeline of its function is refused, naming the limit");
				if (message.find("maxPerStageDescriptorSampledImages") == std::string::npos) {
					std::printf("  message: '%s'\n", message.c_str());
				}
			}
			refuses("a buffer without an address block member next to pointer members is refused", "has to say which member of the address block", [](Indium::FunctionReflection& function) {
				function.bindings[0].addressBlockMember.reset();
			});
			refuses("an address block member past what a uniform buffer holds is refused", "which holds", [](Indium::FunctionReflection& function) {
				function.bindings[0].addressBlockMember = 100000000;
			});
			refuses("a buffer and a pointer member at one address block member are refused", "member 0 of the address block", [](Indium::FunctionReflection& function) {
				function.bindings[0].addressBlockMember = 0;
			});
			refuses("a sampled texture described as a texel buffer is refused, naming the member", "has the member 'tex' described as a sampled texel buffer", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].members[0].texelBuffer = true;
			});
			refuses("a sampled texture described as a storage image is refused", "described as a storage image, and the module declares a sampled image", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].members[0].textureAccessType = Indium::TextureAccessType::Write;
			});
			refuses("a member outside the encoded length is refused", "outside its encoded length", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].encodedLength = 24;
			});
			refuses("two members at the same bytes are refused", "at bytes that another member has", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].members[1].offset = 0;
			});
			refuses("an alignment that is not a power of two is refused", "power of two", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].alignment = 12;
			});
			refuses("two members at one descriptor binding are refused", "descriptor binding 1", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].members[1].internalIndex = 1;
			});
			refuses("a pointer array is refused", "pointer member", [](Indium::FunctionReflection& function) {
				function.argumentBuffers[0].members[2].arrayLength = 2;
				function.argumentBuffers[0].members[2].id = 5;
			});
		}

		keepPolling = false;
		device->wakeupEventLoop();
		pollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
