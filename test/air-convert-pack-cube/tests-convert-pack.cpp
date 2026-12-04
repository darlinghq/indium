// Copyright (C) 2026 Lubos Dolezel

#include "harness.hpp"

#include <cmath>
#include <cstring>
#include <limits>
#include <tuple>

namespace AirTest {
namespace {

std::vector<uint8_t> buildConvertToBoolKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal, kb.ptrGlobal, kb.ptrGlobal, kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 4, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	auto convV2U = LLVMAddFunction(kb.m, "air.convert.u.v2i1.u.v2i32", LLVMFunctionType(kb.v2i1, &kb.v2i32, 1, 0));
	auto convV3S = LLVMAddFunction(kb.m, "air.convert.u.v3i1.s.v3i32", LLVMFunctionType(kb.v3i1, &kb.v3i32, 1, 0));
	auto convS = LLVMAddFunction(kb.m, "air.convert.u.i1.s.i32", LLVMFunctionType(kb.i1, &kb.i32, 1, 0));
	auto convF = LLVMAddFunction(kb.m, "air.convert.u.i1.f.f32", LLVMFunctionType(kb.i1, &kb.f32, 1, 0));
	auto convH = LLVMAddFunction(kb.m, "air.convert.u.i1.f.f16", LLVMFunctionType(kb.i1, &kb.f16, 1, 0));
	auto convB = LLVMAddFunction(kb.m, "air.convert.u.i1.u.i1", LLVMFunctionType(kb.i1, &kb.i1, 1, 0));

	auto storeBool = [&](unsigned outIdx, LLVMValueRef bv) {
		auto z = LLVMBuildZExt(kb.b, bv, kb.i32, "");
		LLVMBuildStore(kb.b, z, kb.ptrAt(LLVMGetParam(k, 3), kb.i32, outIdx));
	};

	unsigned out = 0;
	for (unsigned pair = 0; pair < 2; ++pair) {
		auto v = LLVMBuildLoad2(kb.b, kb.v2i32, kb.ptrAt(LLVMGetParam(k, 0), kb.v2i32, pair), "");
		auto res = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(convV2U), convV2U, &v, 1, "");
		storeBool(out++, LLVMBuildExtractElement(kb.b, res, LLVMConstInt(kb.i32, 0, 0), ""));
		storeBool(out++, LLVMBuildExtractElement(kb.b, res, LLVMConstInt(kb.i32, 1, 0), ""));
	}
	for (unsigned i = 0; i < 3; ++i) {
		auto v = LLVMBuildLoad2(kb.b, kb.i32, kb.ptrAt(LLVMGetParam(k, 1), kb.i32, i), "");
		storeBool(out++, LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(convS), convS, &v, 1, ""));
	}
	for (unsigned i = 0; i < 5; ++i) {
		auto v = LLVMBuildLoad2(kb.b, kb.f32, kb.ptrAt(LLVMGetParam(k, 2), kb.f32, i), "");
		storeBool(out++, LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(convF), convF, &v, 1, ""));
	}
	for (unsigned srcIdx: { 0u, 2u }) {
		auto v = LLVMBuildLoad2(kb.b, kb.i32, kb.ptrAt(LLVMGetParam(k, 1), kb.i32, srcIdx), "");
		auto b1 = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(convS), convS, &v, 1, "");
		storeBool(out++, LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(convB), convB, &b1, 1, ""));
	}
	{
		LLVMValueRef vec = LLVMGetUndef(kb.v3i32);
		for (unsigned i = 0; i < 3; ++i) {
			auto v = LLVMBuildLoad2(kb.b, kb.i32, kb.ptrAt(LLVMGetParam(k, 1), kb.i32, i), "");
			vec = LLVMBuildInsertElement(kb.b, vec, v, LLVMConstInt(kb.i32, i, 0), "");
		}
		auto res = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(convV3S), convV3S, &vec, 1, "");
		for (unsigned i = 0; i < 3; ++i) {
			storeBool(out++, LLVMBuildExtractElement(kb.b, res, LLVMConstInt(kb.i32, i, 0), ""));
		}
	}
	for (unsigned srcIdx: { 1u, 4u }) {
		auto vf = LLVMBuildLoad2(kb.b, kb.f32, kb.ptrAt(LLVMGetParam(k, 2), kb.f32, srcIdx), "");
		auto vh = LLVMBuildFPTrunc(kb.b, vf, kb.f16, "");
		storeBool(out++, LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(convH), convH, &vh, 1, ""));
	}

	return kb.finish(k, {
		kb.bufferMeta(0, 0, "uint2", 8, 8, "inU"),
		kb.bufferMeta(1, 1, "int", 4, 4, "inS"),
		kb.bufferMeta(2, 2, "float", 4, 4, "inF"),
		kb.bufferMeta(3, 3, "uint", 4, 4, "out"),
	});
}

std::vector<uint8_t> buildPackKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal, kb.ptrGlobal, kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 3, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	auto packU4 = LLVMAddFunction(kb.m, "air.pack.unorm4x8.v4f32", LLVMFunctionType(kb.i32, &kb.v4f32, 1, 0));
	auto packS4 = LLVMAddFunction(kb.m, "air.pack.snorm4x8.v4f32", LLVMFunctionType(kb.i32, &kb.v4f32, 1, 0));
	auto packSRGB = LLVMAddFunction(kb.m, "air.pack.unorm4x8.srgb.v4f32", LLVMFunctionType(kb.i32, &kb.v4f32, 1, 0));
	auto packU4H = LLVMAddFunction(kb.m, "air.pack.unorm4x8.v4f16", LLVMFunctionType(kb.i32, &kb.v4f16, 1, 0));
	auto packSRGBH = LLVMAddFunction(kb.m, "air.pack.unorm4x8.srgb.v4f16", LLVMFunctionType(kb.i32, &kb.v4f16, 1, 0));
	auto packU2 = LLVMAddFunction(kb.m, "air.pack.unorm2x16.v2f32", LLVMFunctionType(kb.i32, &kb.v2f32, 1, 0));
	auto packS2 = LLVMAddFunction(kb.m, "air.pack.snorm2x16.v2f32", LLVMFunctionType(kb.i32, &kb.v2f32, 1, 0));
	auto packS2H = LLVMAddFunction(kb.m, "air.pack.snorm2x16.v2f16", LLVMFunctionType(kb.i32, &kb.v2f16, 1, 0));

	auto call4 = [&](LLVMValueRef fn, unsigned inIdx, unsigned outIdx) {
		auto v = LLVMBuildLoad2(kb.b, kb.v4f32, kb.ptrAt(LLVMGetParam(k, 0), kb.v4f32, inIdx), "");
		auto r = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(fn), fn, &v, 1, "");
		LLVMBuildStore(kb.b, r, kb.ptrAt(LLVMGetParam(k, 2), kb.i32, outIdx));
	};
	call4(packU4, 0, 0);
	call4(packS4, 1, 1);
	call4(packSRGB, 2, 2);
	call4(packSRGB, 3, 3);
	call4(packSRGB, 4, 4);
	for (auto [fn, inIdx, outIdx]: { std::tuple { packU4H, 5u, 5u }, std::tuple { packSRGBH, 6u, 6u } }) {
		auto v = LLVMBuildLoad2(kb.b, kb.v4f32, kb.ptrAt(LLVMGetParam(k, 0), kb.v4f32, inIdx), "");
		auto vh = LLVMBuildFPTrunc(kb.b, v, kb.v4f16, "");
		auto r = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(fn), fn, &vh, 1, "");
		LLVMBuildStore(kb.b, r, kb.ptrAt(LLVMGetParam(k, 2), kb.i32, outIdx));
	}
	for (auto [fn, inIdx, outIdx]: { std::tuple { packU2, 0u, 7u }, std::tuple { packS2, 1u, 8u } }) {
		auto v = LLVMBuildLoad2(kb.b, kb.v2f32, kb.ptrAt(LLVMGetParam(k, 1), kb.v2f32, inIdx), "");
		auto r = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(fn), fn, &v, 1, "");
		LLVMBuildStore(kb.b, r, kb.ptrAt(LLVMGetParam(k, 2), kb.i32, outIdx));
	}
	{
		auto v = LLVMBuildLoad2(kb.b, kb.v2f32, kb.ptrAt(LLVMGetParam(k, 1), kb.v2f32, 2), "");
		auto vh = LLVMBuildFPTrunc(kb.b, v, kb.v2f16, "");
		auto r = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(packS2H), packS2H, &vh, 1, "");
		LLVMBuildStore(kb.b, r, kb.ptrAt(LLVMGetParam(k, 2), kb.i32, 9));
	}

	return kb.finish(k, {
		kb.bufferMeta(0, 0, "float4", 16, 16, "in4"),
		kb.bufferMeta(1, 1, "float2", 8, 8, "in2"),
		kb.bufferMeta(2, 2, "uint", 4, 4, "out"),
	});
}

std::vector<uint8_t> buildInvalidBoolWidthMismatchKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal, kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 2, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	auto badConv = LLVMAddFunction(kb.m, "air.convert.u.v2i1.u.i1", LLVMFunctionType(kb.v2i1, &kb.i1, 1, 0));
	auto v = LLVMBuildLoad2(kb.b, kb.i32, LLVMGetParam(k, 0), "");
	auto b1 = LLVMBuildICmp(kb.b, LLVMIntNE, v, LLVMConstInt(kb.i32, 0, 0), "");
	auto r = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(badConv), badConv, &b1, 1, "");
	auto e = LLVMBuildZExt(kb.b, LLVMBuildExtractElement(kb.b, r, LLVMConstInt(kb.i32, 0, 0), ""), kb.i32, "");
	LLVMBuildStore(kb.b, e, LLVMGetParam(k, 1));

	return kb.finish(k, { kb.bufferMeta(0, 0, "uint", 4, 4, "in"), kb.bufferMeta(1, 1, "uint", 4, 4, "out") });
}

std::vector<uint8_t> buildInvalidPackReturnTypeKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal, kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 2, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	auto packBad = LLVMAddFunction(kb.m, "air.pack.unorm4x8.v4f32", LLVMFunctionType(kb.i16, &kb.v4f32, 1, 0));
	auto v = LLVMBuildLoad2(kb.b, kb.v4f32, LLVMGetParam(k, 0), "");
	auto r = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(packBad), packBad, &v, 1, "");
	LLVMBuildStore(kb.b, r, LLVMGetParam(k, 1));

	return kb.finish(k, { kb.bufferMeta(0, 0, "float4", 16, 16, "in"), kb.bufferMeta(1, 1, "ushort", 2, 2, "out") });
}

std::vector<uint8_t> buildInvalidPackLanesKernel() {
	KernelBuilder kb;
	LLVMTypeRef params[] = { kb.ptrGlobal, kb.ptrGlobal };
	auto k = LLVMAddFunction(kb.m, "kernelMain", LLVMFunctionType(kb.voidType, params, 2, 0));
	LLVMPositionBuilderAtEnd(kb.b, LLVMAppendBasicBlockInContext(kb.c, k, "entry"));

	auto packBad = LLVMAddFunction(kb.m, "air.pack.unorm4x8.v2f32", LLVMFunctionType(kb.i32, &kb.v2f32, 1, 0));
	auto v = LLVMBuildLoad2(kb.b, kb.v2f32, LLVMGetParam(k, 0), "");
	auto r = LLVMBuildCall2(kb.b, LLVMGlobalGetValueType(packBad), packBad, &v, 1, "");
	LLVMBuildStore(kb.b, r, LLVMGetParam(k, 1));

	return kb.finish(k, { kb.bufferMeta(0, 0, "float2", 8, 8, "in"), kb.bufferMeta(1, 1, "uint", 4, 4, "out") });
}

uint8_t encodeUnorm8(float x) {
	if (std::isnan(x)) {
		return 0;
	}
	float c = x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
	return static_cast<uint8_t>(std::lround(c * 255.0f));
}

uint8_t encodeSrgbUnorm8(float x) {
	if (std::isnan(x)) {
		return 0;
	}
	float c = x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
	float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
	return encodeUnorm8(s);
}

bool bytesNear(uint32_t got, uint32_t want, int tol) {
	for (unsigned i = 0; i < 4; ++i) {
		int a = static_cast<int>((got >> (8 * i)) & 0xff);
		int b = static_cast<int>((want >> (8 * i)) & 0xff);
		if (std::abs(a - b) > tol) {
			return false;
		}
	}
	return true;
}

} // namespace

void runConvertAndPackTranslationTests(const char* spirvVal) {
	report(translateAndValidate(spirvVal, buildConvertToBoolKernel()), "convert-to-bool translates and passes spirv-val");
	report(translateAndValidate(spirvVal, buildPackKernel()), "air.pack.* translates and passes spirv-val");
	report(!translateAndValidate(spirvVal, buildInvalidBoolWidthMismatchKernel()), "mismatched bool->bool width is rejected cleanly");
	report(!translateAndValidate(spirvVal, buildInvalidPackReturnTypeKernel()), "air.pack with non-32-bit return type is rejected cleanly");
	report(!translateAndValidate(spirvVal, buildInvalidPackLanesKernel()), "air.pack with wrong lane count is rejected cleanly");
}

void runConvertAndPackGpuTests(Indium::Device& device, Indium::CommandQueue& queue) {
	// air.convert to bool
	{
		auto convertLib = buildConvertToBoolKernel();
		auto lib = device.newLibrary(convertLib.data(), convertLib.size());
		auto pso = lib ? device.newComputePipelineState(lib->newFunction("kernelMain")) : nullptr;
		report(pso != nullptr, "GPU: convert-to-bool pipeline builds");
		if (pso) {
			uint32_t inU[4] = { 0, 42, 1, 0 };
			int32_t inS[3] = { 0, -5, 7 };
			float inF[5] = { 0.0f, -0.0f, 1.5f, -2.0f, std::numeric_limits<float>::quiet_NaN() };
			uint32_t outInit[19];
			std::memset(outInit, 0xaa, sizeof(outInit));

			auto b0 = device.newBuffer(inU, sizeof(inU), Indium::ResourceOptions::StorageModeShared);
			auto b1 = device.newBuffer(inS, sizeof(inS), Indium::ResourceOptions::StorageModeShared);
			auto b2 = device.newBuffer(inF, sizeof(inF), Indium::ResourceOptions::StorageModeShared);
			auto b3 = device.newBuffer(outInit, sizeof(outInit), Indium::ResourceOptions::StorageModeShared);

			auto cmd = queue.commandBuffer();
			auto enc = cmd->computeCommandEncoder();
			enc->setComputePipelineState(pso);
			enc->setBuffer(b0, 0, 0);
			enc->setBuffer(b1, 0, 1);
			enc->setBuffer(b2, 0, 2);
			enc->setBuffer(b3, 0, 3);
			enc->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
			enc->endEncoding();
			cmd->commit();
			cmd->waitUntilCompleted();

			const uint32_t expected[19] = { 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 1, 0, 1, 0, 1, 1, 0, 1 };
			const auto* got = static_cast<const uint32_t*>(b3->contents());
			bool match = true;
			for (unsigned i = 0; i < 19; ++i) {
				if (got[i] != expected[i]) {
					std::printf("     convert[%u]: got %u expected %u\n", i, got[i], expected[i]);
					match = false;
				}
			}
			report(match, "GPU: air.convert to bool produces exact C++/MSL results (v2i1, v3i1, f32/f16 -0.0/NaN, bool->bool)");
		}
	}

	// air.pack.*
	{
		auto packLib = buildPackKernel();
		auto lib = device.newLibrary(packLib.data(), packLib.size());
		auto pso = lib ? device.newComputePipelineState(lib->newFunction("kernelMain")) : nullptr;
		report(pso != nullptr, "GPU: air.pack.* pipeline builds");
		if (pso) {
			const float qnan = std::numeric_limits<float>::quiet_NaN();
			float in4[7 * 4] = {
				0.0f, 0.5f, 1.0f, 1.5f,
				-1.5f, -1.0f, 0.0f, 1.0f,
				0.0f, 0.002f, 0.0031308f, 0.5f,
				0.0031309f, 0.214041f, 1.0f, 1.0f,
				-0.2f, 1.5f, qnan, 0.25f,
				0.0f, 0.25f, 0.75f, 1.0f,
				0.0f, 0.214041f, 1.0f, 0.5f,
			};
			float in2[3 * 2] = { 0.0f, 1.0f, -1.0f, 1.0f, -0.5f, 0.5f };
			uint32_t outInit[10] = {};

			auto b0 = device.newBuffer(in4, sizeof(in4), Indium::ResourceOptions::StorageModeShared);
			auto b1 = device.newBuffer(in2, sizeof(in2), Indium::ResourceOptions::StorageModeShared);
			auto b2 = device.newBuffer(outInit, sizeof(outInit), Indium::ResourceOptions::StorageModeShared);

			auto cmd = queue.commandBuffer();
			auto enc = cmd->computeCommandEncoder();
			enc->setComputePipelineState(pso);
			enc->setBuffer(b0, 0, 0);
			enc->setBuffer(b1, 0, 1);
			enc->setBuffer(b2, 0, 2);
			enc->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
			enc->endEncoding();
			cmd->commit();
			cmd->waitUntilCompleted();

			const auto* got = static_cast<const uint32_t*>(b2->contents());
			auto pack4 = [](uint8_t r, uint8_t g, uint8_t b, uint8_t a) -> uint32_t {
				return uint32_t(r) | (uint32_t(g) << 8) | (uint32_t(b) << 16) | (uint32_t(a) << 24);
			};
			uint32_t wants[9] = {
				pack4(0, 128, 255, 255),
				pack4(0x81, 0x81, 0x00, 0x7f),
				pack4(encodeSrgbUnorm8(0.0f), encodeSrgbUnorm8(0.002f), encodeSrgbUnorm8(0.0031308f), encodeUnorm8(0.5f)),
				pack4(encodeSrgbUnorm8(0.0031309f), encodeSrgbUnorm8(0.214041f), encodeSrgbUnorm8(1.0f), encodeUnorm8(1.0f)),
				pack4(0, 255, 0, encodeUnorm8(0.25f)),
				pack4(0, 64, 191, 255),
				pack4(encodeSrgbUnorm8(0.0f), encodeSrgbUnorm8(0.214041f), encodeSrgbUnorm8(1.0f), encodeUnorm8(0.5f)),
				0xffff0000u,
				0x7fff8001u,
			};
			int16_t hLo = static_cast<int16_t>(got[9] & 0xffffu);
			int16_t hHi = static_cast<int16_t>((got[9] >> 16) & 0xffffu);
			bool ok = got[7] == wants[7] && got[8] == wants[8]
				&& std::abs(hLo - (-16384)) <= 1 && std::abs(hHi - 16384) <= 1;
			for (unsigned i = 0; i < 7; ++i) {
				ok = ok && bytesNear(got[i], wants[i], 1);
			}
			if (!ok) {
				for (unsigned i = 0; i < 9; ++i) {
					std::printf("     pack[%u]: got 0x%08x want 0x%08x\n", i, got[i], wants[i]);
				}
				std::printf("     pack[9]: got (%d, %d) want (-16384, 16384)\n", hLo, hHi);
			}
			report(ok, "GPU: air.pack.* matches Metal spec (unorm4x8, snorm4x8, srgb incl. NaN, half4/half2, unorm2x16, snorm2x16)");
		}
	}
}

} // namespace AirTest
