// Copyright (C) 2026 Darling Developers
//
// A fragment function input that names no location is paired with the vertex function's output of the same name
// and type, wherever either is declared (Metal does the same). In the first library the vertex function writes
// `texcoord` only, and the fragment function takes `position` and `texcoord` in that order, so by declaration order
// `texcoord` would be location 1 and nothing writes it. Pipeline creation has to give it the location the vertex
// function wrote it at, and the fragment function returns what it reads: the pixel must hold the texcoord. The AIR is
// written by hand in the form Metal's compiler emits, with no [[user(locnN)]] on the varyings: their key is
// `generated(<length><name><type>)` with the mangled type (`generated(8texcoordDv2_f)` in GoPro Player's
// vertexPassthrough), and that type is what is compared. The two functions spell the type differently in
// air.arg_type_name, which must not keep them apart.
//
// In the second library the varyings have no such key. Those are paired by position as they always were, whatever
// their names and type names are: the one input reads the one output.
//
// In the third library the fragment function also takes an input that the vertex function does not write. Metal leaves
// its value undefined; Vulkan does not allow such an input at all (VUID-RuntimeSpirv-OpEntryPoint-08743), so it has to
// read zero without a Location, and the pixel must still hold the texcoord. Run with the validation layer
// (VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation) to see that the pipeline is valid.
//
// In the fourth the vertex function also returns [[point_size]], declared before the texcoord. That is no varying: it
// takes no location and leaves the pairing by name as it is.
// Prints SKIP and exits 0 without a Vulkan device.

#include <indium/indium.hpp>

#include <llvm-c/BitWriter.h>
#include <llvm-c/Core.h>
#include <llvm-c/IRReader.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

const char* const vertexFunction = R"AIR(
target triple = "air64-apple-macosx10.15.0"

%VertexOut = type { <4 x float>, <4 x float> }
%FragmentOut = type { <4 x float> }

define %VertexOut @vertex_main(i32 %vid) {
  %first = icmp eq i32 %vid, 1
  %second = icmp eq i32 %vid, 2
  %x = select i1 %first, float 3.0, float -1.0
  %y = select i1 %second, float 3.0, float -1.0
  %p0 = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %x, i32 0
  %p1 = insertelement <4 x float> %p0, float %y, i32 1
  %r0 = insertvalue %VertexOut undef, <4 x float> %p1, 0
  %r1 = insertvalue %VertexOut %r0, <4 x float> <float 0.25, float 0.5, float 0.75, float 1.0>, 1
  ret %VertexOut %r1
}

!air.vertex = !{!0}
!air.fragment = !{!5}

!0 = !{ptr @vertex_main, !1, !4}
!1 = !{!2, !3}
!2 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!4 = !{!10}
!10 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vid"}
!5 = !{ptr @fragment_main, !6, !8}
!6 = !{!7}
!7 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
)AIR";

// paired by name and type: the fragment function's second input is the vertex function's only output
const char* const byName = R"AIR(
define %FragmentOut @fragment_main(<4 x float> %position, <4 x float> %texcoord) {
  %r = insertvalue %FragmentOut undef, <4 x float> %texcoord, 0
  ret %FragmentOut %r
}

!3 = !{!"air.vertex_output", !"generated(8texcoordDv4_f)", !"air.arg_type_name", !"vector_float4", !"air.arg_name", !"texcoord"}
!8 = !{!9, !11}
!9 = !{i32 0, !"air.fragment_input", !"generated(8positionDv4_f)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!11 = !{i32 1, !"air.fragment_input", !"generated(8texcoordDv4_f)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"texcoord"}
)AIR";

// paired by position: no generated key, and a type name that differs
const char* const byPosition = R"AIR(
define %FragmentOut @fragment_main(<4 x float> %uv) {
  %r = insertvalue %FragmentOut undef, <4 x float> %uv, 0
  ret %FragmentOut %r
}

!3 = !{!"air.vertex_output", !"air.arg_type_name", !"vector_float4", !"air.arg_name", !"uv"}
!8 = !{!9}
!9 = !{i32 0, !"air.fragment_input", !"air.center", !"air.perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"uv"}
)AIR";

// an input that no output has: it reads zero (Vulkan does not allow an input the vertex stage does not write, so it
// cannot keep a Location of its own), and the input next to it still reads its partner
const char* const unpaired = R"AIR(
define %FragmentOut @fragment_main(<4 x float> %missing, <4 x float> %texcoord) {
  %sum = fadd <4 x float> %missing, %texcoord
  %r = insertvalue %FragmentOut undef, <4 x float> %sum, 0
  ret %FragmentOut %r
}

!3 = !{!"air.vertex_output", !"generated(8texcoordDv4_f)", !"air.arg_type_name", !"vector_float4", !"air.arg_name", !"texcoord"}
!8 = !{!9, !11}
!9 = !{i32 0, !"air.fragment_input", !"generated(7missingDv4_f)", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"missing"}
!11 = !{i32 1, !"air.fragment_input", !"generated(8texcoordDv4_f)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"texcoord"}
)AIR";

const char* const pointSizeVertexFunction = R"AIR(
target triple = "air64-apple-macosx10.15.0"

%VertexOut = type { <4 x float>, float, <4 x float> }
%FragmentOut = type { <4 x float> }

define %VertexOut @vertex_main(i32 %vid) {
  %first = icmp eq i32 %vid, 1
  %second = icmp eq i32 %vid, 2
  %x = select i1 %first, float 3.0, float -1.0
  %y = select i1 %second, float 3.0, float -1.0
  %p0 = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %x, i32 0
  %p1 = insertelement <4 x float> %p0, float %y, i32 1
  %r0 = insertvalue %VertexOut undef, <4 x float> %p1, 0
  %r1 = insertvalue %VertexOut %r0, float 1.0, 1
  %r2 = insertvalue %VertexOut %r1, <4 x float> <float 0.25, float 0.5, float 0.75, float 1.0>, 2
  ret %VertexOut %r2
}

!air.vertex = !{!0}
!air.fragment = !{!5}

!0 = !{ptr @vertex_main, !1, !4}
!1 = !{!2, !12, !3}
!2 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!12 = !{!"air.point_size", !"air.arg_type_name", !"float", !"air.arg_name", !"size"}
!4 = !{!10}
!10 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vid"}
!5 = !{ptr @fragment_main, !6, !8}
!6 = !{!7}
!7 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
)AIR";

// the texcoord alone, by name, as the only input
const char* const byNameOnly = R"AIR(
define %FragmentOut @fragment_main(<4 x float> %texcoord) {
  %r = insertvalue %FragmentOut undef, <4 x float> %texcoord, 0
  ret %FragmentOut %r
}

!3 = !{!"air.vertex_output", !"generated(8texcoordDv4_f)", !"air.arg_type_name", !"vector_float4", !"air.arg_name", !"texcoord"}
!8 = !{!9}
!9 = !{i32 0, !"air.fragment_input", !"generated(8texcoordDv4_f)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"texcoord"}
)AIR";

void append(std::vector<uint8_t>& out, const void* data, size_t size) {
	auto bytes = static_cast<const uint8_t*>(data);
	out.insert(out.end(), bytes, bytes + size);
}

template<typename T>
void appendInteger(std::vector<uint8_t>& out, T value) {
	append(out, &value, sizeof(value));
}

void appendTag(std::vector<uint8_t>& out, const char* tag, const std::vector<uint8_t>& payload) {
	append(out, tag, 4);
	appendInteger<uint16_t>(out, payload.size());
	append(out, payload.data(), payload.size());
}

// The MTLB container AIR::Library reads, with every function entry pointing at the same module.
std::vector<uint8_t> makeLibrary(const std::vector<uint8_t>& bitcode, const std::vector<std::pair<std::string, uint8_t>>& functions) {
	std::vector<uint8_t> list;
	appendInteger<uint32_t>(list, functions.size());
	for (auto& [name, type]: functions) {
		std::vector<uint8_t> group, payload(name.begin(), name.end());
		payload.push_back(0);
		appendTag(group, "NAME", payload);
		appendTag(group, "TYPE", { type });
		payload.clear();
		appendInteger<uint64_t>(payload, bitcode.size());
		appendTag(group, "MDSZ", payload);
		appendTag(group, "OFFT", std::vector<uint8_t>(24, 0));
		append(group, "ENDT", 4);
		appendInteger<uint32_t>(list, group.size() + 4);
		append(list, group.data(), group.size());
	}

	constexpr uint64_t headerSize = 88;
	uint64_t bitcodeOffset = headerSize + list.size();
	std::vector<uint8_t> library;
	append(library, "MTLB", 4);
	appendInteger<uint16_t>(library, 0x8001);
	appendInteger<uint16_t>(library, 1);
	appendInteger<uint16_t>(library, 2);
	appendInteger<uint8_t>(library, 0);
	appendInteger<uint8_t>(library, 0x81);
	appendInteger<uint16_t>(library, 10);
	appendInteger<uint16_t>(library, 15);
	for (uint64_t field: { bitcodeOffset + bitcode.size(), headerSize, uint64_t(list.size()), bitcodeOffset, uint64_t(0), bitcodeOffset, uint64_t(0), bitcodeOffset, uint64_t(bitcode.size()) }) {
		appendInteger<uint64_t>(library, field);
	}
	append(library, list.data(), list.size());
	append(library, bitcode.data(), bitcode.size());
	return library;
}

}

int main() {
	Indium::init(nullptr, 0, false);
	unsigned failures = 0;

	{
		auto all = Indium::copyAllDevices();
		if (all.empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		bool keepPollingDevice = true;
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();

		// draws a triangle over the target with the vertex function and this fragment function, and checks the pixel
		auto draws = [&](const char* fragmentFunction, const char* what, const char* vertex = vertexFunction) {
			auto ir = std::string(vertex) + fragmentFunction;
			LLVMContextRef context = LLVMContextCreate();
			LLVMMemoryBufferRef source = LLVMCreateMemoryBufferWithMemoryRangeCopy(ir.data(), ir.size(), "stage-pairing");
			LLVMModuleRef module = nullptr;
			char* error = nullptr;
			if (LLVMParseIRInContext(context, source, &module, &error)) {
				std::printf("FAIL cannot parse the AIR: %s\n", error);
				++failures;
				return;
			}
			LLVMMemoryBufferRef bitcodeBuffer = LLVMWriteBitcodeToMemoryBuffer(module);
			auto bitcodeStart = reinterpret_cast<const uint8_t*>(LLVMGetBufferStart(bitcodeBuffer));
			std::vector<uint8_t> bitcode(bitcodeStart, bitcodeStart + LLVMGetBufferSize(bitcodeBuffer));
			LLVMDisposeMemoryBuffer(bitcodeBuffer);
			LLVMDisposeModule(module);
			LLVMContextDispose(context);
			auto bytes = makeLibrary(bitcode, { { "vertex_main", 0 }, { "fragment_main", 1 } });

			auto library = device->newLibrary(bytes.data(), bytes.size());
			if (!library) {
				std::printf("FAIL the library does not load\n");
				++failures;
				return;
			}
			Indium::RenderPipelineDescriptor descriptor {};
			descriptor.vertexFunction = library->newFunction("vertex_main");
			descriptor.fragmentFunction = library->newFunction("fragment_main");
			descriptor.colorAttachments.resize(1);
			descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
			auto pipeline = device->newRenderPipelineState(descriptor);

			constexpr size_t size = 16;
			auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, size, size, false);
			textureDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			auto target = device->newTexture(textureDescriptor);
			Indium::RenderPassDescriptor pass {};
			pass.colorAttachments.resize(1);
			pass.colorAttachments[0].texture = target;
			pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
			pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
			pass.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 0);
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->renderCommandEncoder(pass);
			encoder->setRenderPipelineState(pipeline);
			encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();

			uint8_t pixel[4] = {};
			target->getBytes(Indium::Region::make2D(size / 2, size / 2, 1, 1), 0, pixel, 4);
			// 0.25, 0.5, 0.75 and 1 as unorm bytes, give or take the rounding
			const int expected[4] = { 64, 128, 191, 255 };
			bool ok = true;
			for (int i = 0; i < 4; ++i) {
				ok = ok && std::abs(int(pixel[i]) - expected[i]) <= 1;
			}
			std::printf("%s %s: %d %d %d %d\n", ok ? "PASS" : "FAIL", what, pixel[0], pixel[1], pixel[2], pixel[3]);
			failures += !ok;
		};
		draws(byName, "the fragment function reads the texcoord the vertex function wrote, which it declares second");
		draws(byPosition, "without generated keys the one input reads the one output, whatever the type is called");
		draws(unpaired, "an input that no output writes reads zero, and the one next to it its partner");
		draws(byNameOnly, "a point size in front of the texcoord takes no location", pointSizeVertexFunction);

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
