// A library made from an mslc module and a LibraryReflection reports the arguments the reflection lists, and
// refuses arguments that cannot belong to the function. An argument the reflection gives no type name is given
// the one the module declares for it.

#include "shaders-spv.h"

#include <indium/indium.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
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

const Indium::ArgumentInfo* findArgument(const std::vector<Indium::ArgumentInfo>& args, Indium::ArgumentKind kind, size_t index) {
	for (const auto& arg: args) {
		if (arg.kind == kind && arg.index == index) {
			return &arg;
		}
	}
	return nullptr;
}

bool vertexFormatForTypeName(const std::string& typeName, Indium::VertexFormat& outFormat, size_t& outSize) {
	if (typeName == "float4") {
		outFormat = Indium::VertexFormat::Float4;
		outSize = sizeof(float) * 4;
		return true;
	}
	if (typeName == "uint2") {
		outFormat = Indium::VertexFormat::UInt2;
		outSize = sizeof(uint32_t) * 2;
		return true;
	}
	return false;
}

// the reflection of shaders.metal: vertexMain has two vertex inputs and a buffer, fragmentMain a buffer, two
// textures and a sampler
Indium::LibraryReflection validReflection() {
	constexpr size_t noIndex = std::numeric_limits<size_t>::max();
	Indium::LibraryReflection reflection;

	auto& vert = reflection.functions["vertexMain"];
	vert.functionType = Indium::FunctionType::Vertex;
	vert.bindings.push_back(Indium::BindingDescriptor { 0, 0, noIndex, Indium::BindingType::VertexInput, Indium::TextureAccessType::Sample });
	vert.bindings.push_back(Indium::BindingDescriptor { 2, 0, noIndex, Indium::BindingType::VertexInput, Indium::TextureAccessType::Sample });
	vert.bindings.push_back(Indium::BindingDescriptor { 0, 0, noIndex, Indium::BindingType::Buffer, Indium::TextureAccessType::Sample });
	vert.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::VertexInput, 0, "pos", "float4" });
	vert.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::VertexInput, 2, "uv", "uint2" });
	vert.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::Buffer, 0, "params", "VertexParams" });

	auto& frag = reflection.functions["fragmentMain"];
	frag.functionType = Indium::FunctionType::Fragment;
	frag.bindings.push_back(Indium::BindingDescriptor { 0, 0, noIndex, Indium::BindingType::Buffer, Indium::TextureAccessType::Sample });
	frag.bindings.push_back(Indium::BindingDescriptor { 0, 1, noIndex, Indium::BindingType::Texture, Indium::TextureAccessType::Sample });
	frag.bindings.push_back(Indium::BindingDescriptor { 1, 2, noIndex, Indium::BindingType::Texture, Indium::TextureAccessType::Sample });
	frag.bindings.push_back(Indium::BindingDescriptor { 0, 3, noIndex, Indium::BindingType::Sampler, Indium::TextureAccessType::Sample });
	frag.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::Buffer, 0, "params", "FragParams" });
	frag.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::Texture, 0, "colorTex", "texture2d<float, sample>" });
	frag.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::Texture, 1, "depthTex", "depth2d<float, sample>" });
	frag.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::Sampler, 0, "samp", "" });

	return reflection;
}

// the same without the type names the module can tell
Indium::LibraryReflection reflectionWithoutTypeNames() {
	auto reflection = validReflection();
	for (auto& [name, function]: reflection.functions) {
		for (auto& argument: function.arguments) {
			if (argument.kind == Indium::ArgumentKind::VertexInput || argument.kind == Indium::ArgumentKind::Texture) {
				argument.typeName.clear();
			}
		}
	}
	return reflection;
}

} // namespace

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

		std::string error;
		auto library = device->newLibrary(shaders_spv, shaders_spv_len, validReflection(), &error);
		report(library != nullptr, "multi-entry-point mslc module loads");
		if (!library) {
			std::printf("newLibrary failed: %s\n", error.c_str());
		}

		if (library) {
			auto vertexFn = library->newFunction("vertexMain");
			auto fragFn = library->newFunction("fragmentMain");
			report(vertexFn != nullptr && fragFn != nullptr, "vertexMain and fragmentMain functions resolve");

			if (vertexFn && fragFn) {
				const auto& vArgs = vertexFn->argumentInfo();
				const auto* posArg = findArgument(vArgs, Indium::ArgumentKind::VertexInput, 0);
				const auto* uvArg = findArgument(vArgs, Indium::ArgumentKind::VertexInput, 2);
				const auto* vBufArg = findArgument(vArgs, Indium::ArgumentKind::Buffer, 0);
				report(vArgs.size() == 3
					&& posArg && posArg->name == "pos" && posArg->typeName == "float4"
					&& uvArg && uvArg->name == "uv" && uvArg->typeName == "uint2"
					&& vBufArg && vBufArg->name == "params" && vBufArg->typeName == "VertexParams",
					"vertexMain reports the vertex inputs and the buffer the reflection lists");

				const auto& fArgs = fragFn->argumentInfo();
				const auto* colorArg = findArgument(fArgs, Indium::ArgumentKind::Texture, 0);
				const auto* depthArg = findArgument(fArgs, Indium::ArgumentKind::Texture, 1);
				const auto* fBufArg = findArgument(fArgs, Indium::ArgumentKind::Buffer, 0);
				const auto* sampArg = findArgument(fArgs, Indium::ArgumentKind::Sampler, 0);
				report(fArgs.size() == 4
					&& colorArg && colorArg->name == "colorTex" && colorArg->typeName == "texture2d<float, sample>"
					&& depthArg && depthArg->name == "depthTex" && depthArg->typeName == "depth2d<float, sample>"
					&& fBufArg && fBufArg->name == "params" && fBufArg->typeName == "FragParams"
					&& sampArg && sampArg->name == "samp",
					"fragmentMain reports the textures, buffer and sampler the reflection lists");
			}
		}

		auto expectRejected = [&](const char* what, const Indium::LibraryReflection& bad) {
			std::string msg;
			auto rejected = device->newLibrary(shaders_spv, shaders_spv_len, bad, &msg);
			report(!rejected && !msg.empty(), what);
		};

		{
			auto bad = validReflection();
			bad.functions["fragmentMain"].arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::VertexInput, 0, "bad", "" });
			expectRejected("rejects a vertex input of a fragment function", bad);
		}

		{
			auto bad = validReflection();
			bad.functions["vertexMain"].arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::VertexInput, 0, "dup", "" });
			expectRejected("rejects two arguments of one function with the same kind and index", bad);
		}

		{
			auto bad = validReflection();
			bad.functions["vertexMain"].arguments.push_back(Indium::ArgumentInfo { static_cast<Indium::ArgumentKind>(99), 0, "bad", "" });
			expectRejected("rejects an argument of an unknown kind", bad);
		}

		{
			std::string error;
			auto library = device->newLibrary(shaders_spv, shaders_spv_len, reflectionWithoutTypeNames(), &error);
			report(library != nullptr, "module loads when the reflection gives no type names");
			if (!library) {
				std::printf("newLibrary failed: %s\n", error.c_str());
			}

			if (library) {
				auto vertexFn = library->newFunction("vertexMain");
				auto fragFn = library->newFunction("fragmentMain");
				report(vertexFn != nullptr && fragFn != nullptr, "vertexMain and fragmentMain resolve when the reflection gives no type names");

				if (vertexFn && fragFn) {
					const auto& vArgs = vertexFn->argumentInfo();
					const auto* posArg = findArgument(vArgs, Indium::ArgumentKind::VertexInput, 0);
					const auto* uvArg = findArgument(vArgs, Indium::ArgumentKind::VertexInput, 2);
					const auto* vBufArg = findArgument(vArgs, Indium::ArgumentKind::Buffer, 0);
					report(vArgs.size() == 3
						&& posArg && posArg->name == "pos" && posArg->typeName == "float4"
						&& uvArg && uvArg->name == "uv" && uvArg->typeName == "uint2"
						&& vBufArg && vBufArg->name == "params",
						"vertexMain argumentInfo resolves float4@0, uint2@2, and preserves buffer@0");

					const auto& fArgs = fragFn->argumentInfo();
					const auto* colorArg = findArgument(fArgs, Indium::ArgumentKind::Texture, 0);
					const auto* depthArg = findArgument(fArgs, Indium::ArgumentKind::Texture, 1);
					const auto* fBufArg = findArgument(fArgs, Indium::ArgumentKind::Buffer, 0);
					const auto* sampArg = findArgument(fArgs, Indium::ArgumentKind::Sampler, 0);
					report(fArgs.size() == 4
						&& colorArg && colorArg->name == "colorTex" && colorArg->typeName == "texture2d<float, sample>"
						&& depthArg && depthArg->name == "depthTex" && depthArg->typeName == "depth2d<float, sample>"
						&& fBufArg && fBufArg->name == "params"
						&& sampArg && sampArg->name == "samp",
						"fragmentMain argumentInfo distinguishes texture2d (depth=2) from depth2d (depth=1)");

					// Build VertexDescriptor dynamically from vertexFn->argumentInfo()
					Indium::VertexDescriptor vertexDesc;
					size_t stride = 0;
					size_t posOffset = 0;
					size_t uvOffset = 0;
					size_t resolvedInputs = 0;
					for (const auto& arg: vArgs) {
						if (arg.kind != Indium::ArgumentKind::VertexInput) {
							continue;
						}
						Indium::VertexFormat fmt = Indium::VertexFormat::Invalid;
						size_t attrSize = 0;
						if (!vertexFormatForTypeName(arg.typeName, fmt, attrSize)) {
							continue;
						}
						vertexDesc.attributes[arg.index] = Indium::VertexAttributeDescriptor { fmt, stride, 1 };
						if (arg.index == 0) {
							posOffset = stride;
						} else if (arg.index == 2) {
							uvOffset = stride;
						}
						stride += attrSize;
						++resolvedInputs;
					}
					vertexDesc.layouts[1] = Indium::VertexBufferLayoutDescriptor { stride, Indium::VertexStepFunction::PerVertex, 1 };
					report(resolvedInputs == 2 && stride == 24, "VertexDescriptor dynamically built from vertexMain argumentInfo");

					if (resolvedInputs == 2 && stride == 24) {
						auto queue = device->newCommandQueue();

						auto colorTexDesc = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 2, 2, false);
						colorTexDesc.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
						auto colorTex = device->newTexture(colorTexDesc);

						auto depthTexDesc = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, 2, 2, false);
						depthTexDesc.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
						auto depthTex = device->newTexture(depthTexDesc);

						constexpr size_t rtSize = 4;
						auto targetDesc = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, rtSize, rtSize, false);
						targetDesc.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
						auto targetTex = device->newTexture(targetDesc);

						Indium::RenderPipelineDescriptor psoDesc {};
						psoDesc.vertexFunction = vertexFn;
						psoDesc.fragmentFunction = fragFn;
						psoDesc.vertexDescriptor = vertexDesc;
						psoDesc.colorAttachments.emplace_back();
						psoDesc.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
						auto pso = device->newRenderPipelineState(psoDesc);

						auto vertexBuf = device->newBuffer(stride * 3, Indium::ResourceOptions::StorageModeShared);
						auto* vb = static_cast<uint8_t*>(vertexBuf->contents());
						const float positions[3][4] = {
							{ -1.0f, -1.0f, 0.0f, 1.0f },
							{  3.0f, -1.0f, 0.0f, 1.0f },
							{ -1.0f,  3.0f, 0.0f, 1.0f },
						};
						const uint32_t uvs[3][2] = {
							{ 128, 128 },
							{ 128, 128 },
							{ 128, 128 },
						};
						for (size_t i = 0; i < 3; ++i) {
							std::memcpy(vb + i * stride + posOffset, positions[i], sizeof(positions[i]));
							std::memcpy(vb + i * stride + uvOffset, uvs[i], sizeof(uvs[i]));
						}

						const std::array<float, 4> vertexTint { 0.5f, 1.0f, 1.0f, 1.0f };
						auto vertexParams = device->newBuffer(vertexTint.data(), sizeof(vertexTint), Indium::ResourceOptions::StorageModeShared);
						const std::array<float, 4> fragScale { 1.0f, 0.5f, 1.0f, 1.0f };
						auto fragParams = device->newBuffer(fragScale.data(), sizeof(fragScale), Indium::ResourceOptions::StorageModeShared);
						auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});

						auto readback = device->newBuffer(rtSize * rtSize * 4, Indium::ResourceOptions::StorageModeShared);
						auto cmdBuf = queue->commandBuffer();

						// Clear colorTex and depthTex to known values before sampling.
						{
							Indium::RenderPassDescriptor clearColorPass {};
							clearColorPass.colorAttachments.emplace_back();
							clearColorPass.colorAttachments[0].texture = colorTex;
							clearColorPass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
							clearColorPass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
							clearColorPass.colorAttachments[0].clearColor = Indium::ClearColor(0.8, 0.4, 0.2, 1.0);
							clearColorPass.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor();
							clearColorPass.depthAttachment->texture = depthTex;
							clearColorPass.depthAttachment->loadAction = Indium::LoadAction::Clear;
							clearColorPass.depthAttachment->storeAction = Indium::StoreAction::Store;
							clearColorPass.depthAttachment->clearDepth = 0.8;
							cmdBuf->renderCommandEncoder(clearColorPass)->endEncoding();
						}

						{
							Indium::RenderPassDescriptor drawPass {};
							drawPass.colorAttachments.emplace_back();
							drawPass.colorAttachments[0].texture = targetTex;
							drawPass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
							drawPass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
							drawPass.colorAttachments[0].clearColor = Indium::ClearColor(0.0, 0.0, 0.0, 0.0);
							auto enc = cmdBuf->renderCommandEncoder(drawPass);
							enc->setRenderPipelineState(pso);
							enc->setVertexBuffer(vertexParams, 0, 0);
							enc->setVertexBuffer(vertexBuf, 0, 1);
							enc->setFragmentBuffer(fragParams, 0, 0);
							enc->setFragmentTexture(colorTex, 0);
							enc->setFragmentTexture(depthTex, 1);
							enc->setFragmentSamplerState(sampler, 0);
							enc->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
							enc->endEncoding();
						}

						{
							auto blit = cmdBuf->blitCommandEncoder();
							blit->copy(targetTex, 0, 0, Indium::Origin { 0, 0, 0 }, Indium::Size { rtSize, rtSize, 1 },
								readback, 0, rtSize * 4, rtSize * rtSize * 4);
							blit->endEncoding();
						}

						cmdBuf->commit();
						cmdBuf->waitUntilCompleted();

						const auto* px = static_cast<const uint8_t*>(readback->contents());
						bool pixelsMatch = true;
						for (size_t i = 0; i < rtSize * rtSize; ++i) {
							int r = px[i * 4 + 0];
							int g = px[i * 4 + 1];
							int b = px[i * 4 + 2];
							int a = px[i * 4 + 3];
							if (std::abs(r - 102) > 3 || std::abs(g - 102) > 3 || std::abs(b - 51) > 3 || a != 255) {
								pixelsMatch = false;
								break;
							}
						}
						report(pixelsMatch, "draw with dynamic VertexDescriptor renders expected non-zero RGBA on Lavapipe");
					}
				}
			}


		}

		auto expectRejectedModule = [&](const char* what, const void* spv, size_t len, const Indium::LibraryReflection& bad) {
			std::string msg;
			auto rejected = device->newLibrary(spv, len, bad, &msg);
			report(!rejected && !msg.empty(), what);
		};

		{
			std::vector<uint32_t> badWords(shaders_spv_len / sizeof(uint32_t));
			std::memcpy(badWords.data(), shaders_spv, shaders_spv_len);
			// Corrupt word 5 (first instruction) with count=0.
			badWords[5] = 0x00000011;
			expectRejectedModule("rejects SPIR-V instruction with count=0", badWords.data(), badWords.size() * sizeof(uint32_t), reflectionWithoutTypeNames());
		}

		{
			// Unterminated OpEntryPoint literal string (words[5..8] with no NUL byte, plus valid vertexMain\0 at end so string search finds it).
			std::vector<uint32_t> badWords = {
				0x07230203, 0x00010500, 0x00000000, 0x00000010, 0x00000000,
				(4u << 16) | 15u, 0u, 1u, 0x41414141u,
				(4u << 16) | 15u, 4u, 2u, 0x42424242u,
			};
			const char tail[] = "vertexMain\0fragmentMain\0";
			size_t extraWords = (sizeof(tail) + 3) / 4;
			badWords.push_back((static_cast<uint32_t>(extraWords + 2) << 16) | 5u);
			badWords.push_back(1u);
			size_t oldSize = badWords.size();
			badWords.resize(oldSize + extraWords, 0);
			std::memcpy(badWords.data() + oldSize, tail, sizeof(tail));
			expectRejectedModule("rejects unterminated OpEntryPoint literal string", badWords.data(), badWords.size() * sizeof(uint32_t), reflectionWithoutTypeNames());
		}

		{
			// Two bindings share Metal texture index 0, the first one a fetch of the depth image and the second a
			// sample of the color image: the argument is the one that is sampled.
			auto shared = reflectionWithoutTypeNames();
			auto& frag = shared.functions["fragmentMain"];
			std::vector<Indium::BindingDescriptor> bindings;
			for (const auto& binding: frag.bindings) {
				if (binding.type != Indium::BindingType::Texture) {
					bindings.push_back(binding);
				}
			}
			constexpr size_t noIndex = std::numeric_limits<size_t>::max();
			bindings.push_back(Indium::BindingDescriptor { 0, 2, noIndex, Indium::BindingType::Texture, Indium::TextureAccessType::Fetch });
			bindings.push_back(Indium::BindingDescriptor { 0, 1, noIndex, Indium::BindingType::Texture, Indium::TextureAccessType::Sample });
			frag.bindings = bindings;
			std::vector<Indium::ArgumentInfo> arguments;
			for (const auto& argument: frag.arguments) {
				if (!(argument.kind == Indium::ArgumentKind::Texture && argument.index == 1)) {
					arguments.push_back(argument);
				}
			}
			frag.arguments = arguments;
			std::string sharedError;
			auto sharedLib = device->newLibrary(shaders_spv, shaders_spv_len, shared, &sharedError);
			auto sharedFrag = sharedLib ? sharedLib->newFunction("fragmentMain") : nullptr;
			const auto* sharedArg = sharedFrag ? findArgument(sharedFrag->argumentInfo(), Indium::ArgumentKind::Texture, 0) : nullptr;
			if (!sharedLib) {
				std::printf("newLibrary failed: %s\n", sharedError.c_str());
			}
			report(sharedArg && sharedArg->typeName == "texture2d<float, sample>",
				"a texture index with a fetch binding and a sample binding is typed by the sample binding");
		}

		{
			auto fetchRefl = reflectionWithoutTypeNames();
			for (auto& binding: fetchRefl.functions["fragmentMain"].bindings) {
				if (binding.type == Indium::BindingType::Texture && binding.index == 0) {
					binding.textureAccessType = Indium::TextureAccessType::Fetch;
				}
			}
			std::string fetchErr;
			auto fetchLib = device->newLibrary(shaders_spv, shaders_spv_len, fetchRefl, &fetchErr);
			auto fetchFrag = fetchLib ? fetchLib->newFunction("fragmentMain") : nullptr;
			const auto* fetchArg = fetchFrag ? findArgument(fetchFrag->argumentInfo(), Indium::ArgumentKind::Texture, 0) : nullptr;
			report(fetchArg && fetchArg->typeName == "texture2d<float, read>",
				"TextureAccessType::Fetch resolves to texture2d<float, read>");
		}

		{
			// Downgrade to SPIR-V 1.3 and strip UniformConstant globals from fragmentMain's OpEntryPoint interface.
			std::vector<uint32_t> spv13(shaders_spv_len / sizeof(uint32_t));
			std::memcpy(spv13.data(), shaders_spv, shaders_spv_len);
			spv13[1] = 0x00010300u;

			std::set<uint32_t> uniformConstantVars;
			for (size_t at = 5; at < spv13.size();) {
				uint32_t count = spv13[at] >> 16;
				uint32_t opcode = spv13[at] & 0xffff;
				if (opcode == 59 && count >= 4 && spv13[at + 3] == 0) {
					uniformConstantVars.insert(spv13[at + 2]);
				}
				at += count;
			}
			std::vector<uint32_t> stripped;
			stripped.insert(stripped.end(), spv13.begin(), spv13.begin() + 5);
			for (size_t at = 5; at < spv13.size();) {
				uint32_t count = spv13[at] >> 16;
				uint32_t opcode = spv13[at] & 0xffff;
				if (opcode == 15 && count >= 4 && spv13[at + 1] == 4) {
					size_t nameStart = at + 3;
					size_t nameEnd = nameStart;
					while (nameEnd < at + count) {
						uint32_t w = spv13[nameEnd++];
						if ((w & 0xff) == 0 || ((w >> 8) & 0xff) == 0 || ((w >> 16) & 0xff) == 0 || ((w >> 24) & 0xff) == 0) {
							break;
						}
					}
					std::vector<uint32_t> kept(spv13.begin() + at, spv13.begin() + nameEnd);
					for (size_t i = nameEnd; i < at + count; ++i) {
						if (uniformConstantVars.count(spv13[i]) == 0) {
							kept.push_back(spv13[i]);
						}
					}
					kept[0] = (static_cast<uint32_t>(kept.size()) << 16) | 15u;
					stripped.insert(stripped.end(), kept.begin(), kept.end());
				} else {
					stripped.insert(stripped.end(), spv13.begin() + at, spv13.begin() + at + count);
				}
				at += count;
			}

			std::string spv13Err;
			auto lib13 = device->newLibrary(stripped.data(), stripped.size() * sizeof(uint32_t), reflectionWithoutTypeNames(), &spv13Err);
			auto frag13 = lib13 ? lib13->newFunction("fragmentMain") : nullptr;
			const auto* c13 = frag13 ? findArgument(frag13->argumentInfo(), Indium::ArgumentKind::Texture, 0) : nullptr;
			const auto* d13 = frag13 ? findArgument(frag13->argumentInfo(), Indium::ArgumentKind::Texture, 1) : nullptr;
			report(c13 && c13->typeName == "texture2d<float, sample>" && d13 && d13->typeName == "depth2d<float, sample>",
				"SPIR-V 1.3 module omitting UniformConstant from OpEntryPoint backfills textures");
		}

		keepPolling = false;
		device->wakeupEventLoop();
		pollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
