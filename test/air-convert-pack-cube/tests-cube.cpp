// Copyright (C) 2026 Lubos Dolezel

#include "harness.hpp"

#include <cstring>

namespace AirTest {
namespace {

std::vector<uint8_t> buildCubeWriteKernel(float baseOffset, unsigned coordX, unsigned coordY) {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 1, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	LLVMTypeRef writeParams[] = { kb.ptrGlobal, kb.v2i32, kb.i32, kb.v4f32, kb.i32, kb.i32 };
	auto writeCube = LLVMAddFunction(kb.m, "air.write_texture_cube.v4f32", LLVMFunctionType(kb.voidType, writeParams, 6, 0));

	LLVMValueRef coordElems[] = { LLVMConstInt(kb.i32, coordX, 0), LLVMConstInt(kb.i32, coordY, 0) };
	auto coord = LLVMConstVector(coordElems, 2);
	for (unsigned face = 0; face < 6; ++face) {
		LLVMValueRef colorElems[] = {
			LLVMConstReal(kb.f32, baseOffset + 10.0f * face + 1.0f),
			LLVMConstReal(kb.f32, baseOffset + 10.0f * face + 2.0f),
			LLVMConstReal(kb.f32, baseOffset + 10.0f * face + 3.0f),
			LLVMConstReal(kb.f32, baseOffset + 10.0f * face + 4.0f),
		};
		LLVMValueRef args[] = {
			LLVMGetParam(k, 0), coord, LLVMConstInt(kb.i32, face, 0),
			LLVMConstVector(colorElems, 4), LLVMConstInt(kb.i32, 0, 0), LLVMConstInt(kb.i32, 2, 0),
		};
		LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(writeCube), writeCube, args, 6, "");
	}

	return kb.finish(k, { kb.textureMeta(0, 0, "air.write", "texturecube<float, write>", "dstCube") });
}

std::vector<uint8_t> buildCubeReadKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal, kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 2, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	LLVMTypeRef readParams[] = { kb.ptrGlobal, kb.v2i32, kb.i32, kb.i32, kb.i32 };
	auto readCube = LLVMAddFunction(kb.m, "air.read_texture_cube.v4f32", LLVMFunctionType(kb.v4f32, readParams, 5, 0));
	LLVMTypeRef queryLodParams[] = { kb.ptrGlobal, kb.i32 };
	auto getWidth = LLVMAddFunction(kb.m, "air.get_width_texture_cube", LLVMFunctionType(kb.i32, queryLodParams, 2, 0));
	auto getHeight = LLVMAddFunction(kb.m, "air.get_height_texture_cube", LLVMFunctionType(kb.i32, queryLodParams, 2, 0));
	auto getLevels = LLVMAddFunction(kb.m, "air.get_num_mip_levels_texture_cube", LLVMFunctionType(kb.i32, &kb.ptrGlobal, 1, 0));

	LLVMValueRef c0[] = { LLVMConstInt(kb.i32, 1, 0), LLVMConstInt(kb.i32, 0, 0) };
	LLVMValueRef c1[] = { LLVMConstInt(kb.i32, 0, 0), LLVMConstInt(kb.i32, 0, 0) };
	LLVMValueRef coords[2] = { LLVMConstVector(c0, 2), LLVMConstVector(c1, 2) };
	for (unsigned lod = 0; lod < 2; ++lod) {
		for (unsigned face = 0; face < 6; ++face) {
			LLVMValueRef args[] = {
				LLVMGetParam(k, 0), coords[lod], LLVMConstInt(kb.i32, face, 0),
				LLVMConstInt(kb.i32, lod, 0), LLVMConstInt(kb.i32, 1, 0),
			};
			auto v = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(readCube), readCube, args, 5, "");
			LLVMBuildStore(kb.b, v, kb.ptrAt(LLVMGetParam(k, 1), kb.v4f32, lod * 6 + face));
		}
	}
	LLVMValueRef q0[] = { LLVMGetParam(k, 0), LLVMConstInt(kb.i32, 0, 0) };
	LLVMValueRef q1[] = { LLVMGetParam(k, 0), LLVMConstInt(kb.i32, 1, 0) };
	LLVMValueRef texArg = LLVMGetParam(k, 0);
	LLVMValueRef summary = LLVMGetUndef(kb.v4f32);
	summary = LLVMBuildInsertElement(kb.b, summary, LLVMBuildSIToFP(kb.b, LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(getWidth), getWidth, q0, 2, ""), kb.f32, ""), LLVMConstInt(kb.i32, 0, 0), "");
	summary = LLVMBuildInsertElement(kb.b, summary, LLVMBuildSIToFP(kb.b, LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(getHeight), getHeight, q0, 2, ""), kb.f32, ""), LLVMConstInt(kb.i32, 1, 0), "");
	summary = LLVMBuildInsertElement(kb.b, summary, LLVMBuildSIToFP(kb.b, LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(getWidth), getWidth, q1, 2, ""), kb.f32, ""), LLVMConstInt(kb.i32, 2, 0), "");
	summary = LLVMBuildInsertElement(kb.b, summary, LLVMBuildSIToFP(kb.b, LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(getLevels), getLevels, &texArg, 1, ""), kb.f32, ""), LLVMConstInt(kb.i32, 3, 0), "");
	LLVMBuildStore(kb.b, summary, kb.ptrAt(LLVMGetParam(k, 1), kb.v4f32, 12));

	return kb.finish(k, {
		kb.textureMeta(0, 0, "air.read", "texturecube<float, read>", "srcCube"),
		kb.bufferMeta(1, 0, "float4", 16, 16, "out"),
	});
}

std::vector<uint8_t> buildCubeReadWriteKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal, kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 2, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	LLVMTypeRef writeParams[] = { kb.ptrGlobal, kb.v2i32, kb.i32, kb.v4f32, kb.i32, kb.i32 };
	auto writeCube = LLVMAddFunction(kb.m, "air.write_texture_cube.v4f32", LLVMFunctionType(kb.voidType, writeParams, 6, 0));
	LLVMTypeRef readParams[] = { kb.ptrGlobal, kb.v2i32, kb.i32, kb.i32 };
	auto readCube = LLVMAddFunction(kb.m, "air.read_texture_cube.v4f32", LLVMFunctionType(kb.v4f32, readParams, 4, 0));

	LLVMValueRef coordElems[] = { LLVMConstInt(kb.i32, 1, 0), LLVMConstInt(kb.i32, 0, 0) };
	auto coord = LLVMConstVector(coordElems, 2);
	for (unsigned face = 0; face < 6; ++face) {
		LLVMValueRef colorElems[] = {
			LLVMConstReal(kb.f32, 50.0f + face), LLVMConstReal(kb.f32, 60.0f + face),
			LLVMConstReal(kb.f32, 70.0f + face), LLVMConstReal(kb.f32, 80.0f + face),
		};
		LLVMValueRef wArgs[] = {
			LLVMGetParam(k, 0), coord, LLVMConstInt(kb.i32, face, 0),
			LLVMConstVector(colorElems, 4), LLVMConstInt(kb.i32, 0, 0), LLVMConstInt(kb.i32, 2, 0),
		};
		LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(writeCube), writeCube, wArgs, 6, "");
		LLVMValueRef rArgs[] = { LLVMGetParam(k, 0), coord, LLVMConstInt(kb.i32, face, 0), LLVMConstInt(kb.i32, 2, 0) };
		auto v = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(readCube), readCube, rArgs, 4, "");
		LLVMBuildStore(kb.b, v, kb.ptrAt(LLVMGetParam(k, 1), kb.v4f32, face));
	}

	return kb.finish(k, {
		kb.textureMeta(0, 0, "air.read_write", "texturecube<float, read_write>", "rwCube"),
		kb.bufferMeta(1, 0, "float4", 16, 16, "out"),
	});
}

std::vector<uint8_t> buildCubeArrayWriteKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 1, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	LLVMTypeRef writeParams[] = { kb.ptrGlobal, kb.v2i32, kb.i32, kb.i32, kb.v4f32, kb.i32, kb.i32 };
	auto writeArr = LLVMAddFunction(kb.m, "air.write_texture_cube_array.v4f32", LLVMFunctionType(kb.voidType, writeParams, 7, 0));

	LLVMValueRef coordElems[] = { LLVMConstInt(kb.i32, 1, 0), LLVMConstInt(kb.i32, 0, 0) };
	auto coord = LLVMConstVector(coordElems, 2);
	for (unsigned slice = 0; slice < 2; ++slice) {
		for (unsigned face = 0; face < 6; ++face) {
			float v = 200.0f + 100.0f * slice + 10.0f * face;
			LLVMValueRef colorElems[] = { LLVMConstReal(kb.f32, v + 1.0f), LLVMConstReal(kb.f32, v + 2.0f), LLVMConstReal(kb.f32, v + 3.0f), LLVMConstReal(kb.f32, v + 4.0f) };
			LLVMValueRef args[] = { LLVMGetParam(k, 0), coord, LLVMConstInt(kb.i32, face, 0), LLVMConstInt(kb.i32, slice, 0), LLVMConstVector(colorElems, 4), LLVMConstInt(kb.i32, 0, 0), LLVMConstInt(kb.i32, 2, 0) };
			LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(writeArr), writeArr, args, 7, "");
		}
	}

	return kb.finish(k, { kb.textureMeta(0, 0, "air.write", "texturecube_array<float, write>", "dstCubeArr") });
}

std::vector<uint8_t> buildCubeArrayReadKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal, kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 2, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	LLVMTypeRef readParams[] = { kb.ptrGlobal, kb.v2i32, kb.i32, kb.i32, kb.i32, kb.i32 };
	auto readArr = LLVMAddFunction(kb.m, "air.read_texture_cube_array.v4f32", LLVMFunctionType(kb.v4f32, readParams, 6, 0));
	auto getArraySize = LLVMAddFunction(kb.m, "air.get_array_size_texture_cube_array", LLVMFunctionType(kb.i32, &kb.ptrGlobal, 1, 0));

	LLVMValueRef coordElems[] = { LLVMConstInt(kb.i32, 1, 0), LLVMConstInt(kb.i32, 0, 0) };
	auto coord = LLVMConstVector(coordElems, 2);
	for (unsigned slice = 0; slice < 2; ++slice) {
		for (unsigned face = 0; face < 6; ++face) {
			LLVMValueRef args[] = {
				LLVMGetParam(k, 0), coord, LLVMConstInt(kb.i32, face, 0), LLVMConstInt(kb.i32, slice, 0),
				LLVMConstInt(kb.i32, 0, 0), LLVMConstInt(kb.i32, 1, 0),
			};
			auto v = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(readArr), readArr, args, 6, "");
			LLVMBuildStore(kb.b, v, kb.ptrAt(LLVMGetParam(k, 1), kb.v4f32, slice * 6 + face));
		}
	}
	LLVMValueRef texArg = LLVMGetParam(k, 0);
	auto arrSz = LLVMBuildSIToFP(kb.b, LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(getArraySize), getArraySize, &texArg, 1, ""), kb.f32, "");
	LLVMValueRef summary = LLVMBuildInsertElement(kb.b, LLVMConstNull(kb.v4f32), arrSz, LLVMConstInt(kb.i32, 0, 0), "");
	LLVMBuildStore(kb.b, summary, kb.ptrAt(LLVMGetParam(k, 1), kb.v4f32, 12));

	return kb.finish(k, {
		kb.textureMeta(0, 0, "air.read", "texturecube_array<float, read>", "srcCubeArr"),
		kb.bufferMeta(1, 0, "float4", 16, 16, "out"),
	});
}

std::vector<uint8_t> buildInvalidSampledCubeReadKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal, kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 2, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	LLVMTypeRef readParams[] = { kb.ptrGlobal, kb.v2i32, kb.i32, kb.i32, kb.i32 };
	auto readCube = LLVMAddFunction(kb.m, "air.read_texture_cube.v4f32", LLVMFunctionType(kb.v4f32, readParams, 5, 0));
	LLVMValueRef coordElems[] = { LLVMConstInt(kb.i32, 0, 0), LLVMConstInt(kb.i32, 0, 0) };
	LLVMValueRef args[] = {
		LLVMGetParam(k, 0), LLVMConstVector(coordElems, 2), LLVMConstInt(kb.i32, 0, 0),
		LLVMConstInt(kb.i32, 0, 0), LLVMConstInt(kb.i32, 1, 0),
	};
	auto v = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(readCube), readCube, args, 5, "");
	LLVMBuildStore(kb.b, v, kb.ptrAt(LLVMGetParam(k, 1), kb.v4f32, 0));

	return kb.finish(k, {
		kb.textureMeta(0, 0, "air.sample", "texturecube<float, sample>", "srcCube"),
		kb.bufferMeta(1, 0, "float4", 16, 16, "out"),
	});
}

std::vector<uint8_t> buildInvalidCubeArraySizeOnSingleCubeKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal, kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 2, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	auto q = LLVMAddFunction(kb.m, "air.get_array_size_texture_cube", LLVMFunctionType(kb.i32, &kb.ptrGlobal, 1, 0));
	LLVMValueRef texArg = LLVMGetParam(k, 0);
	LLVMBuildStore(kb.b, LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(q), q, &texArg, 1, ""), LLVMGetParam(k, 1));

	return kb.finish(k, {
		kb.textureMeta(0, 0, "air.read", "texturecube<float, read>", "srcCube"),
		kb.bufferMeta(1, 0, "uint", 4, 4, "out"),
	});
}

std::vector<uint8_t> buildInvalidCubeWriteOn2DTextureKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 1, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	LLVMTypeRef writeParams[] = { kb.ptrGlobal, kb.v2i32, kb.i32, kb.v4f32, kb.i32, kb.i32 };
	auto writeCube = LLVMAddFunction(kb.m, "air.write_texture_cube.v4f32", LLVMFunctionType(kb.voidType, writeParams, 6, 0));
	LLVMValueRef coordElems[] = { LLVMConstInt(kb.i32, 0, 0), LLVMConstInt(kb.i32, 0, 0) };
	LLVMValueRef args[] = {
		LLVMGetParam(k, 0), LLVMConstVector(coordElems, 2), LLVMConstInt(kb.i32, 0, 0),
		LLVMConstNull(kb.v4f32), LLVMConstInt(kb.i32, 0, 0), LLVMConstInt(kb.i32, 2, 0),
	};
	LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(writeCube), writeCube, args, 6, "");

	return kb.finish(k, { kb.textureMeta(0, 0, "air.write", "texture2d<float, write>", "dst2d") });
}

} // namespace

void runCubeTranslationTests(const char* spirvVal) {
	Iridium::OutputInfo cubeReadInfo;
	report(translateAndValidate(spirvVal, buildCubeWriteKernel(0.0f, 1, 0)), "cube write translates and passes spirv-val");
	report(translateAndValidate(spirvVal, buildCubeReadKernel(), &cubeReadInfo), "cube read translates and passes spirv-val");
	bool hasFetch = false;
	if (auto it = cubeReadInfo.functionInfos.find("kernelMain"); it != cubeReadInfo.functionInfos.end()) {
		for (const auto& b: it->second.bindings) {
			hasFetch = hasFetch || (b.type == Iridium::BindingType::Texture && b.textureAccessType == Iridium::TextureAccessType::Fetch);
		}
	}
	report(hasFetch, "cube access::read reflects as TextureAccessType::Fetch");
	report(translateAndValidate(spirvVal, buildCubeReadWriteKernel()), "cube read_write translates and passes spirv-val");
	report(translateAndValidate(spirvVal, buildCubeArrayWriteKernel()), "cube-array write translates and passes spirv-val");
	report(translateAndValidate(spirvVal, buildCubeArrayReadKernel()), "cube-array read translates and passes spirv-val");
	report(!translateAndValidate(spirvVal, buildInvalidSampledCubeReadKernel()), "sampled cube integer read is rejected cleanly");
	report(!translateAndValidate(spirvVal, buildInvalidCubeArraySizeOnSingleCubeKernel()), "get_array_size on non-array fetched cube is rejected cleanly");
	report(!translateAndValidate(spirvVal, buildInvalidCubeWriteOn2DTextureKernel()), "cube write on 2D texture is rejected cleanly");
}

void runCubeGpuTests(Indium::Device& device, Indium::CommandQueue& queue) {
	// cube write (storage) + cube read (Fetch face-array view) across mip 0 (1,0) and mip 1 (0,0)
	{
		auto w0LibBytes = buildCubeWriteKernel(0.0f, 1, 0);
		auto w1LibBytes = buildCubeWriteKernel(100.0f, 0, 0);
		auto rLibBytes = buildCubeReadKernel();
		auto w0Lib = device.newLibrary(w0LibBytes.data(), w0LibBytes.size());
		auto w1Lib = device.newLibrary(w1LibBytes.data(), w1LibBytes.size());
		auto rLib = device.newLibrary(rLibBytes.data(), rLibBytes.size());
		auto w0Pso = w0Lib ? device.newComputePipelineState(w0Lib->newFunction("kernelMain")) : nullptr;
		auto w1Pso = w1Lib ? device.newComputePipelineState(w1Lib->newFunction("kernelMain")) : nullptr;
		auto rPso = rLib ? device.newComputePipelineState(rLib->newFunction("kernelMain")) : nullptr;
		report(w0Pso && w1Pso && rPso, "GPU: cube write and read pipelines build");
		if (w0Pso && w1Pso && rPso) {
			auto desc = Indium::TextureDescriptor::textureCubeDescriptor(Indium::PixelFormat::RGBA32Float, 2, true);
			desc.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
			auto cube = device.newTexture(desc);
			auto cubeMip0 = cube->newTextureView(Indium::PixelFormat::RGBA32Float, Indium::TextureType::eCube, Indium::Range<size_t> { 0, 1 }, Indium::Range<size_t> { 0, 6 });
			auto cubeMip1 = cube->newTextureView(Indium::PixelFormat::RGBA32Float, Indium::TextureType::eCube, Indium::Range<size_t> { 1, 1 }, Indium::Range<size_t> { 0, 6 });
			auto out = device.newBuffer(13 * 4 * sizeof(float), Indium::ResourceOptions::StorageModeShared);
			std::memset(out->contents(), 0, 13 * 4 * sizeof(float));

			auto cmd = queue.commandBuffer();
			auto enc = cmd->computeCommandEncoder();
			enc->setComputePipelineState(w0Pso);
			enc->setTexture(cubeMip0, 0);
			enc->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
			enc->setComputePipelineState(w1Pso);
			enc->setTexture(cubeMip1, 0);
			enc->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
			enc->setComputePipelineState(rPso);
			enc->setTexture(cube, 0);
			enc->setBuffer(out, 0, 0);
			enc->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
			enc->endEncoding();
			cmd->commit();
			cmd->waitUntilCompleted();

			const auto* got = static_cast<const float*>(out->contents());
			bool ok = true;
			for (unsigned lod = 0; lod < 2; ++lod) {
				float base = lod == 0 ? 0.0f : 100.0f;
				for (unsigned face = 0; face < 6; ++face) {
					const float* px = got + (lod * 6 + face) * 4;
					for (unsigned c = 0; c < 4; ++c) {
						float want = base + 10.0f * face + (c + 1.0f);
						if (px[c] != want) {
							std::printf("     cube lod %u face %u ch %u: got %g want %g\n", lod, face, c, px[c], want);
							ok = false;
						}
					}
				}
			}
			const float* q = got + 12 * 4;
			bool qOk = (q[0] == 2.0f && q[1] == 2.0f && q[2] == 1.0f && q[3] == 2.0f);
			report(ok && qOk, "GPU: air.write_texture_cube and air.read_texture_cube round-trip all 6 faces x 2 mips + queries");
		}
	}

	// cube read_write (storage read + write) at (1, 0)
	{
		auto rwBytes = buildCubeReadWriteKernel();
		auto rwLib = device.newLibrary(rwBytes.data(), rwBytes.size());
		auto rwPso = rwLib ? device.newComputePipelineState(rwLib->newFunction("kernelMain")) : nullptr;
		report(rwPso != nullptr, "GPU: cube read_write pipeline builds");
		if (rwPso) {
			auto desc = Indium::TextureDescriptor::textureCubeDescriptor(Indium::PixelFormat::RGBA32Float, 2, false);
			desc.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
			auto cube = device.newTexture(desc);
			auto out = device.newBuffer(6 * 4 * sizeof(float), Indium::ResourceOptions::StorageModeShared);
			std::memset(out->contents(), 0, 6 * 4 * sizeof(float));

			auto cmd = queue.commandBuffer();
			auto enc = cmd->computeCommandEncoder();
			enc->setComputePipelineState(rwPso);
			enc->setTexture(cube, 0);
			enc->setBuffer(out, 0, 0);
			enc->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
			enc->endEncoding();
			cmd->commit();
			cmd->waitUntilCompleted();

			const auto* got = static_cast<const float*>(out->contents());
			bool ok = true;
			for (unsigned face = 0; face < 6; ++face) {
				const float* px = got + face * 4;
				ok = ok && (px[0] == 50.0f + face && px[1] == 60.0f + face && px[2] == 70.0f + face && px[3] == 80.0f + face);
			}
			report(ok, "GPU: texturecube<float, read_write> storage write+read round-trips all 6 faces at (1,0)");
		}
	}

	// cube array write + read + get_array_size at (1, 0)
	{
		auto wBytes = buildCubeArrayWriteKernel();
		auto rBytes = buildCubeArrayReadKernel();
		auto wLib = device.newLibrary(wBytes.data(), wBytes.size());
		auto rLib = device.newLibrary(rBytes.data(), rBytes.size());
		auto wPso = wLib ? device.newComputePipelineState(wLib->newFunction("kernelMain")) : nullptr;
		auto rPso = rLib ? device.newComputePipelineState(rLib->newFunction("kernelMain")) : nullptr;
		report(wPso && rPso, "GPU: cube-array write and read pipelines build");
		if (wPso && rPso) {
			Indium::TextureDescriptor desc {};
			desc.textureType = Indium::TextureType::eCubeArray;
			desc.pixelFormat = Indium::PixelFormat::RGBA32Float;
			desc.width = 2;
			desc.height = 2;
			desc.depth = 1;
			desc.mipmapLevelCount = 1;
			desc.arrayLength = 2;
			desc.sampleCount = 1;
			desc.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
			auto cubeArr = device.newTexture(desc);
			auto out = device.newBuffer(13 * 4 * sizeof(float), Indium::ResourceOptions::StorageModeShared);
			std::memset(out->contents(), 0, 13 * 4 * sizeof(float));

			auto cmd = queue.commandBuffer();
			auto enc = cmd->computeCommandEncoder();
			enc->setComputePipelineState(wPso);
			enc->setTexture(cubeArr, 0);
			enc->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
			enc->setComputePipelineState(rPso);
			enc->setTexture(cubeArr, 0);
			enc->setBuffer(out, 0, 0);
			enc->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
			enc->endEncoding();
			cmd->commit();
			cmd->waitUntilCompleted();

			const auto* got = static_cast<const float*>(out->contents());
			bool ok = (got[12 * 4] == 2.0f);
			for (unsigned slice = 0; slice < 2; ++slice) {
				for (unsigned face = 0; face < 6; ++face) {
					const float* px = got + (slice * 6 + face) * 4;
					float v = 200.0f + 100.0f * slice + 10.0f * face;
					for (unsigned c = 0; c < 4; ++c) {
						ok = ok && (px[c] == v + (c + 1.0f));
					}
				}
			}
			report(ok, "GPU: air.write_texture_cube_array and air.read_texture_cube_array round-trip 2 slices x 6 faces + array_size=2");
		}
	}
}

} // namespace AirTest
