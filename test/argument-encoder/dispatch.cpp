// A kernel with an argument buffer (args.metal) reads the texture and sampler and the pointers an ArgumentEncoder
// encoded, once the buffer is bound with setBuffer() at its index. The results are read back and compared with a
// host computation of the same texture reads.

#include "args_reflect_json.h"
#include "args_spv.h"
#include "mslc-reflection.hpp"

#include <indium/indium.hpp>
#include <indium/argument-encoder.hpp>
#include <indium/command-buffer.private.hpp>
#include <indium/compute-command-encoder.private.hpp>
#include <indium/dynamic-vk.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

// compute-to-compute barriers recorded since the last reset, to see that the resources of an argument buffer are ordered
PFN_vkCmdPipelineBarrier2 originalBarrier2;
std::mutex barrierLock;
size_t computeBarriers = 0;

void VKAPI_CALL recordBarrier2(VkCommandBuffer commandBuffer, const VkDependencyInfo* info) {
	{
		std::scoped_lock lock(barrierLock);
		for (uint32_t i = 0; i < info->memoryBarrierCount; ++i) {
			const auto& barrier = info->pMemoryBarriers[i];
			if ((barrier.srcStageMask & VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT) && (barrier.dstStageMask & VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT)
				&& !(barrier.srcStageMask & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) && (barrier.srcAccessMask & VK_ACCESS_2_SHADER_WRITE_BIT)) {
				++computeBarriers;
			}
		}
	}
	originalBarrier2(commandBuffer, info);
}

constexpr size_t width = 4;
constexpr float poison = -1234.5f;

// out[i] = texel(i).r * scale[0] + texel(i).g * scale[1]; the sampler is nearest, so the texel is the one at x = i
bool matches(const float* result, const uint8_t* texels, float scale0, float scale1) {
	for (size_t i = 0; i < width; ++i) {
		float expected = (texels[i * 4] / 255.0f) * scale0 + (texels[i * 4 + 1] / 255.0f) * scale1;
		// a NaN compares false with everything, so it has to be rejected by itself
		if (std::isnan(result[i]) || std::fabs(result[i] - expected) > 1e-5f) {
			return false;
		}
	}
	return true;
}

}

int main() {
	Indium::init(nullptr, 0, !!getenv("INDIUM_TEST_VALIDATION"));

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

		auto reflection = MslcReflection::read(std::string(reinterpret_cast<const char*>(args_reflect_json), args_reflect_json_len));
		std::string error;
		auto library = device->newLibrary(args_spv, args_spv_len, reflection, &error);
		auto function = library ? library->newFunction("sampleThrough") : nullptr;
		report(function != nullptr, "the mslc library loads");

		if (function) {
			auto pipeline = device->newComputePipelineState(function);
			auto queue = device->newCommandQueue();

			auto makeTexture = [&](const uint8_t* texels) {
				Indium::TextureDescriptor descriptor;
				descriptor.pixelFormat = Indium::PixelFormat::RGBA8Unorm;
				descriptor.width = width;
				descriptor.height = 1;
				descriptor.usage = Indium::TextureUsage::ShaderRead;
				auto texture = device->newTexture(descriptor);
				texture->replaceRegion(Indium::Region::make2D(0, 0, width, 1), 0, texels, width * 4);
				return texture;
			};
			auto makeFloats = [&](float a, float b) {
				auto buffer = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
				auto contents = static_cast<float*>(buffer->contents());
				std::memset(contents, 0, 64);
				contents[0] = a;
				contents[1] = b;
				return buffer;
			};

			uint8_t texelsA[width * 4] = { 255, 0, 0, 255,  0, 255, 0, 255,  51, 102, 153, 255,  204, 51, 0, 255 };
			uint8_t texelsB[width * 4] = { 0, 255, 0, 255,  255, 255, 0, 255,  10, 20, 30, 255,  0, 0, 0, 255 };
			auto textureA = makeTexture(texelsA);
			auto textureB = makeTexture(texelsB);
			auto viewA = textureA->newTextureView(Indium::PixelFormat::RGBA8Unorm);
			auto declared = makeTexture(texelsB);
			report(viewA && viewA->parentTexture() == textureA, "an indirect texture view resolves to its exact root");

			auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});
			auto scaleA = makeFloats(2.0f, 3.0f);
			auto scaleB = makeFloats(0.5f, 10.0f);
			auto outA = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
			auto outB = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
			std::fill_n(static_cast<float*>(outA->contents()), 16, poison);
			std::fill_n(static_cast<float*>(outB->contents()), 16, poison);

			// two argument buffers of one buffer, at offsets 0 and 64, with different resources
			auto argumentBuffer = device->newBuffer(256, Indium::ResourceOptions::StorageModeShared);
			auto encoder = function->newArgumentEncoder(0);
			encoder->setArgumentBuffer(argumentBuffer, 0);
			encoder->setTexture(viewA, 0);
			encoder->setSamplerState(sampler, 1);
			encoder->setBuffer(outA, 0, 2);
			encoder->setBuffer(scaleA, 0, 3);
			encoder->setArgumentBuffer(argumentBuffer, 64);
			encoder->setTexture(textureB, 0);
			encoder->setSamplerState(sampler, 1);
			encoder->setBuffer(outB, 0, 2);
			encoder->setBuffer(scaleB, 0, 3);

			uint32_t widthValue = width;
			bool firstDispatch = true;
			auto dispatch = [&](size_t argumentBufferOffset) {
				auto commandBuffer = queue->commandBuffer();
				auto compute = commandBuffer->computeCommandEncoder();
				compute->setComputePipelineState(pipeline);
				if (firstDispatch) {
					compute->useResource(declared, Indium::ResourceUsage::Read);
				}
				compute->setBuffer(argumentBuffer, argumentBufferOffset, 0);
				compute->setBytes(&widthValue, sizeof(widthValue), 1);
				compute->dispatchThreadgroups(Indium::Size { width, 1, 1 }, Indium::Size { 1, 1, 1 });
				compute->endEncoding();
				auto internal = std::static_pointer_cast<Indium::PrivateCommandBuffer>(commandBuffer);
				if (firstDispatch) {
					const auto& direct = std::static_pointer_cast<Indium::PrivateComputeCommandEncoder>(compute)->usedTextures();
					const auto roots = internal->copyReferencedTextureRoots();
					report(direct.empty(), "the original compute direct-texture list remains unchanged");
					report(roots && roots->size() == 2 && std::find(roots->begin(), roots->end(), textureA) != roots->end() &&
						std::find(roots->begin(), roots->end(), declared) != roots->end(),
						"the command collector records the argument view root and declared texture once each");
				}
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				if (firstDispatch) {
					report(internal->copyReferencedTextureRoots().value().empty(),
						"the command releases its root census at retirement");
					firstDispatch = false;
				}
			};

			dispatch(0);
			auto resultA = static_cast<const float*>(outA->contents());
			report(matches(resultA, texelsA, 2.0f, 3.0f), "the argument buffer at offset 0 binds its texture, sampler and pointers");
			report(resultA[0] == 2.0f, "the first texel (red) times the first scale is exact");
			report(std::isnan(poison) == false && static_cast<const float*>(outB->contents())[0] == poison,
				"the second argument buffer's output is untouched by the first dispatch");

			dispatch(64);
			auto resultB = static_cast<const float*>(outB->contents());
			report(matches(resultB, texelsB, 0.5f, 10.0f), "the argument buffer at offset 64 binds its own resources");

			// negative controls: the comparison fires on a wrong table, and the first table did not change
			report(!matches(resultB, texelsA, 2.0f, 3.0f), "negative control: the second dispatch does not match the first's inputs");
			report(matches(resultA, texelsA, 2.0f, 3.0f), "the first dispatch's output was not overwritten by the second");

			// change what the argument buffer holds after the first dispatch, and dispatch again: the encoder is
			// read when the buffer is bound, so the new resources are used
			encoder->setArgumentBuffer(argumentBuffer, 0);
			encoder->setTexture(textureB, 0);
			encoder->setBuffer(scaleB, 0, 3);
			dispatch(0);
			report(matches(resultA, texelsB, 0.5f, 10.0f), "resources encoded after an earlier dispatch are used by the next one");

			// what an encode after a dispatch call but before the commit does: the dispatch is not changed (documented in
			// argument-encoder.hpp), the next one sees it
			{
				encoder->setArgumentBuffer(argumentBuffer, 0);
				encoder->setTexture(textureA, 0);
				encoder->setBuffer(scaleA, 0, 3);
				std::fill_n(static_cast<float*>(outA->contents()), 16, poison);
				auto commandBuffer = queue->commandBuffer();
				auto compute = commandBuffer->computeCommandEncoder();
				compute->setComputePipelineState(pipeline);
				compute->setBuffer(argumentBuffer, 0, 0);
				compute->setBytes(&widthValue, sizeof(widthValue), 1);
				compute->dispatchThreadgroups(Indium::Size { width, 1, 1 }, Indium::Size { 1, 1, 1 });
				encoder->setTexture(textureB, 0);
				compute->endEncoding();
				auto internal = std::static_pointer_cast<Indium::PrivateCommandBuffer>(commandBuffer);
				const auto roots = internal->copyReferencedTextureRoots();
				report(roots && roots->size() == 1 && roots->front() == textureA,
					"the collector preserves the texture encoded before a later table rewrite");
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				report(matches(static_cast<const float*>(outA->contents()), texelsA, 2.0f, 3.0f),
					"an encode after the dispatch call and before the commit is not seen by that dispatch");
			}

			// resource IDs and addresses: what an app writes to an argument buffer itself, or copies there, binds
			{
				auto run = [&](const std::shared_ptr<Indium::Buffer>& arguments) {
					std::fill_n(static_cast<float*>(outA->contents()), 16, poison);
					auto commandBuffer = queue->commandBuffer();
					auto compute = commandBuffer->computeCommandEncoder();
					compute->setComputePipelineState(pipeline);
					compute->setBuffer(arguments, 0, 0);
					compute->setBytes(&widthValue, sizeof(widthValue), 1);
					compute->dispatchThreadgroups(Indium::Size { width, 1, 1 }, Indium::Size { 1, 1, 1 });
					compute->endEncoding();
					commandBuffer->commit();
					commandBuffer->waitUntilCompleted();
					return static_cast<const float*>(outA->contents());
				};

				const uint64_t idA = Indium::textureResourceID(textureA);
				const uint64_t idB = Indium::textureResourceID(textureB);
				const uint64_t idSampler = Indium::samplerResourceID(sampler);
				report(idA && idB && idSampler && idA != idB && idA != idSampler && idB != idSampler
					&& Indium::textureResourceID(textureA) == idA && Indium::textureResourceID(nullptr) == 0,
					"resource IDs are stable, distinct between textures and samplers, and 0 for nothing");

				auto written = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
				uint64_t values[4] = { idA, idSampler, outA->gpuAddress(), scaleA->gpuAddress() };
				std::memcpy(written->contents(), values, sizeof(values));
				report(matches(run(written), texelsA, 2.0f, 3.0f), "resource IDs and addresses written by the app bind their resources");

				values[0] = idB;
				values[3] = scaleB->gpuAddress();
				std::memcpy(written->contents(), values, sizeof(values));
				report(matches(run(written), texelsB, 0.5f, 10.0f), "the app's later writes are used");

				auto encoded = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
				auto recorder = function->newArgumentEncoder(0);
				recorder->setArgumentBuffer(encoded, 0);
				recorder->setTexture(textureA, 0);
				recorder->setSamplerState(sampler, 1);
				recorder->setBuffer(outA, 0, 2);
				recorder->setBuffer(scaleA, 0, 3);
				auto copy = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
				std::memcpy(copy->contents(), encoded->contents(), 64);
				report(matches(run(copy), texelsA, 2.0f, 3.0f), "a copied argument buffer binds what was encoded into the original");
				std::memcpy(encoded->contents(), &idB, sizeof(idB));
				report(matches(run(encoded), texelsB, 2.0f, 3.0f), "a resource ID written over an encoded slot wins");

				// an encoder made from members alone, in the order and layout of the struct in args.metal
				using Kind = Indium::ArgumentBufferMemberKind;
				auto described = device->newArgumentEncoder({ { 0, 1, Kind::Texture }, { 1, 1, Kind::Sampler }, { 2, 1, Kind::Pointer }, { 3, 1, Kind::Pointer } });
				report(described && described->encodedLength() == 32 && described->alignment() == 8,
					"an encoder for argument descriptors takes 8 bytes per element");
				if (described) {
					auto target = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
					described->setArgumentBuffer(target, 0);
					described->setTexture(textureB, 0);
					described->setSamplerState(sampler, 1);
					described->setBuffer(outA, 0, 2);
					described->setBuffer(scaleB, 0, 3);
					report(matches(run(target), texelsB, 0.5f, 10.0f), "what a descriptor encoder encodes binds to a function's argument buffer");
				}
				// ids out of order: the layout follows the list
				auto shuffled = device->newArgumentEncoder({ { 2, 1, Kind::Pointer }, { 0, 1, Kind::Pointer }, { 1, 1, Kind::Texture } });
				if (shuffled) {
					auto target = device->newBuffer(24, Indium::ResourceOptions::StorageModeShared);
					std::memset(target->contents(), 0, 24);
					shuffled->setArgumentBuffer(target, 0);
					shuffled->setBuffer(outA, 0, 0);
					shuffled->setTexture(textureB, 1);
					const auto slots = static_cast<const uint64_t*>(target->contents());
					report(slots[0] == 0 && slots[1] == outA->gpuAddress() && slots[2] == Indium::textureResourceID(textureB),
						"a descriptor encoder lays its members out in the order they are listed");
				} else {
					report(false, "a descriptor encoder takes ids out of order");
				}
				report(!device->newArgumentEncoder({}) && !device->newArgumentEncoder({ { 0, 0, Kind::Texture } })
					&& !device->newArgumentEncoder({ { 0, 2, Kind::Texture }, { 1, 1, Kind::Sampler } })
					&& !device->newArgumentEncoder({ { 4, 1, Kind::Texture }, { 4, 1, Kind::Sampler } }),
					"no members, an empty member and overlapping ids are refused");
			}

			// the buffers an argument buffer points to are ordered like the ones bound by index: one dispatch writes
			// outA through its argument buffer, and the next reads it through the pointer of another one
			{
				Indium::DynamicVK::vkCmdPipelineBarrier2.resolve();
				originalBarrier2 = reinterpret_cast<PFN_vkCmdPipelineBarrier2>(Indium::DynamicVK::vkCmdPipelineBarrier2.pointer);
				Indium::DynamicVK::vkCmdPipelineBarrier2.pointer = reinterpret_cast<void*>(recordBarrier2);

				auto otherArguments = device->newBuffer(256, Indium::ResourceOptions::StorageModeShared);
				auto unrelated = makeFloats(1.0f, 1.0f);
				// a buffer for each dispatch, as a buffer bound by index counts as written, and one shared by both would order them
				auto widthBuffers = { device->newBuffer(16, Indium::ResourceOptions::StorageModeShared), device->newBuffer(16, Indium::ResourceOptions::StorageModeShared) };
				for (const auto& widthBuffer: widthBuffers) {
					std::memcpy(widthBuffer->contents(), &widthValue, sizeof(widthValue));
				}
				auto run = [&](const std::shared_ptr<Indium::Buffer>& readThrough) {
					// the first dispatch writes through outA, the second reads readThrough as its scale
					encoder->setArgumentBuffer(argumentBuffer, 0);
					encoder->setTexture(textureA, 0);
					encoder->setBuffer(outA, 0, 2);
					encoder->setBuffer(scaleA, 0, 3);
					encoder->setArgumentBuffer(otherArguments, 0);
					encoder->setTexture(textureA, 0);
					encoder->setSamplerState(sampler, 1);
					encoder->setBuffer(outB, 0, 2);
					encoder->setBuffer(readThrough, 0, 3);

					{
						std::scoped_lock lock(barrierLock);
						computeBarriers = 0;
					}
					auto commandBuffer = queue->commandBuffer();
					auto compute = commandBuffer->computeCommandEncoder();
					compute->setComputePipelineState(pipeline);
					compute->setBuffer(*widthBuffers.begin(), 0, 1);
					compute->setBuffer(argumentBuffer, 0, 0);
					compute->dispatchThreadgroups(Indium::Size { width, 1, 1 }, Indium::Size { 1, 1, 1 });
					compute->setBuffer(otherArguments, 0, 0);
					compute->setBuffer(*(widthBuffers.begin() + 1), 0, 1);
					compute->dispatchThreadgroups(Indium::Size { width, 1, 1 }, Indium::Size { 1, 1, 1 });
					compute->endEncoding();
					commandBuffer->commit();
					commandBuffer->waitUntilCompleted();
					std::scoped_lock lock(barrierLock);
					return computeBarriers;
				};
				auto ordered = run(outA);
				auto unordered = run(unrelated);
				Indium::DynamicVK::vkCmdPipelineBarrier2.pointer = reinterpret_cast<void*>(originalBarrier2);
				report(ordered >= 1, "a buffer written through one argument buffer and read through another is ordered by a barrier");
				report(unordered == 0, "negative control: no barrier between dispatches of unrelated buffers");
			}
		}

		keepPolling = false;
		device->wakeupEventLoop();
		pollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
